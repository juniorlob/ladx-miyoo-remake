/**
 * @file platform_sdl.cpp
 * @brief Miyoo Mini / Mini Plus (/dev/fb0 + 48 kHz DRC audio + evdev) and
 *        Desktop SDL2 platform backend for Link's Awakening DX Remake.
 */

#include "platform_sdl.h"
#include "gbrt.h"
#include "ppu.h"
#include "gbrt_debug.h"
#include "menu_gui.h"
#include "asset_viewer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <direct.h>
#  define gbrt_mkdir(p) _mkdir(p)
#else
#  include <sys/stat.h>
#  include <unistd.h>
#  if defined(__linux__) && !defined(__ANDROID__)
#    include <fcntl.h>
#    include <sys/ioctl.h>
#    include <sys/mman.h>
#    include <linux/fb.h>
#    define LA_HAVE_LINUX_FB 1
#  endif
#  define gbrt_mkdir(p) mkdir((p), 0755)
#endif

#include <SDL.h>

extern "C" {
void la_hud_overlay_render(uint32_t* fb);
void la_compose_frame(const uint32_t* fb, uint16_t* dst, int pitch_px);
int  la_is_inventory_stashed(void);
void gb_platform_input_hook(GBContext* ctx);
}

#ifndef GBRT_WINDOW_TITLE
#define GBRT_WINDOW_TITLE "Link's Awakening DX Remake"
#endif

static bool            g_miyoo = false;
static bool            g_compose_test = false;
static bool            g_hw_vsync_ok = false;
static bool            g_overlays_inited = false;
static uint16_t        g_comp565[640 * 480];
static char            g_save_dir[512] = "";

static SDL_Window*     g_window = NULL;
static SDL_Renderer*   g_renderer = NULL;
static SDL_Texture*    g_texture = NULL;
static SDL_AudioDeviceID g_audio_device = 0;
static int             g_scale = 3;
static uint32_t        g_last_frame_time = 0;
static int             g_frame_count = 0;
static GBContext*      g_ctx = NULL;

extern "C" {
uint8_t g_joypad_buttons = 0xFF;
uint8_t g_joypad_dpad    = 0xFF;
}

#ifdef LA_HAVE_LINUX_FB
static int      g_fb_fd   = -1;
static uint32_t* g_fb_mem = NULL;
static size_t   g_fb_map_len = 0;
static int      g_fb_page = 1;
static struct fb_var_screeninfo g_fb_vinfo;

static void miyoo_fb_init(void) {
    g_fb_fd = open("/dev/fb0", O_RDWR);
    if (g_fb_fd < 0) {
        fprintf(stderr, "[FB0] /dev/fb0 unavailable, using SDL2 texture presenter\n");
        return;
    }
    struct fb_fix_screeninfo finfo;
    if (ioctl(g_fb_fd, FBIOGET_VSCREENINFO, &g_fb_vinfo) < 0 ||
        ioctl(g_fb_fd, FBIOGET_FSCREENINFO, &finfo) < 0 ||
        g_fb_vinfo.xres != 640 || g_fb_vinfo.yres != 480 || g_fb_vinfo.bits_per_pixel != 32) {
        close(g_fb_fd);
        g_fb_fd = -1;
        return;
    }
    if (g_fb_vinfo.yres_virtual < 960) {
        g_fb_vinfo.yres_virtual = 960;
        ioctl(g_fb_fd, FBIOPUT_VSCREENINFO, &g_fb_vinfo);
    }
    size_t need = 640 * 480 * 4 * 2;
    g_fb_map_len = (finfo.smem_len >= need) ? need : finfo.smem_len;
    void* m = mmap(NULL, g_fb_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, g_fb_fd, 0);
    if (m == MAP_FAILED) {
        close(g_fb_fd);
        g_fb_fd = -1;
        return;
    }
    g_fb_mem = (uint32_t*)m;
    memset(g_fb_mem, 0, g_fb_map_len);
    g_fb_page = (g_fb_vinfo.yoffset == 0 && g_fb_map_len >= need) ? 1 : 0;
    fprintf(stderr, "[FB0] Direct /dev/fb0 double-buffered 640x480x32bpp active (map=%zu)\n", g_fb_map_len);
}

static void miyoo_fb_shutdown(void) {
    if (g_fb_mem) { munmap(g_fb_mem, g_fb_map_len); g_fb_mem = NULL; }
    if (g_fb_fd >= 0) { close(g_fb_fd); g_fb_fd = -1; }
}
#endif

extern "C" void gb_platform_set_save_dir(const char* path) {
    if (!path || !*path) {
        g_save_dir[0] = '\0';
        return;
    }
    gbrt_mkdir(path);
    size_t n = strlen(path);
    if (n + 2 >= sizeof(g_save_dir)) { g_save_dir[0] = '\0'; return; }
    memcpy(g_save_dir, path, n);
    if (g_save_dir[n - 1] != '/' && g_save_dir[n - 1] != '\\') {
        g_save_dir[n++] = '/';
    }
    g_save_dir[n] = '\0';
}

/* Include Overlay Engine + Central Quick Menu + On-Device Setup Wizard */
#include "miyoo_overlay_menu.h"

#ifdef LA_HAVE_LINUX_FB
static uint64_t g_last_present_tick = 0;

static bool miyoo_fb_present(const uint32_t* fb_work, Uint32* out_blit_ms, Uint32* out_vs_ms) {
    if (!g_fb_mem || g_fb_fd < 0) return false;
    Uint32 t0 = SDL_GetTicks();

    memcpy(g_last_fb_work, fb_work, sizeof(g_last_fb_work));
    g_have_last_fb = true;

    const bool has_2pages = (g_fb_map_len >= 640 * 480 * 4 * 2) && (g_fb_vinfo.yres_virtual >= 960);
    const int page = has_2pages ? (g_fb_page & 1) : 0;
    uint32_t* page_ptr = g_fb_mem + page * (640 * 480);

    bool repaint_border = (!has_2pages) || (g_fb_border_dirty > 0);
    if (g_fb_border_dirty > 0) g_fb_border_dirty--;

    miyoo_compose_fb_page(page_ptr, fb_work, repaint_border);

    const uint64_t pfreq = SDL_GetPerformanceFrequency();
    Uint32 t1 = SDL_GetTicks();
    if (has_2pages) {
        g_fb_vinfo.yoffset = page * 480;
        ioctl(g_fb_fd, FBIOPAN_DISPLAY, &g_fb_vinfo);
        g_fb_page ^= 1;
    }
#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, uint32_t)
#endif
    uint64_t after_pan = SDL_GetPerformanceCounter();
    double since_last_ms = (g_last_present_tick > 0 && pfreq > 0)
        ? ((double)(after_pan - g_last_present_tick) * 1000.0 / (double)pfreq)
        : 0.0;
    if (since_last_ms > 0.0 && since_last_ms < 13.0) {
        uint32_t dummy = 0;
        int vs_rc = ioctl(g_fb_fd, FBIO_WAITFORVSYNC, &dummy);
        g_hw_vsync_ok = (vs_rc == 0);
    } else {
        g_hw_vsync_ok = (since_last_ms >= 13.0);
    }
    g_last_present_tick = SDL_GetPerformanceCounter();
    Uint32 t2 = SDL_GetTicks();
    *out_blit_ms = t1 - t0;
    *out_vs_ms   = t2 - t1;
    return true;
}
#endif

/* ============================================================================
 * Headless / Scripted Automation Helpers
 * ========================================================================== */

#define MAX_SCRIPT_ENTRIES 100
typedef struct {
    uint32_t start_frame;
    uint32_t duration;
    uint8_t  dpad;
    uint8_t  buttons;
} ScriptEntry;

static ScriptEntry g_input_script[MAX_SCRIPT_ENTRIES];
static int         g_script_count = 0;

#define MAX_DUMP_FRAMES 100
static uint32_t g_dump_frames[MAX_DUMP_FRAMES];
static int      g_dump_count = 0;
static char     g_screenshot_prefix[64] = "screenshot";

static void parse_buttons(const char* btn_str, uint8_t* dpad, uint8_t* buttons) {
    *dpad = 0xFF;
    *buttons = 0xFF;
    if (strchr(btn_str, 'U')) *dpad &= ~0x04;
    if (strchr(btn_str, 'D')) *dpad &= ~0x08;
    if (strchr(btn_str, 'L')) *dpad &= ~0x02;
    if (strchr(btn_str, 'R')) *dpad &= ~0x01;
    if (strchr(btn_str, 'A')) *buttons &= ~0x01;
    if (strchr(btn_str, 'B')) *buttons &= ~0x02;
    if (strchr(btn_str, 'S')) *buttons &= ~0x08;
    if (strchr(btn_str, 'E')) *buttons &= ~0x04;
}

extern "C" void gb_platform_set_input_script(const char* script) {
    if (!script) return;
    g_script_count = 0;
    char* copy = strdup(script);
    char* token = strtok(copy, ";");
    while (token && g_script_count < MAX_SCRIPT_ENTRIES) {
        uint32_t start = 0, dur = 0;
        char btns[32] = {0};
        if (sscanf(token, "%u:%u:%31s", &start, &dur, btns) == 3) {
            ScriptEntry* e = &g_input_script[g_script_count++];
            e->start_frame = start;
            e->duration = dur;
            parse_buttons(btns, &e->dpad, &e->buttons);
        }
        token = strtok(NULL, ";");
    }
    free(copy);
}

extern "C" void gb_platform_set_dump_frames(const char* frames) {
    if (!frames) return;
    g_dump_count = 0;
    char* copy = strdup(frames);
    char* token = strtok(copy, ",");
    while (token && g_dump_count < MAX_DUMP_FRAMES) {
        g_dump_frames[g_dump_count++] = (uint32_t)strtoul(token, NULL, 10);
        token = strtok(NULL, ",");
    }
    free(copy);
}

extern "C" void gb_platform_set_screenshot_prefix(const char* prefix) {
    if (prefix) snprintf(g_screenshot_prefix, sizeof(g_screenshot_prefix), "%s", prefix);
}

static void save_ppm(const char* filename, const uint32_t* fb, int width, int height) {
    FILE* f = fopen(filename, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", width, height);
    uint8_t* row = (uint8_t*)malloc((size_t)width * 3);
    if (row) {
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                uint32_t p = fb[y * width + x];
                row[x * 3 + 0] = (uint8_t)((p >> 16) & 0xFF);
                row[x * 3 + 1] = (uint8_t)((p >> 8)  & 0xFF);
                row[x * 3 + 2] = (uint8_t)((p >> 0)  & 0xFF);
            }
            fwrite(row, 1, (size_t)width * 3, f);
        }
        free(row);
    }
    fclose(f);
}

/* ============================================================================
 * Audio (48 kHz Native MI_AO + Linear-Interpolated Fractional DRC)
 * ========================================================================== */

#define AUDIO_SAMPLE_RATE 44100
#define AUDIO_BUFFER_SIZE 512
int g_audio_actual_rate = AUDIO_SAMPLE_RATE;
static int16_t g_audio_chunk[AUDIO_BUFFER_SIZE * 2];
static int     g_audio_chunk_pos = 0;

static void on_audio_sample(GBContext* ctx, int16_t left, int16_t right) {
    (void)ctx;
    static double  drc_phase = 0.0;
    static double  drc_step  = 1.0;
    static int16_t prev_l = 0, prev_r = 0;
    static int     have_prev = 0;

    if (!have_prev) {
        prev_l = left;
        prev_r = right;
        have_prev = 1;
    }

    while (drc_phase < 1.0) {
        int32_t out_l = (int32_t)prev_l + (int32_t)(((double)left  - (double)prev_l) * drc_phase);
        int32_t out_r = (int32_t)prev_r + (int32_t)(((double)right - (double)prev_r) * drc_phase);
        g_audio_chunk[g_audio_chunk_pos * 2]     = (int16_t)out_l;
        g_audio_chunk[g_audio_chunk_pos * 2 + 1] = (int16_t)out_r;
        g_audio_chunk_pos++;
        if (g_audio_chunk_pos >= AUDIO_BUFFER_SIZE) {
            if (g_audio_device) {
                const Uint32 queued = SDL_GetQueuedAudioSize(g_audio_device);
                const Uint32 target = 4096u * 3u;
                double err = ((double)(int32_t)queued - (double)target) / (double)target;
                double desired = 1.0 + 0.004 * err;
                if (desired < 0.995) desired = 0.995;
                if (desired > 1.005) desired = 1.005;
                drc_step = 0.90 * drc_step + 0.10 * desired;
                if (queued < target * 4u) {
                    SDL_QueueAudio(g_audio_device, g_audio_chunk, (Uint32)sizeof(g_audio_chunk));
                }
            }
            g_audio_chunk_pos = 0;
        }
        drc_phase += drc_step;
    }
    drc_phase -= 1.0;
    prev_l = left;
    prev_r = right;
}

/* ============================================================================
 * Platform Init / Shutdown / Lifecycle
 * ========================================================================== */

bool gb_platform_init(int scale) {
    g_scale = (scale < 1) ? 1 : ((scale > 8) ? 8 : scale);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) {
        if (SDL_Init(SDL_INIT_VIDEO) < 0) {
            fprintf(stderr, "[SDL] SDL_Init failed: %s\n", SDL_GetError());
            return false;
        }
    }

    const char* vd = SDL_GetCurrentVideoDriver();
    g_miyoo = (vd && (strstr(vd, "mmiyoo") || strstr(vd, "MMIYOO") || strstr(vd, "miyoo"))) ||
              getenv("LA_MIYOO") != NULL;
    g_compose_test = getenv("LA_COMPOSE") != NULL;

    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof(want));
    want.freq     = g_miyoo ? 48000 : AUDIO_SAMPLE_RATE;
    want.format   = AUDIO_S16SYS;
    want.channels = 2;
    want.samples  = 1024;
    want.callback = NULL;

    g_audio_device = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (g_audio_device == 0 && g_miyoo) {
        want.freq = AUDIO_SAMPLE_RATE;
        g_audio_device = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    }
    if (g_audio_device != 0) {
        g_audio_actual_rate = (have.freq > 0) ? have.freq : want.freq;
        static const int16_t silence[1024 * 2] = {0};
        SDL_QueueAudio(g_audio_device, silence, sizeof(silence));
        SDL_QueueAudio(g_audio_device, silence, sizeof(silence));
        SDL_PauseAudioDevice(g_audio_device, 0);
    }

    if (g_miyoo) {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "MMIYOO");
        g_window = SDL_CreateWindow(GBRT_WINDOW_TITLE,
                                    SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                    640, 480, SDL_WINDOW_SHOWN);
    } else {
        g_window = SDL_CreateWindow(GBRT_WINDOW_TITLE,
                                    SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                    640, 480, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    }
    if (!g_window) {
        fprintf(stderr, "[SDL] SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return false;
    }

    if (g_miyoo) {
        int drv_idx = -1;
        int nd = SDL_GetNumRenderDrivers();
        for (int i = 0; i < nd; i++) {
            SDL_RendererInfo ri;
            if (SDL_GetRenderDriverInfo(i, &ri) == 0 && ri.name &&
                (strstr(ri.name, "MMIYOO") || strstr(ri.name, "mmiyoo"))) {
                drv_idx = i;
            }
        }
        g_renderer = SDL_CreateRenderer(g_window, drv_idx, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!g_renderer) g_renderer = SDL_CreateRenderer(g_window, drv_idx, SDL_RENDERER_ACCELERATED);
    } else {
        g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!g_renderer) g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!g_renderer) {
        SDL_DestroyWindow(g_window);
        SDL_Quit();
        return false;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
    g_texture = SDL_CreateTexture(g_renderer,
                                  (g_miyoo || g_compose_test) ? SDL_PIXELFORMAT_RGB565 : SDL_PIXELFORMAT_ARGB8888,
                                  SDL_TEXTUREACCESS_STREAMING,
                                  (g_miyoo || g_compose_test) ? 640 : GB_SCREEN_WIDTH,
                                  (g_miyoo || g_compose_test) ? 480 : GB_SCREEN_HEIGHT);

#ifdef LA_HAVE_LINUX_FB
    if (g_miyoo) {
        miyoo_fb_init();
    }
#endif
    miyoo_init_overlays(g_save_dir);
    g_overlays_inited = true;
    return true;
}

void gb_platform_shutdown(void) {
    if (g_audio_device) { SDL_CloseAudioDevice(g_audio_device); g_audio_device = 0; }
#ifdef LA_HAVE_LINUX_FB
    miyoo_fb_shutdown();
#endif
    if (g_ui_sdl_tex) { SDL_DestroyTexture(g_ui_sdl_tex); g_ui_sdl_tex = NULL; }
    if (g_texture)    { SDL_DestroyTexture(g_texture);    g_texture = NULL; }
    if (g_renderer)   { SDL_DestroyRenderer(g_renderer);  g_renderer = NULL; }
    if (g_window)     { SDL_DestroyWindow(g_window);      g_window = NULL; }
    SDL_Quit();
}

bool gb_platform_ensure_rom_ready(char* out_rom_path, int out_sz, bool force_wizard) {
    if (!g_overlays_inited) {
        miyoo_init_overlays(g_save_dir);
        g_overlays_inited = true;
    }

    char configured[512];
    miyoo_get_configured_rom_path(configured, sizeof(configured), g_save_dir);

    if (!force_wizard) {
        LadxRomInfo info;
        if (ladx_probe_rom_file(configured, &info)) {
            if (!g_rom_edition[0]) {
                snprintf(g_rom_edition, sizeof(g_rom_edition), "%s", info.edition_label);
            }
            snprintf(out_rom_path, (size_t)out_sz, "%s", configured);
            return true;
        }
    }

    if (g_audio_device) SDL_PauseAudioDevice(g_audio_device, 1);
    bool ok = miyoo_run_setup_wizard(g_save_dir, false, out_rom_path, (size_t)out_sz);
    if (g_audio_device && ok) SDL_PauseAudioDevice(g_audio_device, 0);
    return ok && !g_miyoo_quit_req;
}

void gb_platform_on_boot(GBContext* ctx) {
    if (!ctx) return;
    g_skip_next_exit_autosave = false;
    if (g_auto_save_poweroff && g_auto_load_boot &&
        miyoo_slot_state_exists(0, g_save_dir)) {
        if (miyoo_load_state_from_slot(ctx, 0)) {
            la_on_state_loaded(ctx);
            fprintf(stderr, "[AUTOSAVE] Resumed savestate_auto.bin on boot.\n");
        }
    }
}

void gb_platform_on_exit(GBContext* ctx) {
    if (!ctx) return;
    if (g_auto_save_poweroff && !g_skip_next_exit_autosave) {
        if (!miyoo_perform_auto_save(ctx)) {
            la_prepare_for_save(ctx);
            gb_context_save_ram(ctx);
        }
    } else {
        la_prepare_for_save(ctx);
        gb_context_save_ram(ctx);
    }
}

bool gb_platform_take_pending_reload(char* out_rom_path, int out_sz) {
    if (!g_pending_rom_reload) return false;
    g_pending_rom_reload = false;
    snprintf(out_rom_path, (size_t)out_sz, "%s", g_pending_rom_path);
    g_pending_rom_path[0] = '\0';
    return true;
}

bool gb_platform_poll_events(GBContext* ctx) {
    g_ctx = ctx;
    if (g_miyoo_quit_req) return false;

    /* Hardware Power button rising-edge auto-save on Miyoo Mini / Mini Plus */
    static int s_prev_pwr = 0;
    int pwr = la_poll_power_key();
    if (pwr && !s_prev_pwr) {
        miyoo_perform_auto_save(ctx);
    }
    s_prev_pwr = pwr;

    /* Central MENU button (KEY_ESC on Miyoo, ESC on Desktop) opens the Quick Menu */
    static int    s_prev_menu = 0;
    static int    s_menu_chord = 0;
    static int    s_menu_handled = 0;
    static Uint32 s_menu_press_ms = 0;
    int mdown = 0;
    uint16_t mbtns = la_poll_menu_buttons(&mdown);
    Uint32 now_ms = SDL_GetTicks();
    bool open_menu = false;

    if (mdown) {
        if (!s_prev_menu) {
            s_menu_press_ms = now_ms;
            s_menu_chord = (mbtns != 0) ? 1 : 0;
            s_menu_handled = 0;
        } else if (mbtns != 0) {
            s_menu_chord = 1; /* Allow OnionOS MENU + Volume/Brightness chords */
        } else if (!s_menu_chord && !s_menu_handled && (now_ms - s_menu_press_ms) >= 380) {
            s_menu_handled = 1;
            open_menu = true;
        }
    } else if (s_prev_menu) {
        if (!s_menu_chord && !s_menu_handled) open_menu = true;
        s_menu_chord = 0;
        s_menu_handled = 0;
    }
    s_prev_menu = mdown;

    if (open_menu) {
        miyoo_run_quick_menu(ctx, g_save_dir);
        s_prev_menu = 0;
        s_menu_chord = 0;
        s_menu_handled = 0;
#ifdef LA_HAVE_LINUX_FB
        g_last_present_tick = 0;
#endif
        if (g_miyoo_quit_req) return false;
    }

    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_QUIT) return false;
        if (event.type == SDL_WINDOWEVENT &&
            event.window.event == SDL_WINDOWEVENT_CLOSE &&
            g_window && event.window.windowID == SDL_GetWindowID(g_window)) {
            return false;
        }
        if (event.type == SDL_KEYDOWN && !g_miyoo) {
            if (event.key.keysym.scancode == SDL_SCANCODE_F5) gb_platform_save_state(ctx);
            if (event.key.keysym.scancode == SDL_SCANCODE_F7) gb_platform_load_state(ctx);
        }
    }

    uint8_t joyp = ctx ? ctx->io[0x00] : 0xFF;
    bool dpad_selected    = !(joyp & 0x10);
    bool buttons_selected = !(joyp & 0x20);
    uint8_t old_dpad    = g_joypad_dpad;
    uint8_t old_buttons = g_joypad_buttons;

    g_joypad_dpad    = 0xFF;
    g_joypad_buttons = 0xFF;

    for (int i = 0; i < g_script_count; i++) {
        ScriptEntry* e = &g_input_script[i];
        if (g_frame_count >= (int)e->start_frame && g_frame_count < (int)(e->start_frame + e->duration)) {
            g_joypad_dpad    &= e->dpad;
            g_joypad_buttons &= e->buttons;
        }
    }

    /* Remake control mapping & one-frame equipment pokes (la_controls.c) */
    gb_platform_input_hook(ctx);

    if (ctx) {
        uint8_t new_dpad = old_dpad & ~g_joypad_dpad;
        uint8_t new_btn  = old_buttons & ~g_joypad_buttons;
        if ((new_dpad && dpad_selected) || (new_btn && buttons_selected)) {
            ctx->io[0x0F] |= 0x10;
            if (ctx->halted) ctx->halted = 0;
        }
    }
    return true;
}

void gb_platform_render_frame(const uint32_t* framebuffer) {
    if (!g_renderer || !framebuffer) return;
    g_frame_count++;

    /* Periodic SRAM flush (every ~1s ONLY if SRAM changed and inventory isn't stashed) */
    if (g_ctx && g_ctx->eram && g_ctx->eram_size > 0 && (g_frame_count % 60) == 0 && !la_is_inventory_stashed()) {
        static uint8_t* s_prev_eram = NULL;
        static size_t   s_prev_size = 0;
        if (!s_prev_eram || s_prev_size != g_ctx->eram_size) {
            free(s_prev_eram);
            s_prev_eram = (uint8_t*)malloc(g_ctx->eram_size);
            s_prev_size = g_ctx->eram_size;
            if (s_prev_eram) memcpy(s_prev_eram, g_ctx->eram, g_ctx->eram_size);
        } else if (memcmp(s_prev_eram, g_ctx->eram, g_ctx->eram_size) != 0) {
            memcpy(s_prev_eram, g_ctx->eram, g_ctx->eram_size);
            gb_context_save_ram(g_ctx);
        }
    }

    static uint32_t fb_work[GB_SCREEN_WIDTH * GB_SCREEN_HEIGHT];
    memcpy(fb_work, framebuffer, sizeof(fb_work));

    /* Draw integrated 5-card uniform Remake HUD directly into the 160x144 CGB frame! */
    la_hud_overlay_render(fb_work);

    memcpy(g_last_fb_work, fb_work, sizeof(g_last_fb_work));
    g_have_last_fb = true;

    for (int i = 0; i < g_dump_count; i++) {
        if (g_dump_frames[i] == (uint32_t)g_frame_count) {
            char filename[128];
            snprintf(filename, sizeof(filename), "%s_%05d.ppm", g_screenshot_prefix, g_frame_count);
            save_ppm(filename, fb_work, GB_SCREEN_WIDTH, GB_SCREEN_HEIGHT);
        }
    }

#ifdef LA_HAVE_LINUX_FB
    if (g_miyoo) {
        Uint32 bms = 0, vms = 0;
        if (miyoo_fb_present(fb_work, &bms, &vms)) return;
    }
#endif

    if (g_miyoo || g_compose_test) {
        la_compose_frame(fb_work, g_comp565, 640);
        SDL_UpdateTexture(g_texture, NULL, g_comp565, 640 * sizeof(uint16_t));
        SDL_RenderClear(g_renderer);
        SDL_RenderCopy(g_renderer, g_texture, NULL, NULL);
        SDL_RenderPresent(g_renderer);
        return;
    }

    /* Desktop aspect-correct 640x480 / resizable window presentation with active overlay! */
    int hw_page = -1; bool has2 = false;
    uint32_t* page_ptr = mm_begin_ui_page(&hw_page, &has2);
    miyoo_compose_fb_page(page_ptr, fb_work, true);
    mm_end_ui_page(page_ptr, hw_page, has2);
}

uint8_t gb_platform_get_joypad(void) {
    return g_joypad_buttons & g_joypad_dpad;
}

void gb_platform_vsync(void) {
    if (g_miyoo && g_hw_vsync_ok) {
        g_last_frame_time = SDL_GetTicks();
        return;
    }

    static uint64_t next_tick = 0;
    const uint64_t freq = SDL_GetPerformanceFrequency();
    if (freq == 0) return;

    const uint64_t period = (uint64_t)((double)freq / 59.7275);
    uint64_t now = SDL_GetPerformanceCounter();
    if (next_tick == 0) {
        next_tick = now + period;
        return;
    }
    if (now < next_tick) {
        uint64_t rem_us = ((next_tick - now) * 1000000ULL) / freq;
        if (!(g_miyoo && rem_us < 2000)) {
#ifndef _WIN32
            while (rem_us > 1500) {
                usleep(500);
                now = SDL_GetPerformanceCounter();
                if (now >= next_tick) break;
                rem_us = ((next_tick - now) * 1000000ULL) / freq;
            }
            while (SDL_GetPerformanceCounter() < next_tick) {}
#else
            uint32_t ms = (uint32_t)(rem_us / 1000);
            if (ms > 1) SDL_Delay(ms - 1);
            while (SDL_GetPerformanceCounter() < next_tick) {}
#endif
        }
    }
    now = SDL_GetPerformanceCounter();
    next_tick += period;
    if (now > next_tick + period) next_tick = now + period;
    g_last_frame_time = SDL_GetTicks();
}

void gb_platform_set_title(const char* title) {
    if (g_window) SDL_SetWindowTitle(g_window, title);
}

/* ============================================================================
 * Save States ("LASS" v1 + trailing "APU1" audio snapshot, atomic fsync)
 * ========================================================================== */

#define SAVE_STATE_MAGIC   0x4C415353u
#define SAVE_STATE_VERSION 1u
#define SS_WRAM_SIZE       (0x1000 * 8)
#define SS_VRAM_SIZE       (0x2000 * 2)
#define SS_OAM_SIZE        0xA0
#define SS_HRAM_SIZE       0x7F
#define SS_IO_SIZE         0x81

static bool save_state_to_path(GBContext* ctx, const char* path) {
    if (!ctx || !path) return false;
    la_prepare_for_save(ctx);

    char tmp_path[544];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    FILE* f = fopen(tmp_path, "wb");
    if (!f) return false;

    uint32_t magic = SAVE_STATE_MAGIC, version = SAVE_STATE_VERSION;
    fwrite(&magic, 4, 1, f);
    fwrite(&version, 4, 1, f);

    fwrite(&ctx->af, sizeof(uint16_t), 1, f);
    fwrite(&ctx->bc, sizeof(uint16_t), 1, f);
    fwrite(&ctx->de, sizeof(uint16_t), 1, f);
    fwrite(&ctx->hl, sizeof(uint16_t), 1, f);
    fwrite(&ctx->sp, sizeof(uint16_t), 1, f);
    fwrite(&ctx->pc, sizeof(uint16_t), 1, f);
    fwrite(&ctx->f_z, 1, 1, f);
    fwrite(&ctx->f_n, 1, 1, f);
    fwrite(&ctx->f_h, 1, 1, f);
    fwrite(&ctx->f_c, 1, 1, f);
    fwrite(&ctx->ime, 1, 1, f);
    fwrite(&ctx->ime_pending, 1, 1, f);
    fwrite(&ctx->halted, 1, 1, f);
    fwrite(&ctx->stopped, 1, 1, f);
    fwrite(&ctx->halt_bug, 1, 1, f);
    fwrite(&ctx->speed_switch_halt, sizeof(int32_t), 1, f);
    fwrite(&ctx->dma, sizeof(ctx->dma), 1, f);
    fwrite(&ctx->rom_bank, sizeof(uint16_t), 1, f);
    fwrite(&ctx->ram_bank, 1, 1, f);
    fwrite(&ctx->wram_bank, 1, 1, f);
    fwrite(&ctx->vram_bank, 1, 1, f);
    fwrite(&ctx->mbc_type, 1, 1, f);
    fwrite(&ctx->ram_enabled, 1, 1, f);
    fwrite(&ctx->mbc_mode, 1, 1, f);
    fwrite(&ctx->rom_bank_upper, 1, 1, f);
    fwrite(&ctx->rtc_mode, 1, 1, f);
    fwrite(&ctx->rtc_reg, 1, 1, f);
    fwrite(&ctx->cycles, sizeof(uint32_t), 1, f);
    fwrite(&ctx->frame_cycles, sizeof(uint32_t), 1, f);
    fwrite(&ctx->last_sync_cycles, sizeof(uint32_t), 1, f);
    fwrite(&ctx->frame_done, 1, 1, f);
    fwrite(&ctx->div_counter, sizeof(uint16_t), 1, f);
    fwrite(&ctx->last_joypad, 1, 1, f);

    if (ctx->wram) fwrite(ctx->wram, 1, SS_WRAM_SIZE, f);
    if (ctx->vram) fwrite(ctx->vram, 1, SS_VRAM_SIZE, f);
    if (ctx->oam)  fwrite(ctx->oam,  1, SS_OAM_SIZE,  f);
    if (ctx->hram) fwrite(ctx->hram, 1, SS_HRAM_SIZE, f);
    if (ctx->io)   fwrite(ctx->io,   1, SS_IO_SIZE,   f);

    uint32_t eram_sz = (uint32_t)ctx->eram_size;
    fwrite(&eram_sz, 4, 1, f);
    if (ctx->eram && eram_sz > 0) fwrite(ctx->eram, 1, eram_sz, f);

    if (ctx->ppu) {
        uint8_t has_ppu = 1;
        fwrite(&has_ppu, 1, 1, f);
        fwrite(ctx->ppu, sizeof(GBPPU), 1, f);
    } else {
        uint8_t has_ppu = 0;
        fwrite(&has_ppu, 1, 1, f);
    }

    if (ctx->apu) {
        uint32_t apu_magic = 0x41505531u;
        uint32_t apu_sz = (uint32_t)gb_audio_state_size();
        uint8_t* abuf = (uint8_t*)malloc(apu_sz);
        if (abuf) {
            gb_audio_save_state(ctx->apu, abuf);
            fwrite(&apu_magic, 4, 1, f);
            fwrite(&apu_sz, 4, 1, f);
            fwrite(abuf, 1, apu_sz, f);
            free(abuf);
        }
    }

    bool write_err = (ferror(f) != 0);
    miyoo_fsync_file(f, NULL);
    fclose(f);
    if (write_err) { unlink(tmp_path); return false; }
#ifdef _WIN32
    unlink(path);
#endif
    if (rename(tmp_path, path) != 0) { unlink(tmp_path); return false; }
    miyoo_sync_parent_dir(path);
    return true;
}

static bool load_state_from_path(GBContext* ctx, const char* path) {
    if (!ctx || !path) return false;
    FILE* f = fopen(path, "rb");
    if (!f) return false;

    uint32_t magic = 0, version = 0;
    if (fread(&magic, 4, 1, f) != 1 || magic != SAVE_STATE_MAGIC ||
        fread(&version, 4, 1, f) != 1 || version != SAVE_STATE_VERSION) {
        fclose(f);
        return false;
    }

    fread(&ctx->af, sizeof(uint16_t), 1, f);
    fread(&ctx->bc, sizeof(uint16_t), 1, f);
    fread(&ctx->de, sizeof(uint16_t), 1, f);
    fread(&ctx->hl, sizeof(uint16_t), 1, f);
    fread(&ctx->sp, sizeof(uint16_t), 1, f);
    fread(&ctx->pc, sizeof(uint16_t), 1, f);
    fread(&ctx->f_z, 1, 1, f);
    fread(&ctx->f_n, 1, 1, f);
    fread(&ctx->f_h, 1, 1, f);
    fread(&ctx->f_c, 1, 1, f);
    fread(&ctx->ime, 1, 1, f);
    fread(&ctx->ime_pending, 1, 1, f);
    fread(&ctx->halted, 1, 1, f);
    fread(&ctx->stopped, 1, 1, f);
    fread(&ctx->halt_bug, 1, 1, f);
    fread(&ctx->speed_switch_halt, sizeof(int32_t), 1, f);
    fread(&ctx->dma, sizeof(ctx->dma), 1, f);
    fread(&ctx->rom_bank, sizeof(uint16_t), 1, f);
    fread(&ctx->ram_bank, 1, 1, f);
    fread(&ctx->wram_bank, 1, 1, f);
    fread(&ctx->vram_bank, 1, 1, f);
    fread(&ctx->mbc_type, 1, 1, f);
    fread(&ctx->ram_enabled, 1, 1, f);
    fread(&ctx->mbc_mode, 1, 1, f);
    fread(&ctx->rom_bank_upper, 1, 1, f);
    fread(&ctx->rtc_mode, 1, 1, f);
    fread(&ctx->rtc_reg, 1, 1, f);
    fread(&ctx->cycles, sizeof(uint32_t), 1, f);
    fread(&ctx->frame_cycles, sizeof(uint32_t), 1, f);
    fread(&ctx->last_sync_cycles, sizeof(uint32_t), 1, f);
    fread(&ctx->frame_done, 1, 1, f);
    fread(&ctx->div_counter, sizeof(uint16_t), 1, f);
    fread(&ctx->last_joypad, 1, 1, f);

    if (ctx->wram) fread(ctx->wram, 1, SS_WRAM_SIZE, f);
    if (ctx->vram) fread(ctx->vram, 1, SS_VRAM_SIZE, f);
    if (ctx->oam)  fread(ctx->oam,  1, SS_OAM_SIZE,  f);
    if (ctx->hram) fread(ctx->hram, 1, SS_HRAM_SIZE, f);
    if (ctx->io)   fread(ctx->io,   1, SS_IO_SIZE,   f);

    uint32_t eram_sz = 0;
    fread(&eram_sz, 4, 1, f);
    if (ctx->eram && eram_sz > 0 && eram_sz <= ctx->eram_size)
        fread(ctx->eram, 1, eram_sz, f);

    uint8_t has_ppu = 0;
    fread(&has_ppu, 1, 1, f);
    if (has_ppu && ctx->ppu) fread(ctx->ppu, sizeof(GBPPU), 1, f);

    if (ctx->apu) {
        uint32_t apu_magic = 0, apu_sz = 0;
        if (fread(&apu_magic, 4, 1, f) == 1 && apu_magic == 0x41505531u &&
            fread(&apu_sz, 4, 1, f) == 1 && apu_sz == (uint32_t)gb_audio_state_size()) {
            uint8_t* abuf = (uint8_t*)malloc(apu_sz);
            if (abuf) {
                if (fread(abuf, 1, apu_sz, f) == apu_sz)
                    gb_audio_load_state(ctx->apu, abuf, g_audio_actual_rate);
                free(abuf);
            }
        }
    }
    fclose(f);

    g_audio_chunk_pos = 0;
    memset(g_audio_chunk, 0, sizeof(g_audio_chunk));
    if (g_audio_device) SDL_ClearQueuedAudio(g_audio_device);
    return true;
}

static bool miyoo_save_state_to_slot(GBContext* ctx, int slot) {
    char path[512];
    miyoo_get_slot_state_path(slot, path, sizeof(path), g_save_dir);
    return save_state_to_path(ctx, path);
}

static bool miyoo_load_state_from_slot(GBContext* ctx, int slot) {
    char path[512];
    miyoo_get_slot_state_path(slot, path, sizeof(path), g_save_dir);
    return load_state_from_path(ctx, path);
}

void gb_platform_save_state(GBContext* ctx) {
    miyoo_save_state_to_slot(ctx, g_active_slot);
}

void gb_platform_load_state(GBContext* ctx) {
    if (miyoo_load_state_from_slot(ctx, g_active_slot)) {
        la_on_state_loaded(ctx);
    }
}

/* ============================================================================
 * Battery-Backed SRAM (Normalized to `ZELDA.sav` across all ROM languages!)
 * ========================================================================== */

static bool sdl_load_battery_ram(GBContext* ctx, const char* rom_name, void* data, size_t size) {
    (void)ctx; (void)rom_name;
    char filename[512];
    miyoo_get_zelda_sav_path(filename, sizeof(filename), g_save_dir);
    FILE* f = fopen(filename, "rb");
    if (!f) return false;
    size_t nread = fread(data, 1, size, f);
    fclose(f);
    return nread > 0;
}

static bool sdl_save_battery_ram(GBContext* ctx, const char* rom_name, const void* data, size_t size) {
    (void)ctx; (void)rom_name;
    char filename[512];
    miyoo_get_zelda_sav_path(filename, sizeof(filename), g_save_dir);
    return miyoo_atomic_write_sync(filename, data, size);
}

static bool sdl_load_rtc_state(GBContext* ctx, const char* rom_name, void* data, size_t size) {
    (void)ctx; (void)rom_name;
    char* base = miyoo_base_dir_dup(g_save_dir);
    char filename[512];
    snprintf(filename, sizeof(filename), "%sZELDA.rtc", base ? base : "");
    if (base) SDL_free(base);
    FILE* f = fopen(filename, "rb");
    if (!f) return false;
    size_t nread = fread(data, 1, size, f);
    fclose(f);
    return nread == size;
}

static bool sdl_save_rtc_state(GBContext* ctx, const char* rom_name, const void* data, size_t size) {
    (void)ctx; (void)rom_name;
    char* base = miyoo_base_dir_dup(g_save_dir);
    char filename[512];
    snprintf(filename, sizeof(filename), "%sZELDA.rtc", base ? base : "");
    if (base) SDL_free(base);
    return miyoo_atomic_write_sync(filename, data, size);
}

void gb_platform_register_context(GBContext* ctx) {
    GBPlatformCallbacks callbacks;
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.on_audio_sample  = on_audio_sample;
    callbacks.load_battery_ram = sdl_load_battery_ram;
    callbacks.save_battery_ram = sdl_save_battery_ram;
    callbacks.load_rtc_state   = sdl_load_rtc_state;
    callbacks.save_rtc_state   = sdl_save_rtc_state;
    gb_set_platform_callbacks(ctx, &callbacks);
}
