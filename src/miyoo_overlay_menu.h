/**
 * @file miyoo_overlay_menu.h
 * @brief Miyoo Mini / Mini Plus 60 FPS branchless overlay engine, software
 *        640x480 UI toolkit (supporting both /dev/fb0 180-deg hardware DMA
 *        and Desktop SDL2 texture presentation), atomic fsync SD persistence,
 *        Auto-Save on Power-Off, Save-File -> Slot Importer, and Quick Menu.
 */

#ifndef MIYOO_OVERLAY_MENU_H
#define MIYOO_OVERLAY_MENU_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include "audio.h"
#include "ppu.h"
#include "rom_loader.h"
#include "tiny_deflate_png.h"

extern "C" {
void     la_prepare_for_save(GBContext* ctx);
void     la_on_state_loaded(GBContext* ctx);
void     la_request_native_save_combo(int frames);
uint16_t la_poll_menu_buttons(int* out_menu_down);
int      la_poll_power_key(void);
}

extern int g_audio_actual_rate;

/* Must match BT_* enum in la_controls.c */
enum {
    MM_BT_UP     = 1 << 0,
    MM_BT_DOWN   = 1 << 1,
    MM_BT_LEFT   = 1 << 2,
    MM_BT_RIGHT  = 1 << 3,
    MM_BT_A      = 1 << 4,
    MM_BT_B      = 1 << 5,
    MM_BT_X      = 1 << 6,
    MM_BT_Y      = 1 << 7,
    MM_BT_L      = 1 << 8,
    MM_BT_R      = 1 << 9,
    MM_BT_START  = 1 << 10,
    MM_BT_SELECT = 1 << 11
};

/* ============================================================================
 * Atomic FAT32 / SD Card File Persistence (tmp -> fflush -> fsync -> rename)
 * ========================================================================== */

static void miyoo_sync_parent_dir(const char* filepath) {
#ifndef _WIN32
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", filepath);
    char* slash = strrchr(dir, '/');
    if (slash) {
        if (slash == dir) slash[1] = '\0';
        else *slash = '\0';
    } else {
        snprintf(dir, sizeof(dir), ".");
    }
    int dfd = open(dir, O_RDONLY);
    if (dfd >= 0) {
        fsync(dfd);
        close(dfd);
    }
#else
    (void)filepath;
#endif
}

static void miyoo_fsync_file(FILE* f, const char* filepath) {
    if (!f) return;
    fflush(f);
#ifndef _WIN32
    int fd = fileno(f);
    if (fd >= 0) fsync(fd);
    if (filepath) miyoo_sync_parent_dir(filepath);
#else
    (void)filepath;
#endif
}

static bool miyoo_atomic_write_sync(const char* filepath, const void* data, size_t size) {
    char tmp[544];
    snprintf(tmp, sizeof(tmp), "%s.tmp", filepath);
    FILE* f = fopen(tmp, "wb");
    if (!f) return false;
    size_t written = fwrite(data, 1, size, f);
    miyoo_fsync_file(f, NULL);
    fclose(f);
    if (written != size) {
        unlink(tmp);
        return false;
    }
#ifdef _WIN32
    unlink(filepath);
#endif
    if (rename(tmp, filepath) != 0) {
        unlink(tmp);
        return false;
    }
    miyoo_sync_parent_dir(filepath);
    return true;
}

/* ============================================================================
 * Overlay Engine (Built-in LCD Grid / Scanlines + Custom 640x480 RGBA PNGs)
 * Optimized for locked 60 FPS on Cortex-A7 via branchless L1-cached blending
 * and single burst memcpy writes to /dev/fb0 DMA memory!
 * ========================================================================== */

enum {
    OV_BUILTIN_OFF = 0,
    OV_BUILTIN_LCD_FULL,
    OV_BUILTIN_SCANLINES,
    OV_BUILTIN_LCD_3X,
    OV_BUILTIN_COUNT
};

#define MAX_MIYOO_OVERLAYS 96

struct MiyooOverlayEntry {
    char label[64];
    char path[512];
    int  builtin_id;
};

static MiyooOverlayEntry g_ov_list[MAX_MIYOO_OVERLAYS];
static int      g_ov_count = 0;
static int      g_ov_index = 0;
static int      g_active_slot = 1;           /* 1..4 for Save State */
static int      g_load_slot   = 1;           /* 0 = AUTO, 1..4 = Slot 1..4 */
static bool     g_auto_save_poweroff = true; /* Auto-save when powering off / exiting */
static bool     g_auto_load_boot     = true; /* Auto-resume savestate_auto.bin on boot */
static bool     g_skip_next_exit_autosave = false;
static bool     g_miyoo_quit_req = false;
static bool     g_pending_rom_reload = false;
static char     g_pending_rom_path[512] = "";
static char     g_rom_edition[64] = "";

static int      g_vp_sx = 53, g_vp_sy = 0, g_vp_w = 534, g_vp_h = 480;
static int      g_vp_fbx = 53, g_vp_fby = 0;
static int      g_fb_border_dirty = 2;

static uint8_t  g_dyn_xlut_i0[640], g_dyn_xlut_i1[640], g_dyn_xlut_w1[640];
static uint8_t  g_dyn_ylut_i0[480], g_dyn_ylut_i1[480], g_dyn_ylut_w1[480];
static uint16_t g_lcd_xmul_row[640];
static uint16_t g_lcd_xmul_yedge[640];

/* Pre-rotated (/dev/fb0 180-deg space) 640x480 overlay image:
 * g_ov_premul stores 0x00RRGGBB (top byte 0x00) for branchless SIMD composite! */
static uint32_t g_ov_premul[640 * 480];
static uint16_t g_ov_inva[640 * 480];
static int16_t  g_ov_row_bmin[480];
static int16_t  g_ov_row_bmax[480];
static bool     g_ov_has_image = false;
static bool     g_ov_has_inner_blend = false;

static void miyoo_rebuild_viewport_luts(int sx, int sy, int vw, int vh) {
    if (vw < 160) vw = 160;
    if (vw > 640) vw = 640;
    if (vh < 144) vh = 144;
    if (vh > 480) vh = 480;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx + vw > 640) sx = 640 - vw;
    if (sy + vh > 480) sy = 480 - vh;

    g_vp_sx  = sx;
    g_vp_sy  = sy;
    g_vp_w   = vw;
    g_vp_h   = vh;
    g_vp_fbx = 640 - (sx + vw);
    g_vp_fby = 480 - (sy + vh);
    g_fb_border_dirty = 2;

    for (int dx = 0; dx < vw; dx++) {
        int gx = (vw - 1) - dx;
        double u0 = (double)gx * (160.0 / (double)vw);
        double u1 = (double)(gx + 1) * (160.0 / (double)vw);
        int i0 = (int)u0, i1 = (int)u1;
        if (i0 >= 160) i0 = 159;
        if (i0 == i1 || i1 >= 160) {
            g_dyn_xlut_i0[dx] = g_dyn_xlut_i1[dx] = (uint8_t)i0;
            g_dyn_xlut_w1[dx] = 0;
        } else {
            int w = (int)(((u1 - (double)i1) / (u1 - u0)) * 256.0 + 0.5);
            if (w <= 0)        { g_dyn_xlut_i0[dx] = g_dyn_xlut_i1[dx] = (uint8_t)i0; g_dyn_xlut_w1[dx] = 0; }
            else if (w >= 256) { g_dyn_xlut_i0[dx] = g_dyn_xlut_i1[dx] = (uint8_t)i1; g_dyn_xlut_w1[dx] = 0; }
            else               { g_dyn_xlut_i0[dx] = (uint8_t)i0; g_dyn_xlut_i1[dx] = (uint8_t)i1; g_dyn_xlut_w1[dx] = (uint8_t)w; }
        }
        bool x_edge = (dx == 0) || (g_dyn_xlut_i0[dx] != g_dyn_xlut_i0[dx - 1]);
        g_lcd_xmul_row[dx]   = x_edge ? 214u : 256u;
        g_lcd_xmul_yedge[dx] = x_edge ? 184u : 214u;
    }
    for (int dy = 0; dy < vh; dy++) {
        int gy = (vh - 1) - dy;
        double v0 = (double)gy * (144.0 / (double)vh);
        double v1 = (double)(gy + 1) * (144.0 / (double)vh);
        int i0 = (int)v0, i1 = (int)v1;
        if (i0 >= 144) i0 = 143;
        if (i0 == i1 || i1 >= 144) {
            g_dyn_ylut_i0[dy] = g_dyn_ylut_i1[dy] = (uint8_t)i0;
            g_dyn_ylut_w1[dy] = 0;
        } else {
            int w = (int)(((v1 - (double)i1) / (v1 - v0)) * 256.0 + 0.5);
            if (w <= 0)        { g_dyn_ylut_i0[dy] = g_dyn_ylut_i1[dy] = (uint8_t)i0; g_dyn_ylut_w1[dy] = 0; }
            else if (w >= 256) { g_dyn_ylut_i0[dy] = g_dyn_ylut_i1[dy] = (uint8_t)i1; g_dyn_ylut_w1[dy] = 0; }
            else               { g_dyn_ylut_i0[dy] = (uint8_t)i0; g_dyn_ylut_i1[dy] = (uint8_t)i1; g_dyn_ylut_w1[dy] = (uint8_t)w; }
        }
    }
}

static bool miyoo_load_png_overlay(const char* path) {
    FILE* fp = fopen(path, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
    long fsz = ftell(fp);
    if (fsz < 33 || fsz > (8 * 1024 * 1024)) { fclose(fp); return false; }
    rewind(fp);
    uint8_t* png_buf = (uint8_t*)malloc((size_t)fsz);
    if (!png_buf) { fclose(fp); return false; }
    size_t nread = fread(png_buf, 1, (size_t)fsz, fp);
    fclose(fp);
    if (nread != (size_t)fsz) { free(png_buf); return false; }

    uint8_t* decoded = NULL;
    uint32_t pw = 0, ph = 0;
    bool ok = tdp_decode_png_rgba(png_buf, nread, &decoded, &pw, &ph);
    free(png_buf);
    if (!ok || !decoded || pw == 0 || ph == 0 || pw > 1280 || ph > 960) {
        free(decoded);
        return false;
    }

    static uint8_t canvas[640 * 480 * 4];
    memset(canvas, 0, sizeof(canvas));

    int off_x = (640 - (int)pw) / 2;
    int off_y = (480 - (int)ph) / 2;
    for (uint32_t y = 0; y < ph; y++) {
        int dy = (int)y + off_y;
        if (dy < 0 || dy >= 480) continue;
        const uint8_t* srow = decoded + (size_t)y * (size_t)pw * 4u;
        for (uint32_t x = 0; x < pw; x++) {
            int dx = (int)x + off_x;
            if (dx < 0 || dx >= 640) continue;
            memcpy(&canvas[(dy * 640 + dx) * 4], &srow[x * 4], 4);
        }
    }
    free(decoded);

    int min_y = 480, max_y = -1, min_x = 640, max_x = -1;
    for (int sy = 0; sy < 480; sy++) {
        int cnt = 0;
        const uint8_t* rp = &canvas[sy * 640 * 4];
        for (int sx = 0; sx < 640; sx++)
            if (rp[sx * 4 + 3] < 245) cnt++;
        if (cnt >= 160) {
            if (sy < min_y) min_y = sy;
            if (sy > max_y) max_y = sy;
        }
    }
    if (max_y >= min_y) {
        for (int sx = 0; sx < 640; sx++) {
            int cnt = 0;
            for (int sy = min_y; sy <= max_y; sy++)
                if (canvas[(sy * 640 + sx) * 4 + 3] < 245) cnt++;
            if (cnt >= 144) {
                if (sx < min_x) min_x = sx;
                if (sx > max_x) max_x = sx;
            }
        }
    }

    int vx = 53, vy = 0, vw = 534, vh = 480;
    if (max_x >= min_x && max_y >= min_y) {
        int cw = max_x - min_x + 1;
        int ch = max_y - min_y + 1;
        if (cw >= 320 && ch >= 288 && !(cw >= 620 && ch >= 465)) {
            vx = min_x; vy = min_y; vw = cw; vh = ch;
        }
    }

    for (int sy = 0; sy < 480; sy++) {
        int fby = 479 - sy;
        for (int sx = 0; sx < 640; sx++) {
            int fbx = 639 - sx;
            const uint8_t* p = &canvas[(sy * 640 + sx) * 4];
            uint32_t r = p[0], g = p[1], b = p[2], a = p[3];
            uint32_t a256 = (a == 255) ? 256u : a;
            uint32_t pr = (r * a256) >> 8;
            uint32_t pg = (g * a256) >> 8;
            uint32_t pb = (b * a256) >> 8;
            g_ov_premul[fby * 640 + fbx] = (pr << 16) | (pg << 8) | pb;
            g_ov_inva  [fby * 640 + fbx] = (uint16_t)(256u - a256);
        }
    }

    miyoo_rebuild_viewport_luts(vx, vy, vw, vh);

    g_ov_has_inner_blend = false;
    for (int dy = 0; dy < g_vp_h; dy++) {
        int fby = g_vp_fby + dy;
        const uint16_t* ovi = g_ov_inva + fby * 640 + g_vp_fbx;
        int bmin = g_vp_w, bmax = -1;
        for (int dx = 0; dx < g_vp_w; dx++) {
            if (ovi[dx] < 256u) {
                if (dx < bmin) bmin = dx;
                bmax = dx;
            }
        }
        g_ov_row_bmin[dy] = (int16_t)bmin;
        g_ov_row_bmax[dy] = (int16_t)bmax;
        if (bmax >= bmin) g_ov_has_inner_blend = true;
    }
    g_ov_has_image = true;
    fprintf(stderr, "[OVERLAY] Loaded '%s' -> viewport (%d,%d %dx%d) inner_blend=%d\n",
            path, vx, vy, vw, vh, (int)g_ov_has_inner_blend);
    return true;
}

static void miyoo_apply_overlay_index(int idx) {
    if (g_ov_count <= 0) return;
    while (idx < 0) idx += g_ov_count;
    idx %= g_ov_count;
    g_ov_index = idx;

    g_ov_has_image = false;
    g_ov_has_inner_blend = false;

    const MiyooOverlayEntry& e = g_ov_list[idx];
    if (e.path[0]) {
        if (miyoo_load_png_overlay(e.path)) return;
    }

    if (e.builtin_id == OV_BUILTIN_LCD_3X) {
        miyoo_rebuild_viewport_luts(80, 24, 480, 432);
    } else {
        miyoo_rebuild_viewport_luts(53, 0, 534, 480);
    }
}

static void miyoo_scan_overlay_dir(const char* dirpath, const char* prefix) {
    DIR* d = opendir(dirpath);
    if (!d) return;

    char names[64][128];
    int n = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL && n < 64) {
        if (ent->d_name[0] == '.') continue;
        size_t len = strlen(ent->d_name);
        if (len < 5 || strcasecmp(ent->d_name + len - 4, ".png") != 0) continue;
        snprintf(names[n++], sizeof(names[0]), "%s", ent->d_name);
    }
    closedir(d);

    for (int i = 0; i < n - 1; i++) {
        for (int j = i + 1; j < n; j++) {
            if (strcasecmp(names[i], names[j]) > 0) {
                char tmp[128];
                memcpy(tmp, names[i], sizeof(tmp));
                memcpy(names[i], names[j], sizeof(tmp));
                memcpy(names[j], tmp, sizeof(tmp));
            }
        }
    }

    for (int i = 0; i < n && g_ov_count < MAX_MIYOO_OVERLAYS; i++) {
        MiyooOverlayEntry& e = g_ov_list[g_ov_count++];
        e.builtin_id = -1;
        snprintf(e.path, sizeof(e.path), "%s/%s", dirpath, names[i]);
        char stem[96];
        snprintf(stem, sizeof(stem), "%s", names[i]);
        size_t sl = strlen(stem);
        if (sl > 4) stem[sl - 4] = '\0';
        if (prefix && *prefix)
            snprintf(e.label, sizeof(e.label), "%s%s", prefix, stem);
        else
            snprintf(e.label, sizeof(e.label), "%s", stem);
        for (char* p = e.label; *p; p++)
            *p = (char)toupper((unsigned char)*p);
    }
}

static char* miyoo_base_dir_dup(const char* save_dir_override) {
    if (save_dir_override && save_dir_override[0]) return SDL_strdup(save_dir_override);
    char* b = SDL_GetBasePath();
    if (b) return b;
    return SDL_strdup("./");
}

static void miyoo_get_ui_cfg_path(char* buf, size_t sz, const char* save_dir_override) {
    char* base = miyoo_base_dir_dup(save_dir_override);
    snprintf(buf, sz, "%smiyoo_ui.cfg", base ? base : "");
    if (base) SDL_free(base);
}

static void miyoo_get_configured_rom_path(char* buf, size_t sz, const char* save_dir_override) {
    char* base = miyoo_base_dir_dup(save_dir_override);
    snprintf(buf, sz, "%sgame_rom.gbc", base ? base : "");
    if (base) SDL_free(base);
}

static void miyoo_save_ui_cfg(const char* save_dir_override) {
    char cfgp[512];
    miyoo_get_ui_cfg_path(cfgp, sizeof(cfgp), save_dir_override);
    char txt[1024];
    const char* ov_id = (g_ov_index >= 0 && g_ov_index < g_ov_count && g_ov_list[g_ov_index].path[0])
        ? g_ov_list[g_ov_index].path
        : ((g_ov_count > 0) ? g_ov_list[g_ov_index].label : "DESLIGADO");
    int len = snprintf(txt, sizeof(txt),
                       "slot = %d\n"
                       "auto_save_poweroff = %d\n"
                       "auto_load_boot = %d\n"
                       "overlay_idx = %d\n"
                       "overlay = %s\n"
                       "rom_edition = %s\n",
                       g_active_slot,
                       g_auto_save_poweroff ? 1 : 0,
                       g_auto_load_boot ? 1 : 0,
                       g_ov_index,
                       ov_id,
                       g_rom_edition);
    if (len > 0) miyoo_atomic_write_sync(cfgp, txt, (size_t)len);
}

static void miyoo_init_overlays(const char* save_dir_override) {
    g_ov_count = 0;
    const char* builtins[OV_BUILTIN_COUNT] = {
        "DESLIGADO (534X480)",
        "GRADE LCD GBC",
        "SCANLINES SUAVES",
        "GRADE GBC 3X (480X432)"
    };
    for (int i = 0; i < OV_BUILTIN_COUNT; i++) {
        g_ov_list[g_ov_count].builtin_id = i;
        g_ov_list[g_ov_count].path[0] = '\0';
        snprintf(g_ov_list[g_ov_count].label, sizeof(g_ov_list[0].label), "%s", builtins[i]);
        g_ov_count++;
    }

    char* base = miyoo_base_dir_dup(save_dir_override);
    if (base) {
        char ovdir[512], savdir[512];
        snprintf(ovdir, sizeof(ovdir), "%soverlays", base);
        gbrt_mkdir(ovdir);
        snprintf(savdir, sizeof(savdir), "%ssaves", base);
        gbrt_mkdir(savdir);
        miyoo_scan_overlay_dir(ovdir, "SD: ");
        SDL_free(base);
    }

    miyoo_scan_overlay_dir("/mnt/SDCARD/RetroArch/.retroarch/overlay/GB-GBC/Frame-Grid", "RA: ");
    miyoo_scan_overlay_dir("/mnt/SDCARD/RetroArch/.retroarch/overlay/GB-GBC/Frame", "RA: ");
    miyoo_scan_overlay_dir("/mnt/SDCARD/RetroArch/.retroarch/overlay/GB-GBC/Offset_(filter-required)", "RA: ");
    miyoo_scan_overlay_dir("/mnt/SDCARD/RetroArch/.retroarch/overlay/GB-GBC/Colorcast", "RA: ");

    int want_idx = 0;
    char want_ov[512] = "";
    char cfgp[512];
    miyoo_get_ui_cfg_path(cfgp, sizeof(cfgp), save_dir_override);
    FILE* f = fopen(cfgp, "r");
    if (f) {
        char line[600];
        while (fgets(line, sizeof(line), f)) {
            char* nl = strchr(line, '\n'); if (nl) *nl = '\0';
            char* cr = strchr(line, '\r'); if (cr) *cr = '\0';
            if (strncmp(line, "slot = ", 7) == 0) {
                int s = atoi(line + 7);
                if (s >= 1 && s <= 4) { g_active_slot = s; g_load_slot = s; }
            } else if (strncmp(line, "auto_save_poweroff = ", 21) == 0) {
                g_auto_save_poweroff = atoi(line + 21) != 0;
            } else if (strncmp(line, "auto_load_boot = ", 17) == 0) {
                g_auto_load_boot = atoi(line + 17) != 0;
            } else if (strncmp(line, "overlay_idx = ", 14) == 0) {
                want_idx = atoi(line + 14);
            } else if (strncmp(line, "overlay = ", 10) == 0) {
                snprintf(want_ov, sizeof(want_ov), "%s", line + 10);
            } else if (strncmp(line, "rom_edition = ", 14) == 0) {
                snprintf(g_rom_edition, sizeof(g_rom_edition), "%s", line + 14);
            }
        }
        fclose(f);
    }

    if (want_ov[0]) {
        for (int i = 0; i < g_ov_count; i++) {
            if ((g_ov_list[i].path[0] && strcmp(g_ov_list[i].path, want_ov) == 0) ||
                strcmp(g_ov_list[i].label, want_ov) == 0) {
                want_idx = i;
                break;
            }
        }
    }
    miyoo_apply_overlay_index(want_idx);
}

/* Compose one 640x480 frame (in 180-deg rotated /dev/fb0 space) into `dst_page` */
static void miyoo_compose_fb_page(uint32_t* dst_page, const uint32_t* fb_work, bool full_repaint) {
    if (full_repaint) {
        if (g_ov_has_image) {
            uint32_t border_row[640];
            for (int y = 0; y < 480; y++) {
                const uint32_t* src_ov = g_ov_premul + y * 640;
                for (int x = 0; x < 640; x++) border_row[x] = 0xFF000000u | src_ov[x];
                memcpy(dst_page + y * 640, border_row, 640 * sizeof(uint32_t));
            }
        } else {
            memset(dst_page, 0, 640 * 480 * sizeof(uint32_t));
        }
    }

    const int vw = g_vp_w, vh = g_vp_h;
    const int builtin = (!g_ov_has_image && g_ov_index < OV_BUILTIN_COUNT)
        ? g_ov_list[g_ov_index].builtin_id
        : OV_BUILTIN_OFF;

    uint32_t srow[160];
    uint32_t row_buf[640];
    uint32_t out_row[640];
    int prev_y0 = -1, prev_yw = -1;

    for (int dy = 0; dy < vh; dy++) {
        int y0 = g_dyn_ylut_i0[dy];
        int yw = g_dyn_ylut_w1[dy];
        if (y0 != prev_y0 || yw != prev_yw) {
            prev_y0 = y0; prev_yw = yw;
            const uint32_t* __restrict r0 = fb_work + y0 * 160;
            const uint32_t* __restrict src = r0;
            if (yw != 0) {
                const uint32_t* __restrict r1 = fb_work + g_dyn_ylut_i1[dy] * 160;
                uint32_t iw = 256u - (uint32_t)yw;
                for (int x = 0; x < 160; x++) {
                    uint32_t a = r0[x], b = r1[x];
                    uint32_t rb = (((a & 0x00FF00FFu) * iw + (b & 0x00FF00FFu) * (uint32_t)yw) >> 8) & 0x00FF00FFu;
                    uint32_t g  = (((a & 0x0000FF00u) * iw + (b & 0x0000FF00u) * (uint32_t)yw) >> 8) & 0x0000FF00u;
                    srow[x] = 0xFF000000u | rb | g;
                }
                src = srow;
            }
            for (int dx = 0; dx < vw; dx++) {
                uint32_t xw = g_dyn_xlut_w1[dx];
                uint32_t a  = src[g_dyn_xlut_i0[dx]];
                uint32_t b  = src[g_dyn_xlut_i1[dx]];
                uint32_t iw = 256u - xw;
                uint32_t rb = (((a & 0x00FF00FFu) * iw + (b & 0x00FF00FFu) * xw) >> 8) & 0x00FF00FFu;
                uint32_t g  = (((a & 0x0000FF00u) * iw + (b & 0x0000FF00u) * xw) >> 8) & 0x0000FF00u;
                row_buf[dx] = 0xFF000000u | rb | g;
            }
        }

        int fby = g_vp_fby + dy;
        uint32_t* dst = dst_page + fby * 640 + g_vp_fbx;

        if (g_ov_has_image && g_ov_has_inner_blend) {
            int bmin = g_ov_row_bmin[dy];
            int bmax = g_ov_row_bmax[dy];
            if (bmax < bmin) {
                memcpy(dst, row_buf, (size_t)vw * sizeof(uint32_t));
            } else {
                if (bmin > 0)
                    memcpy(out_row, row_buf, (size_t)bmin * sizeof(uint32_t));
                const uint32_t* __restrict ovp = g_ov_premul + fby * 640 + g_vp_fbx;
                const uint16_t* __restrict ovi = g_ov_inva   + fby * 640 + g_vp_fbx;
                for (int dx = bmin; dx <= bmax; dx++) {
                    uint32_t inv = ovi[dx];
                    uint32_t c   = row_buf[dx];
                    uint32_t rb  = (((c & 0x00FF00FFu) * inv) >> 8) & 0x00FF00FFu;
                    uint32_t g   = (((c & 0x0000FF00u) * inv) >> 8) & 0x0000FF00u;
                    out_row[dx]  = 0xFF000000u | (ovp[dx] + (rb | g));
                }
                if (bmax + 1 < vw)
                    memcpy(out_row + bmax + 1, row_buf + bmax + 1, (size_t)(vw - 1 - bmax) * sizeof(uint32_t));
                memcpy(dst, out_row, (size_t)vw * sizeof(uint32_t));
            }
        } else if (builtin == OV_BUILTIN_SCANLINES && (dy % 3) == 0) {
            for (int dx = 0; dx < vw; dx++) {
                uint32_t c  = row_buf[dx];
                uint32_t rb = (((c & 0x00FF00FFu) * 196u) >> 8) & 0x00FF00FFu;
                uint32_t g  = (((c & 0x0000FF00u) * 196u) >> 8) & 0x0000FF00u;
                out_row[dx] = 0xFF000000u | rb | g;
            }
            memcpy(dst, out_row, (size_t)vw * sizeof(uint32_t));
        } else if (builtin == OV_BUILTIN_LCD_FULL || builtin == OV_BUILTIN_LCD_3X) {
            bool y_edge = (dy == 0) || (g_dyn_ylut_i0[dy] != g_dyn_ylut_i0[dy - 1]);
            const uint16_t* __restrict xmul = y_edge ? g_lcd_xmul_yedge : g_lcd_xmul_row;
            for (int dx = 0; dx < vw; dx++) {
                uint32_t mul = xmul[dx];
                uint32_t c   = row_buf[dx];
                uint32_t rb  = (((c & 0x00FF00FFu) * mul) >> 8) & 0x00FF00FFu;
                uint32_t g   = (((c & 0x0000FF00u) * mul) >> 8) & 0x0000FF00u;
                out_row[dx]  = 0xFF000000u | rb | g;
            }
            memcpy(dst, out_row, (size_t)vw * sizeof(uint32_t));
        } else {
            memcpy(dst, row_buf, (size_t)vw * sizeof(uint32_t));
        }
    }
}

/* ============================================================================
 * Slotted Save / Load States (Slot 0 = AUTO, Slots 1..4 = User) + Auto-Save
 * ========================================================================== */

static void miyoo_get_slot_state_path(int slot, char* buf, size_t sz, const char* save_dir_override) {
    char* base = miyoo_base_dir_dup(save_dir_override);
    if (slot == 0)      snprintf(buf, sz, "%ssavestate_auto.bin", base ? base : "");
    else if (slot < 0)  snprintf(buf, sz, "%ssavestate.bin", base ? base : "");
    else                snprintf(buf, sz, "%ssavestate_%d.bin", base ? base : "", slot);
    if (base) SDL_free(base);
}

static void miyoo_get_zelda_sav_path(char* buf, size_t sz, const char* save_dir_override) {
    char* base = miyoo_base_dir_dup(save_dir_override);
    snprintf(buf, sz, "%sZELDA.sav", base ? base : "");
    if (base) SDL_free(base);
}

static bool miyoo_slot_state_exists(int slot, const char* save_dir_override) {
    char path[512];
    miyoo_get_slot_state_path(slot, path, sizeof(path), save_dir_override);
    struct stat st;
    return stat(path, &st) == 0 && st.st_size > 1024;
}

static bool miyoo_save_state_to_slot(GBContext* ctx, int slot);
static bool miyoo_load_state_from_slot(GBContext* ctx, int slot);

static bool miyoo_is_in_active_gameplay(GBContext* ctx) {
    if (!ctx || !ctx->rom) return false;
    uint8_t gtype = gb_read8(ctx, 0xDB95);
    return gtype >= 0x02 && gtype <= 0x1F;
}

static bool miyoo_perform_auto_save(GBContext* ctx) {
    if (!ctx || !g_auto_save_poweroff || g_skip_next_exit_autosave) return false;
    if (!miyoo_is_in_active_gameplay(ctx)) return false;
    la_prepare_for_save(ctx);
    bool ok = miyoo_save_state_to_slot(ctx, 0);
    gb_context_save_ram(ctx);
    if (ok) fprintf(stderr, "[AUTOSAVE] Saved savestate_auto.bin + ZELDA.sav cleanly.\n");
    return ok;
}

/* ============================================================================
 * External Save File -> Cartridge Slot / State Slot Importer
 * ========================================================================== */

#define LADX_SRAM_SLOT_SIZE 0x03ADu
static const size_t LADX_SRAM_SLOT_OFFS[3] = { 0x0100u, 0x04ADu, 0x085Au };
static const uint8_t LADX_SRAM_MAGIC[5]    = { 0x01, 0x03, 0x05, 0x07, 0x09 };

enum {
    MM_IMP_NONE = 0,
    MM_IMP_BATTERY_SAV,
    MM_IMP_SAVE_STATE
};

#define MAX_IMPORT_FILES 64

struct MiyooImportEntry {
    char    label[64];
    char    path[512];
    int     kind;
    bool    slot_used[3];
    size_t  file_size;
};

static MiyooImportEntry g_imp_list[MAX_IMPORT_FILES];
static int              g_imp_count = 0;

static bool miyoo_sram_buf_slot_used(const uint8_t* buf, size_t sz, int slot_idx_0_to_2) {
    if (!buf || slot_idx_0_to_2 < 0 || slot_idx_0_to_2 > 2) return false;
    size_t off = LADX_SRAM_SLOT_OFFS[slot_idx_0_to_2];
    if (sz < off + LADX_SRAM_SLOT_SIZE) return false;
    return memcmp(buf + off, LADX_SRAM_MAGIC, 5) == 0;
}

static bool miyoo_str_has_ci(const char* hay, const char* needle) {
    if (!hay || !needle) return false;
    size_t nl = strlen(needle);
    for (const char* p = hay; *p; p++) {
        if (strncasecmp(p, needle, nl) == 0) return true;
    }
    return false;
}

static void miyoo_try_add_import_file(const char* fullpath, const char* prefix,
                                      const char* fname, bool require_ladx_match,
                                      const char* preferred_stem) {
    if (g_imp_count >= MAX_IMPORT_FILES) return;
    for (int i = 0; i < g_imp_count; i++) {
        if (strcmp(g_imp_list[i].path, fullpath) == 0) return;
    }

    size_t flen = strlen(fname);
    if (flen < 4) return;
    if (miyoo_str_has_ci(fname, ".tmp") || miyoo_str_has_ci(fname, ".rtc") ||
        miyoo_str_has_ci(fname, ".cfg") || miyoo_str_has_ci(fname, ".png") ||
        miyoo_str_has_ci(fname, ".log") || miyoo_str_has_ci(fname, ".sh")  ||
        miyoo_str_has_ci(fname, ".gbc") || miyoo_str_has_ci(fname, ".zip"))
        return;

    bool ext_ok = miyoo_str_has_ci(fname, ".sav") || miyoo_str_has_ci(fname, ".srm") ||
                  miyoo_str_has_ci(fname, ".bin") || miyoo_str_has_ci(fname, ".state") ||
                  miyoo_str_has_ci(fname, ".st");
    if (!ext_ok) return;

    struct stat st;
    if (stat(fullpath, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0x0C07 || st.st_size > (2 * 1024 * 1024))
        return;

    FILE* f = fopen(fullpath, "rb");
    if (!f) return;
    uint8_t hdr[4096];
    size_t nread = fread(hdr, 1, sizeof(hdr), f);
    fclose(f);
    if (nread < 16) return;

    uint32_t magic32 = 0;
    memcpy(&magic32, hdr, 4);

    int kind = MM_IMP_NONE;
    bool used[3] = { false, false, false };
    bool matches_stem = (preferred_stem && preferred_stem[0] && miyoo_str_has_ci(fname, preferred_stem));

    if (magic32 == 0x4C415353u) {
        kind = MM_IMP_SAVE_STATE;
    } else if (st.st_size == 8192 || st.st_size == 32768 || st.st_size == 65536 || st.st_size == 131072 ||
               miyoo_str_has_ci(fname, ".sav") || miyoo_str_has_ci(fname, ".srm")) {
        for (int s = 0; s < 3; s++)
            used[s] = miyoo_sram_buf_slot_used(hdr, nread, s);
        bool has_any_ladx_magic = used[0] || used[1] || used[2];
        bool name_matches_zelda = matches_stem ||
                                  miyoo_str_has_ci(fname, "zelda") ||
                                  miyoo_str_has_ci(fname, "link")  ||
                                  miyoo_str_has_ci(fname, "awakening") ||
                                  miyoo_str_has_ci(fname, "ladx");
        if (require_ladx_match && !has_any_ladx_magic && !name_matches_zelda)
            return;
        kind = MM_IMP_BATTERY_SAV;
    }

    if (kind == MM_IMP_NONE) return;

    /* Insert stem-matched saves right at index 0 so the user's own ROM save is first! */
    int ins = g_imp_count++;
    if (matches_stem && ins > 0) {
        memmove(&g_imp_list[1], &g_imp_list[0], (size_t)ins * sizeof(MiyooImportEntry));
        ins = 0;
    }

    MiyooImportEntry& e = g_imp_list[ins];
    snprintf(e.path, sizeof(e.path), "%s", fullpath);
    snprintf(e.label, sizeof(e.label), "%s%s", prefix ? prefix : "", fname);
    for (char* p = e.label; *p; p++)
        *p = (char)toupper((unsigned char)*p);
    e.kind = kind;
    e.slot_used[0] = used[0];
    e.slot_used[1] = used[1];
    e.slot_used[2] = used[2];
    e.file_size = (size_t)st.st_size;
}

static void miyoo_scan_import_dir(const char* dirpath, const char* prefix,
                                  bool require_ladx_match, const char* skip_exact_path,
                                  const char* preferred_stem) {
    DIR* d = opendir(dirpath);
    if (!d) return;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL && g_imp_count < MAX_IMPORT_FILES) {
        if (ent->d_name[0] == '.') continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dirpath, ent->d_name);
        if (skip_exact_path && strcmp(full, skip_exact_path) == 0) continue;
        miyoo_try_add_import_file(full, prefix, ent->d_name, require_ladx_match, preferred_stem);
    }
    closedir(d);
}

static void miyoo_refresh_import_files(const char* save_dir_override,
                                       const char* extra_rom_dir,
                                       const char* preferred_stem,
                                       bool include_active_sav) {
    g_imp_count = 0;

    char* base = miyoo_base_dir_dup(save_dir_override);
    char active_zelda_sav[512] = "";

    if (base) {
        char base_clean[512];
        snprintf(base_clean, sizeof(base_clean), "%s", base);
        size_t bl = strlen(base_clean);
        while (bl > 1 && (base_clean[bl - 1] == '/' || base_clean[bl - 1] == '\\'))
            base_clean[--bl] = '\0';

        snprintf(active_zelda_sav, sizeof(active_zelda_sav), "%s/ZELDA.sav", base_clean);

        char saves_sub[512];
        snprintf(saves_sub, sizeof(saves_sub), "%s/saves", base_clean);
        gbrt_mkdir(saves_sub);
        miyoo_scan_import_dir(saves_sub, "SAVES/", false, active_zelda_sav, preferred_stem);
        miyoo_scan_import_dir(base_clean, "PORT/", false, active_zelda_sav, preferred_stem);
        SDL_free(base);
    }

    if (extra_rom_dir && extra_rom_dir[0]) {
        miyoo_scan_import_dir(extra_rom_dir, "ROMDIR/", false, active_zelda_sav, preferred_stem);
    }

    const char* env_save_scan = getenv("LADX_SAVE_SCAN_DIR");
    if (env_save_scan && env_save_scan[0]) {
        miyoo_scan_import_dir(env_save_scan, "SCAN/", false, active_zelda_sav, preferred_stem);
    }

    const char* onion_roots[2] = {
        "/mnt/SDCARD/Saves/CurrentProfile/saves",
        "/mnt/SDCARD/RetroArch/.retroarch/saves"
    };
    for (int r = 0; r < 2; r++) {
        miyoo_scan_import_dir(onion_roots[r], "ONION/", true, active_zelda_sav, preferred_stem);
        DIR* rd = opendir(onion_roots[r]);
        if (rd) {
            struct dirent* ent;
            while ((ent = readdir(rd)) != NULL && g_imp_count < MAX_IMPORT_FILES) {
                if (ent->d_name[0] == '.') continue;
                char sub[512], pfx_sub[48];
                snprintf(sub, sizeof(sub), "%s/%s", onion_roots[r], ent->d_name);
                struct stat st;
                if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
                    snprintf(pfx_sub, sizeof(pfx_sub), "%.10s/", ent->d_name);
                    miyoo_scan_import_dir(sub, pfx_sub, true, active_zelda_sav, preferred_stem);
                }
            }
            closedir(rd);
        }
    }

    if (include_active_sav && active_zelda_sav[0]) {
        miyoo_try_add_import_file(active_zelda_sav, "ATUAL: ", "ZELDA.sav", false, NULL);
    }
}

static void miyoo_soft_reset_cartridge(GBContext* ctx) {
    if (!ctx) return;
    if (ctx->wram) memset(ctx->wram, 0, 0x1000 * 8);
    if (ctx->vram) memset(ctx->vram, 0, 0x2000 * 2);
    if (ctx->oam)  memset(ctx->oam,  0, 0xA0);
    if (ctx->hram) memset(ctx->hram, 0, 0x7F);
    if (ctx->io)   memset(ctx->io,   0, 0x81);
    ctx->vram_bank = 0;
    ctx->ram_bank  = 0;
    ctx->speed_switch_halt = 0;
    ctx->cycles = 0;
    ctx->frame_cycles = 0;
    ctx->last_sync_cycles = 0;
    ctx->frame_done = 0;
    if (ctx->ppu) ppu_reset((GBPPU*)ctx->ppu);
    gb_context_reset(ctx, true);
    if (ctx->apu) gb_audio_set_sample_rate(ctx->apu, g_audio_actual_rate);
    la_on_state_loaded(ctx);
}

/* Works both pre-boot (ctx == NULL, modifies ZELDA.sav directly on disk!) and
 * in-game (ctx != NULL, updates ctx->eram + ZELDA.sav and soft-resets cart!). */
static bool miyoo_import_battery_save_file(GBContext* ctx, const char* src_path,
                                           int src_slot, int dst_slot,
                                           const char* save_dir_override) {
    if (!src_path || !*src_path) return false;

    const size_t target_sz = (ctx && ctx->eram && ctx->eram_size >= 0x8000) ? ctx->eram_size : 0x8000u;
    FILE* f = fopen(src_path, "rb");
    if (!f) return false;
    uint8_t* src_buf = (uint8_t*)calloc(1, target_sz);
    if (!src_buf) { fclose(f); return false; }
    size_t nread = fread(src_buf, 1, target_sz, f);
    fclose(f);
    if (nread < 0x0C07) { free(src_buf); return false; }

    char sav_path[512];
    miyoo_get_zelda_sav_path(sav_path, sizeof(sav_path), save_dir_override);

    uint8_t* dst_buf = (uint8_t*)calloc(1, target_sz);
    if (!dst_buf) { free(src_buf); return false; }

    if (ctx && ctx->eram && ctx->eram_size >= 0x0C07) {
        la_prepare_for_save(ctx);
        memcpy(dst_buf, ctx->eram, ctx->eram_size < target_sz ? ctx->eram_size : target_sz);
    } else {
        FILE* ef = fopen(sav_path, "rb");
        if (ef) {
            size_t er = fread(dst_buf, 1, target_sz, ef);
            (void)er;
            fclose(ef);
        }
    }

    if (src_slot == 0 || dst_slot == 0) {
        for (int s = 0; s < 3; s++) {
            memcpy(dst_buf + LADX_SRAM_SLOT_OFFS[s],
                   src_buf + LADX_SRAM_SLOT_OFFS[s],
                   LADX_SRAM_SLOT_SIZE);
        }
    } else if (src_slot >= 1 && src_slot <= 3 && dst_slot >= 1 && dst_slot <= 3) {
        memcpy(dst_buf + LADX_SRAM_SLOT_OFFS[dst_slot - 1],
               src_buf + LADX_SRAM_SLOT_OFFS[src_slot - 1],
               LADX_SRAM_SLOT_SIZE);
    } else {
        free(src_buf);
        free(dst_buf);
        return false;
    }
    free(src_buf);

    bool ok = miyoo_atomic_write_sync(sav_path, dst_buf, target_sz);
    if (ok && ctx && ctx->eram && ctx->eram_size >= 0x0C07) {
        memcpy(ctx->eram, dst_buf, ctx->eram_size < target_sz ? ctx->eram_size : target_sz);
    }
    free(dst_buf);
    if (!ok) return false;

    char auto_path[512];
    miyoo_get_slot_state_path(0, auto_path, sizeof(auto_path), save_dir_override);
    unlink(auto_path);
    miyoo_sync_parent_dir(auto_path);

    if (ctx && ctx->rom) {
        miyoo_soft_reset_cartridge(ctx);
    }
    return true;
}

static bool miyoo_import_state_file_to_slot(GBContext* ctx, const char* src_path,
                                            int dst_slot, bool load_now,
                                            const char* save_dir_override) {
    if (!src_path || dst_slot < 1 || dst_slot > 4) return false;
    FILE* f = fopen(src_path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long sz = ftell(f);
    if (sz < 1024 || sz > (2 * 1024 * 1024)) { fclose(f); return false; }
    rewind(f);
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (nread != (size_t)sz) { free(buf); return false; }

    char dst_path[512];
    miyoo_get_slot_state_path(dst_slot, dst_path, sizeof(dst_path), save_dir_override);
    bool ok = (strcmp(src_path, dst_path) == 0) ? true : miyoo_atomic_write_sync(dst_path, buf, (size_t)sz);
    free(buf);
    if (!ok) return false;

    g_active_slot = dst_slot;
    g_load_slot   = dst_slot;
    miyoo_save_ui_cfg(save_dir_override);

    if (load_now && ctx && ctx->rom) {
        if (!miyoo_load_state_from_slot(ctx, dst_slot)) return false;
        la_on_state_loaded(ctx);
        gb_context_save_ram(ctx);
    }
    return true;
}

/* ============================================================================
 * 640x480 Software UI Canvas & Font Renderer (/dev/fb0 + SDL2 Desktop Fallback)
 * ========================================================================== */

static const uint8_t MM_FONT5X7[96][5] = {
    /* 32 ' ' */ {0x00,0x00,0x00,0x00,0x00},
    /* 33 '!' */ {0x00,0x00,0x5F,0x00,0x00},
    /* 34 '"' */ {0x00,0x07,0x00,0x07,0x00},
    /* 35 '#' */ {0x14,0x7F,0x14,0x7F,0x14},
    /* 36 '$' */ {0x24,0x2A,0x7F,0x2A,0x12},
    /* 37 '%' */ {0x23,0x13,0x08,0x64,0x62},
    /* 38 '&' */ {0x36,0x49,0x55,0x22,0x50},
    /* 39 ''' */ {0x00,0x05,0x03,0x00,0x00},
    /* 40 '(' */ {0x00,0x1C,0x22,0x41,0x00},
    /* 41 ')' */ {0x00,0x41,0x22,0x1C,0x00},
    /* 42 '*' */ {0x14,0x08,0x3E,0x08,0x14},
    /* 43 '+' */ {0x08,0x08,0x3E,0x08,0x08},
    /* 44 ',' */ {0x00,0x50,0x30,0x00,0x00},
    /* 45 '-' */ {0x08,0x08,0x08,0x08,0x08},
    /* 46 '.' */ {0x00,0x60,0x60,0x00,0x00},
    /* 47 '/' */ {0x20,0x10,0x08,0x04,0x02},
    /* 48 '0' */ {0x3E,0x51,0x49,0x45,0x3E},
    /* 49 '1' */ {0x00,0x42,0x7F,0x40,0x00},
    /* 50 '2' */ {0x42,0x61,0x51,0x49,0x46},
    /* 51 '3' */ {0x21,0x41,0x45,0x4B,0x31},
    /* 52 '4' */ {0x18,0x14,0x12,0x7F,0x10},
    /* 53 '5' */ {0x27,0x45,0x45,0x45,0x39},
    /* 54 '6' */ {0x3C,0x4A,0x49,0x49,0x30},
    /* 55 '7' */ {0x01,0x71,0x09,0x05,0x03},
    /* 56 '8' */ {0x36,0x49,0x49,0x49,0x36},
    /* 57 '9' */ {0x06,0x49,0x49,0x29,0x1E},
    /* 58 ':' */ {0x00,0x36,0x36,0x00,0x00},
    /* 59 ';' */ {0x00,0x56,0x36,0x00,0x00},
    /* 60 '<' */ {0x08,0x14,0x22,0x41,0x00},
    /* 61 '=' */ {0x14,0x14,0x14,0x14,0x14},
    /* 62 '>' */ {0x00,0x41,0x22,0x14,0x08},
    /* 63 '?' */ {0x02,0x01,0x51,0x09,0x06},
    /* 64 '@' */ {0x32,0x49,0x79,0x41,0x3E},
    /* 65 'A' */ {0x7E,0x11,0x11,0x11,0x7E},
    /* 66 'B' */ {0x7F,0x49,0x49,0x49,0x36},
    /* 67 'C' */ {0x3E,0x41,0x41,0x41,0x22},
    /* 68 'D' */ {0x7F,0x41,0x41,0x22,0x1C},
    /* 69 'E' */ {0x7F,0x49,0x49,0x49,0x41},
    /* 70 'F' */ {0x7F,0x09,0x09,0x09,0x01},
    /* 71 'G' */ {0x3E,0x41,0x49,0x49,0x7A},
    /* 72 'H' */ {0x7F,0x08,0x08,0x08,0x7F},
    /* 73 'I' */ {0x00,0x41,0x7F,0x41,0x00},
    /* 74 'J' */ {0x20,0x40,0x41,0x3F,0x01},
    /* 75 'K' */ {0x7F,0x08,0x14,0x22,0x41},
    /* 76 'L' */ {0x7F,0x40,0x40,0x40,0x40},
    /* 77 'M' */ {0x7F,0x02,0x0C,0x02,0x7F},
    /* 78 'N' */ {0x7F,0x04,0x08,0x10,0x7F},
    /* 79 'O' */ {0x3E,0x41,0x41,0x41,0x3E},
    /* 80 'P' */ {0x7F,0x09,0x09,0x09,0x06},
    /* 81 'Q' */ {0x3E,0x41,0x51,0x21,0x5E},
    /* 82 'R' */ {0x7F,0x09,0x19,0x29,0x46},
    /* 83 'S' */ {0x46,0x49,0x49,0x49,0x31},
    /* 84 'T' */ {0x01,0x01,0x7F,0x01,0x01},
    /* 85 'U' */ {0x3F,0x40,0x40,0x40,0x3F},
    /* 86 'V' */ {0x1F,0x20,0x40,0x20,0x1F},
    /* 87 'W' */ {0x3F,0x40,0x38,0x40,0x3F},
    /* 88 'X' */ {0x63,0x14,0x08,0x14,0x63},
    /* 89 'Y' */ {0x07,0x08,0x70,0x08,0x07},
    /* 90 'Z' */ {0x61,0x51,0x49,0x45,0x43},
    /* 91 '[' */ {0x00,0x7F,0x41,0x41,0x00},
    /* 92 '\' */ {0x02,0x04,0x08,0x10,0x20},
    /* 93 ']' */ {0x00,0x41,0x41,0x7F,0x00},
    /* 94 '^' */ {0x04,0x02,0x01,0x02,0x04},
    /* 95 '_' */ {0x40,0x40,0x40,0x40,0x40},
};

/* Rotated 180-deg canvas buffer (matches /dev/fb0 layout directly; un-rotated on SDL fallback) */
static uint32_t  g_ui_rot_buf[640 * 480];
static SDL_Texture* g_ui_sdl_tex = NULL;

static inline void mm_put_px(uint32_t* fb_page, int sx, int sy, uint32_t col) {
    if ((unsigned)sx < 640u && (unsigned)sy < 480u) {
        fb_page[(479 - sy) * 640 + (639 - sx)] = col;
    }
}

static void mm_blend_rect(uint32_t* fb_page, int x, int y, int w, int h, uint32_t rgb, uint32_t alpha256) {
    uint32_t inv = 256u - alpha256;
    uint32_t prb = (((rgb & 0x00FF00FFu) * alpha256) >> 8) & 0x00FF00FFu;
    uint32_t pg  = (((rgb & 0x0000FF00u) * alpha256) >> 8) & 0x0000FF00u;
    for (int sy = y; sy < y + h; sy++) {
        if ((unsigned)sy >= 480u) continue;
        uint32_t* row = fb_page + (479 - sy) * 640;
        for (int sx = x; sx < x + w; sx++) {
            if ((unsigned)sx >= 640u) continue;
            uint32_t dst = row[639 - sx];
            uint32_t drb = (((dst & 0x00FF00FFu) * inv) >> 8) & 0x00FF00FFu;
            uint32_t dg  = (((dst & 0x0000FF00u) * inv) >> 8) & 0x0000FF00u;
            row[639 - sx] = 0xFF000000u | (prb + drb) | (pg + dg);
        }
    }
}

static void mm_fill_rect(uint32_t* fb_page, int x, int y, int w, int h, uint32_t col) {
    for (int sy = y; sy < y + h; sy++)
        for (int sx = x; sx < x + w; sx++)
            mm_put_px(fb_page, sx, sy, col);
}

static void mm_stroke_rect(uint32_t* fb_page, int x, int y, int w, int h, int thick, uint32_t col) {
    mm_fill_rect(fb_page, x, y, w, thick, col);
    mm_fill_rect(fb_page, x, y + h - thick, w, thick, col);
    mm_fill_rect(fb_page, x, y, thick, h, col);
    mm_fill_rect(fb_page, x + w - thick, y, thick, h, col);
}

static void mm_draw_text(uint32_t* fb_page, int x, int y, const char* s, int scale, uint32_t col, int max_chars) {
    int cx = x;
    int count = 0;
    for (const char* p = s; *p; p++) {
        if (max_chars > 0 && count >= max_chars) break;
        unsigned char ch = (unsigned char)toupper((unsigned char)*p);
        if (ch < 32 || ch >= 96) ch = '?';
        const uint8_t* glyph = MM_FONT5X7[ch - 32];
        for (int gx = 0; gx < 5; gx++) {
            uint8_t bits = glyph[gx];
            for (int gy = 0; gy < 7; gy++) {
                if (bits & (1u << gy)) {
                    for (int dy = 0; dy < scale; dy++)
                        for (int dx = 0; dx < scale; dx++)
                            mm_put_px(fb_page, cx + gx * scale + dx, y + gy * scale + dy, col);
                }
            }
        }
        cx += 6 * scale;
        count++;
    }
}

static void mm_draw_switch_pill(uint32_t* fb_page, int x, int y, bool on) {
    uint32_t bg_col = on ? 0xFF1F6E43u : 0xFF3A2A32u;
    uint32_t bd_col = on ? 0xFF78F098u : 0xFF8C6874u;
    mm_fill_rect(fb_page, x, y, 68, 20, bg_col);
    mm_stroke_rect(fb_page, x, y, 68, 20, 1, bd_col);
    int kx = on ? (x + 46) : (x + 3);
    mm_fill_rect(fb_page, kx, y + 3, 19, 14, on ? 0xFFE8FFF0u : 0xFFC8B8C0u);
    mm_draw_text(fb_page, on ? (x + 8) : (x + 27), y + 3, on ? "ON" : "OFF", 2,
                 on ? 0xFF98FFB4u : 0xFFD8A8B0u, 3);
}

/* Acquire target 640x480 rotated page pointer (direct /dev/fb0 on Miyoo, or RAM buffer on desktop SDL2) */
static uint32_t* mm_begin_ui_page(int* out_hw_page, bool* out_has_2pages) {
#ifdef LA_HAVE_LINUX_FB
    if (g_fb_mem && g_fb_fd >= 0) {
        bool has2 = (g_fb_map_len >= 640 * 480 * 4 * 2) && (g_fb_vinfo.yres_virtual >= 960);
        int pg = has2 ? (g_fb_page & 1) : 0;
        *out_hw_page = pg;
        *out_has_2pages = has2;
        return g_fb_mem + pg * (640 * 480);
    }
#endif
    *out_hw_page = -1;
    *out_has_2pages = false;
    return g_ui_rot_buf;
}

static void mm_end_ui_page(uint32_t* page_ptr, int hw_page, bool has_2pages) {
#ifdef LA_HAVE_LINUX_FB
    if (hw_page >= 0 && g_fb_mem && g_fb_fd >= 0) {
        if (has_2pages) {
            g_fb_vinfo.yoffset = hw_page * 480;
            ioctl(g_fb_fd, FBIOPAN_DISPLAY, &g_fb_vinfo);
            g_fb_page ^= 1;
        }
        return;
    }
#else
    (void)hw_page; (void)has_2pages;
#endif
    /* Desktop SDL2 fallback: un-rotate `page_ptr` into upright 640x480 ARGB8888 texture */
    if (!g_renderer) return;
    if (!g_ui_sdl_tex) {
        g_ui_sdl_tex = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_STREAMING, 640, 480);
    }
    if (!g_ui_sdl_tex) return;
    static uint32_t upright[640 * 480];
    for (int sy = 0; sy < 480; sy++) {
        const uint32_t* srow = page_ptr + (479 - sy) * 640;
        uint32_t* drow = upright + sy * 640;
        for (int sx = 0; sx < 640; sx++) drow[sx] = srow[639 - sx];
    }
    const char* dump_ui = getenv("LADX_DUMP_UI_PPM");
    if (dump_ui && dump_ui[0]) {
        FILE* pf = fopen(dump_ui, "wb");
        if (pf) {
            fprintf(pf, "P6\n640 480\n255\n");
            for (int i = 0; i < 640 * 480; i++) {
                uint32_t p = upright[i];
                uint8_t rgb[3] = { (uint8_t)(p >> 16), (uint8_t)(p >> 8), (uint8_t)p };
                fwrite(rgb, 1, 3, pf);
            }
            fclose(pf);
        }
    }
    SDL_UpdateTexture(g_ui_sdl_tex, NULL, upright, 640 * sizeof(uint32_t));
    SDL_RenderClear(g_renderer);
    SDL_RenderCopy(g_renderer, g_ui_sdl_tex, NULL, NULL);
    SDL_RenderPresent(g_renderer);
}

static uint16_t mm_poll_ui_controls(int* out_menu_down, bool* out_quit_win) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            if (out_quit_win) *out_quit_win = true;
        }
    }
    return la_poll_menu_buttons(out_menu_down);
}

static uint32_t g_last_fb_work[160 * 144];
static bool     g_have_last_fb = false;

/* Include the On-Device Setup Wizard (ROM selector + SD folder browser + Save Importer) */
#include "miyoo_setup_wizard.h"

/* ============================================================================
 * In-Game Central MENU Quick UI (Main Menu + CONFIGURACOES + IMPORTAR SAVE)
 * ========================================================================== */

enum {
    MM_PAGE_MAIN = 0,
    MM_PAGE_SETTINGS,
    MM_PAGE_IMPORT
};

struct MiyooMenuUIState {
    int  page;
    int  sel;
    int  imp_idx;
    int  imp_src_slot;
    int  imp_dst_slot;
};

static void miyoo_sync_import_defaults(GBContext* ctx, MiyooMenuUIState& ui) {
    if (g_imp_count <= 0) return;
    if (ui.imp_idx < 0) ui.imp_idx = g_imp_count - 1;
    if (ui.imp_idx >= g_imp_count) ui.imp_idx = 0;

    const MiyooImportEntry& e = g_imp_list[ui.imp_idx];
    if (e.kind == MM_IMP_BATTERY_SAV) {
        ui.imp_src_slot = 1;
        for (int s = 0; s < 3; s++) {
            if (e.slot_used[s]) { ui.imp_src_slot = s + 1; break; }
        }
        ui.imp_dst_slot = 1;
        if (ctx && ctx->eram && ctx->eram_size >= 0x0C07) {
            for (int s = 0; s < 3; s++) {
                if (!miyoo_sram_buf_slot_used(ctx->eram, ctx->eram_size, s)) {
                    ui.imp_dst_slot = s + 1;
                    break;
                }
            }
        }
    } else {
        ui.imp_src_slot = 1;
        ui.imp_dst_slot = g_active_slot;
    }
}

static void miyoo_present_menu_frame(GBContext* ctx, const MiyooMenuUIState& ui,
                                     const char* toast, const char* save_dir_override) {
    int hw_page = -1;
    bool has_2pages = false;
    uint32_t* page_ptr = mm_begin_ui_page(&hw_page, &has_2pages);

    miyoo_compose_fb_page(page_ptr, g_last_fb_work, true);

    const int bx = 48, by = 28, bw = 544, bh = 424;
    mm_blend_rect(page_ptr, 0, 0, 640, 480, 0x00060A12u, 118);
    mm_blend_rect(page_ptr, bx, by, bw, bh, 0x00101826u, 230);
    mm_stroke_rect(page_ptr, bx, by, bw, bh, 2, 0xFFE8C858u);
    mm_stroke_rect(page_ptr, bx + 4, by + 4, bw - 8, bh - 8, 1, 0xFF4A6488u);

    mm_fill_rect(page_ptr, bx + 6, by + 6, bw - 12, 36, 0xFF1A2840u);
    const char* title = (ui.page == MM_PAGE_SETTINGS) ? "MENU > CONFIGURACOES" :
                        (ui.page == MM_PAGE_IMPORT)   ? "MENU > IMPORTAR SAVE PARA SLOT" :
                                                        "LINK'S AWAKENING DX - MENU";
    mm_draw_text(page_ptr, bx + 20, by + 17, title, 2, 0xFFF8DC70u, 41);
    mm_fill_rect(page_ptr, bx + 6, by + 42, bw - 12, 2, 0xFFE8C858u);

    const char* footer1 = "A:CONFIRMAR  B:VOLTAR  MENU:JOGO  ESQ/DIR:AJUSTAR";
    char footer2[96] = "";

    if (ui.page == MM_PAGE_MAIN) {
        bool save_ok = miyoo_slot_state_exists(g_active_slot, save_dir_override);
        bool load_ok = miyoo_slot_state_exists(g_load_slot, save_dir_override);
        char r1[64], r2[64];
        snprintf(r1, sizeof(r1), "SALVAR ESTADO     < SLOT %d %s >",
                 g_active_slot, save_ok ? "[OK]" : "[--]");
        if (g_load_slot == 0)
            snprintf(r2, sizeof(r2), "CARREGAR ESTADO   < AUTO %s >", load_ok ? "[OK]" : "[--]");
        else
            snprintf(r2, sizeof(r2), "CARREGAR ESTADO   < SLOT %d %s >", g_load_slot, load_ok ? "[OK]" : "[--]");

        const char* rows[8] = {
            "CONTINUAR JOGO",
            r1,
            r2,
            "IMPORTAR SAVE DE ARQUIVO      >",
            "SALVAR NO CARTUCHO (NATIVO)",
            "CONFIGURACOES                 >",
            "TROCAR ROM / ASSISTENTE       >",
            "SAIR DO JOGO"
        };

        for (int i = 0; i < 8; i++) {
            int ry = by + 54 + i * 38;
            if (i == ui.sel) {
                mm_fill_rect(page_ptr, bx + 14, ry - 5, bw - 28, 28, 0xFF28446Cu);
                mm_stroke_rect(page_ptr, bx + 14, ry - 5, bw - 28, 28, 1, 0xFFF8DC70u);
                mm_draw_text(page_ptr, bx + 22, ry + 2, ">", 2, 0xFFF8DC70u, 1);
            }
            uint32_t tc = (i == ui.sel) ? 0xFFFFFFFFu : ((i == 7) ? 0xFFFF9898u : 0xFFC8D6E8u);
            mm_draw_text(page_ptr, bx + 42, ry + 2, rows[i], 2, tc, 41);
        }
        snprintf(footer2, sizeof(footer2), "ROM: %.30s | AUTO-SAVE: %s",
                 g_rom_edition[0] ? g_rom_edition : "LADX DX",
                 g_auto_save_poweroff ? "ON" : "OFF");

    } else if (ui.page == MM_PAGE_SETTINGS) {
        char r2[64];
        snprintf(r2, sizeof(r2), "OVERLAY: < %.25s >",
                 (g_ov_count > 0) ? g_ov_list[g_ov_index].label : "DESLIGADO");
        const char* rows[4] = {
            "AUTO-SAVE AO DESLIGAR",
            "AUTO-CARREGAR AO ABRIR",
            r2,
            "VOLTAR AO MENU"
        };
        for (int i = 0; i < 4; i++) {
            int ry = by + 72 + i * 54;
            if (i == ui.sel) {
                mm_fill_rect(page_ptr, bx + 14, ry - 8, bw - 28, 34, 0xFF28446Cu);
                mm_stroke_rect(page_ptr, bx + 14, ry - 8, bw - 28, 34, 1, 0xFFF8DC70u);
                mm_draw_text(page_ptr, bx + 22, ry + 2, ">", 2, 0xFFF8DC70u, 1);
            }
            mm_draw_text(page_ptr, bx + 42, ry + 2, rows[i], 2,
                         (i == ui.sel) ? 0xFFFFFFFFu : 0xFFC8D6E8u, 41);
            if (i == 0) mm_draw_switch_pill(page_ptr, bx + bw - 96, ry - 1, g_auto_save_poweroff);
            if (i == 1) mm_draw_switch_pill(page_ptr, bx + bw - 96, ry - 1, g_auto_load_boot);
        }
        snprintf(footer2, sizeof(footer2),
                 "SALVA AUTOMATICAMENTE AO APERTAR POWER OU DESLIGAR O CONSOLE");

    } else if (ui.page == MM_PAGE_IMPORT) {
        char r0[64], r1[64], r2[64], r3[64];
        if (g_imp_count <= 0) {
            snprintf(r0, sizeof(r0), "NENHUM SAVE AUTOMATICO ENCONTRADO");
            snprintf(r1, sizeof(r1), "PROCURAR ARQUIVO NO SD CARD...");
            snprintf(r2, sizeof(r2), "ATUALIZAR LISTA");
            snprintf(r3, sizeof(r3), "VOLTAR AO MENU");
            const char* rows[4] = { r0, r1, r2, r3 };
            for (int i = 0; i < 4; i++) {
                int ry = by + 72 + i * 50;
                if (i == ui.sel) {
                    mm_fill_rect(page_ptr, bx + 14, ry - 8, bw - 28, 34, 0xFF28446Cu);
                    mm_stroke_rect(page_ptr, bx + 14, ry - 8, bw - 28, 34, 1, 0xFFF8DC70u);
                    mm_draw_text(page_ptr, bx + 22, ry + 2, ">", 2, 0xFFF8DC70u, 1);
                }
                mm_draw_text(page_ptr, bx + 42, ry + 2, rows[i], 2,
                             (i == ui.sel) ? 0xFFFFFFFFu : 0xFFC8D6E8u, 41);
            }
        } else {
            const MiyooImportEntry& e = g_imp_list[ui.imp_idx];
            snprintf(r0, sizeof(r0), "ARQUIVO (%d/%d): < %.21s >",
                     ui.imp_idx + 1, g_imp_count, e.label);
            if (e.kind == MM_IMP_BATTERY_SAV) {
                if (ui.imp_src_slot == 0) {
                    snprintf(r1, sizeof(r1), "ORIGEM ARQUIVO: < TODOS SLOTS 1-3 >");
                    snprintf(r2, sizeof(r2), "DESTINO JOGO:   < TODOS SLOTS 1-3 >");
                } else {
                    bool s_ok = e.slot_used[ui.imp_src_slot - 1];
                    bool d_ok = (ctx && ctx->eram) ? miyoo_sram_buf_slot_used(ctx->eram, ctx->eram_size, ui.imp_dst_slot - 1) : false;
                    snprintf(r1, sizeof(r1), "ORIGEM ARQUIVO: < SLOT %d %s >",
                             ui.imp_src_slot, s_ok ? "[USADO]" : "[VAZIO]");
                    snprintf(r2, sizeof(r2), "DESTINO JOGO:   < CARTUCHO %d %s >",
                             ui.imp_dst_slot, d_ok ? "[USADO]" : "[LIVRE]");
                }
                snprintf(r3, sizeof(r3), "IMPORTAR PARA O SLOT E ABRIR");
            } else {
                bool d_ok = miyoo_slot_state_exists(ui.imp_dst_slot, save_dir_override);
                snprintf(r1, sizeof(r1), "TIPO: SAVE STATE DO PORT (.BIN)");
                snprintf(r2, sizeof(r2), "DESTINO ESTADO: < SLOT %d %s >",
                         ui.imp_dst_slot, d_ok ? "[USADO]" : "[LIVRE]");
                snprintf(r3, sizeof(r3), "IMPORTAR E CARREGAR ESTADO");
            }

            const char* rows[6] = {
                r0, r1, r2, r3,
                "NAVEGAR PASTAS DO SD CARD...",
                "VOLTAR AO MENU"
            };
            for (int i = 0; i < 6; i++) {
                int ry = by + 58 + i * 44;
                if (i == ui.sel) {
                    mm_fill_rect(page_ptr, bx + 14, ry - 6, bw - 28, 30, 0xFF28446Cu);
                    mm_stroke_rect(page_ptr, bx + 14, ry - 6, bw - 28, 30, 1, 0xFFF8DC70u);
                    mm_draw_text(page_ptr, bx + 22, ry + 2, ">", 2, 0xFFF8DC70u, 1);
                }
                uint32_t tc = (i == ui.sel) ? 0xFFFFFFFFu : ((i == 3) ? 0xFF98F8B0u : 0xFFC8D6E8u);
                mm_draw_text(page_ptr, bx + 42, ry + 2, rows[i], 2, tc, 41);
            }
        }
        snprintf(footer2, sizeof(footer2),
                 "ACEITA .SAV E .SRM (GAMBATTE / SAMEBOY / RETROARCH) E SAVE STATES .BIN");
    }

    mm_fill_rect(page_ptr, bx + 6, by + bh - 52, bw - 12, 1, 0xFF384C68u);
    if (toast && toast[0]) {
        mm_draw_text(page_ptr, bx + 20, by + bh - 42, toast, 2, 0xFF78F098u, 41);
    } else {
        mm_draw_text(page_ptr, bx + 20, by + bh - 40, footer1, 1, 0xFF98ACC4u, 82);
        mm_draw_text(page_ptr, bx + 20, by + bh - 22, footer2, 1, 0xFF7088A4u, 82);
    }

    mm_end_ui_page(page_ptr, hw_page, has_2pages);
}

static void miyoo_run_quick_menu(GBContext* ctx, const char* save_dir_override) {
    if (!ctx) return;

    la_prepare_for_save(ctx);
    if (g_audio_device) SDL_PauseAudioDevice(g_audio_device, 1);

    MiyooMenuUIState ui = { MM_PAGE_MAIN, 0, 0, 1, 1 };
    if (g_load_slot < 0 || g_load_slot > 4) g_load_slot = g_active_slot;

    char toast[64] = "";
    Uint32 toast_until = 0;

    for (int guard = 0; guard < 40; guard++) {
        int mdown = 0; bool qwin = false;
        uint16_t b = mm_poll_ui_controls(&mdown, &qwin);
        if (qwin) { g_miyoo_quit_req = true; return; }
        if (!mdown && !(b & (MM_BT_A | MM_BT_B))) break;
        miyoo_present_menu_frame(ctx, ui, toast, save_dir_override);
        usleep(12000);
    }

    uint16_t prev_b = 0;
    int prev_m = 0;
    Uint32 repeat_next = 0;

    while (true) {
        if (la_poll_power_key()) {
            miyoo_perform_auto_save(ctx);
        }

        int mdown = 0; bool qwin = false;
        uint16_t b = mm_poll_ui_controls(&mdown, &qwin);
        if (qwin) { g_miyoo_quit_req = true; break; }
        Uint32 now = SDL_GetTicks();

        uint16_t edge = (uint16_t)(b & ~prev_b);
        if ((b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT)) && now >= repeat_next) {
            if (!(edge & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT))) {
                edge |= (uint16_t)(b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT));
            }
            repeat_next = now + ((prev_b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT)) ? 110 : 280);
        } else if (!(b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT))) {
            repeat_next = 0;
        }
        int medge = (mdown && !prev_m);
        prev_b = b;
        prev_m = mdown;

        if (medge) break;
        if (edge & MM_BT_B) {
            if (ui.page == MM_PAGE_MAIN) break;
            ui.sel = (ui.page == MM_PAGE_IMPORT) ? 3 : 5;
            ui.page = MM_PAGE_MAIN;
            continue;
        }

        int nrows = (ui.page == MM_PAGE_MAIN) ? 8 :
                    (ui.page == MM_PAGE_SETTINGS) ? 4 :
                    (g_imp_count > 0 ? 6 : 4);

        if (edge & MM_BT_UP)   ui.sel = (ui.sel + nrows - 1) % nrows;
        if (edge & MM_BT_DOWN) ui.sel = (ui.sel + 1) % nrows;

        if (ui.page == MM_PAGE_MAIN) {
            if (edge & (MM_BT_LEFT | MM_BT_RIGHT)) {
                int dir = (edge & MM_BT_RIGHT) ? +1 : -1;
                if (ui.sel == 1) {
                    g_active_slot += dir;
                    if (g_active_slot < 1) g_active_slot = 4;
                    if (g_active_slot > 4) g_active_slot = 1;
                    g_load_slot = g_active_slot;
                    miyoo_save_ui_cfg(save_dir_override);
                } else if (ui.sel == 2) {
                    g_load_slot += dir;
                    if (g_load_slot < 0) g_load_slot = 4;
                    if (g_load_slot > 4) g_load_slot = 0;
                    if (g_load_slot >= 1) {
                        g_active_slot = g_load_slot;
                        miyoo_save_ui_cfg(save_dir_override);
                    }
                }
            }
            if (edge & MM_BT_A) {
                if (ui.sel == 0) {
                    break;
                } else if (ui.sel == 1) {
                    if (miyoo_save_state_to_slot(ctx, g_active_slot)) {
                        gb_context_save_ram(ctx);
                        g_load_slot = g_active_slot;
                        miyoo_save_ui_cfg(save_dir_override);
                        snprintf(toast, sizeof(toast), "SLOT %d E CARTUCHO SALVOS!", g_active_slot);
                    } else {
                        snprintf(toast, sizeof(toast), "ERRO AO SALVAR SLOT %d", g_active_slot);
                    }
                    toast_until = now + 1800;
                } else if (ui.sel == 2) {
                    if (miyoo_slot_state_exists(g_load_slot, save_dir_override) &&
                        miyoo_load_state_from_slot(ctx, g_load_slot)) {
                        la_on_state_loaded(ctx);
                        gb_context_save_ram(ctx);
                        snprintf(toast, sizeof(toast),
                                 (g_load_slot == 0) ? "AUTO-SAVE CARREGADO!" : "ESTADO CARREGADO!");
                        miyoo_present_menu_frame(ctx, ui, toast, save_dir_override);
                        usleep(220000);
                        break;
                    } else {
                        snprintf(toast, sizeof(toast), "ESSE SLOT ESTA VAZIO!");
                        toast_until = now + 1500;
                    }
                } else if (ui.sel == 3) {
                    miyoo_refresh_import_files(save_dir_override, NULL, NULL, true);
                    ui.page = MM_PAGE_IMPORT;
                    ui.sel  = 0;
                    ui.imp_idx = 0;
                    miyoo_sync_import_defaults(ctx, ui);
                } else if (ui.sel == 4) {
                    gb_context_save_ram(ctx);
                    la_request_native_save_combo(6);
                    snprintf(toast, sizeof(toast), "ABRINDO TELA DE SAVE DO JOGO...");
                    miyoo_present_menu_frame(ctx, ui, toast, save_dir_override);
                    usleep(200000);
                    break;
                } else if (ui.sel == 5) {
                    ui.page = MM_PAGE_SETTINGS;
                    ui.sel  = 0;
                } else if (ui.sel == 6) {
                    /* Open On-Device ROM & Save Setup Wizard! */
                    gb_context_save_ram(ctx);
                    char new_rom[512] = "";
                    if (miyoo_run_setup_wizard(save_dir_override, true, new_rom, sizeof(new_rom))) {
                        snprintf(g_pending_rom_path, sizeof(g_pending_rom_path), "%s", new_rom);
                        g_pending_rom_reload = true;
                        g_skip_next_exit_autosave = true;
                        break;
                    }
                    if (g_miyoo_quit_req) break;
                } else if (ui.sel == 7) {
                    if (g_auto_save_poweroff) {
                        miyoo_perform_auto_save(ctx);
                    } else {
                        la_prepare_for_save(ctx);
                        gb_context_save_ram(ctx);
                    }
                    miyoo_save_ui_cfg(save_dir_override);
                    g_miyoo_quit_req = true;
                    break;
                }
            }

        } else if (ui.page == MM_PAGE_SETTINGS) {
            if (edge & (MM_BT_LEFT | MM_BT_RIGHT)) {
                int dir = (edge & MM_BT_RIGHT) ? +1 : -1;
                if (ui.sel == 0)      { g_auto_save_poweroff = !g_auto_save_poweroff; miyoo_save_ui_cfg(save_dir_override); }
                else if (ui.sel == 1) { g_auto_load_boot = !g_auto_load_boot; miyoo_save_ui_cfg(save_dir_override); }
                else if (ui.sel == 2) { miyoo_apply_overlay_index(g_ov_index + dir); miyoo_save_ui_cfg(save_dir_override); }
            }
            if (edge & MM_BT_A) {
                if (ui.sel == 0)      { g_auto_save_poweroff = !g_auto_save_poweroff; miyoo_save_ui_cfg(save_dir_override); }
                else if (ui.sel == 1) { g_auto_load_boot = !g_auto_load_boot; miyoo_save_ui_cfg(save_dir_override); }
                else if (ui.sel == 2) { miyoo_apply_overlay_index(g_ov_index + 1); miyoo_save_ui_cfg(save_dir_override); }
                else if (ui.sel == 3) { ui.page = MM_PAGE_MAIN; ui.sel = 5; }
            }

        } else if (ui.page == MM_PAGE_IMPORT) {
            if (g_imp_count <= 0) {
                if ((edge & MM_BT_A) && ui.sel == 1) {
                    char picked[512] = "";
                    if (miyoo_browse_sd_for_file(false, picked, sizeof(picked))) {
                        const char* bn = strrchr(picked, '/');
                        miyoo_try_add_import_file(picked, "SD/", bn ? bn + 1 : picked, false, NULL);
                        ui.imp_idx = 0;
                        ui.sel = 0;
                        miyoo_sync_import_defaults(ctx, ui);
                    }
                } else if ((edge & MM_BT_A) && ui.sel == 2) {
                    miyoo_refresh_import_files(save_dir_override, NULL, NULL, true);
                    miyoo_sync_import_defaults(ctx, ui);
                } else if ((edge & MM_BT_A) && ui.sel == 3) {
                    ui.page = MM_PAGE_MAIN;
                    ui.sel  = 3;
                }
            } else {
                const MiyooImportEntry& e = g_imp_list[ui.imp_idx];
                if (edge & (MM_BT_LEFT | MM_BT_RIGHT)) {
                    int dir = (edge & MM_BT_RIGHT) ? +1 : -1;
                    if (ui.sel == 0) {
                        ui.imp_idx = (ui.imp_idx + g_imp_count + dir) % g_imp_count;
                        miyoo_sync_import_defaults(ctx, ui);
                    } else if (ui.sel == 1 && e.kind == MM_IMP_BATTERY_SAV) {
                        ui.imp_src_slot = (ui.imp_src_slot + 4 + dir) % 4;
                    } else if (ui.sel == 2) {
                        if (e.kind == MM_IMP_BATTERY_SAV) {
                            if (ui.imp_src_slot != 0) {
                                ui.imp_dst_slot += dir;
                                if (ui.imp_dst_slot < 1) ui.imp_dst_slot = 3;
                                if (ui.imp_dst_slot > 3) ui.imp_dst_slot = 1;
                            }
                        } else {
                            ui.imp_dst_slot += dir;
                            if (ui.imp_dst_slot < 1) ui.imp_dst_slot = 4;
                            if (ui.imp_dst_slot > 4) ui.imp_dst_slot = 1;
                        }
                    }
                }
                if (edge & MM_BT_A) {
                    if (ui.sel == 0) {
                        ui.imp_idx = (ui.imp_idx + 1) % g_imp_count;
                        miyoo_sync_import_defaults(ctx, ui);
                    } else if (ui.sel == 3) {
                        if (e.kind == MM_IMP_BATTERY_SAV) {
                            if (miyoo_import_battery_save_file(ctx, e.path, ui.imp_src_slot,
                                                               ui.imp_dst_slot, save_dir_override)) {
                                snprintf(toast, sizeof(toast),
                                         (ui.imp_src_slot == 0) ? "SLOTS 1-3 IMPORTADOS!" : "SAVE IMPORTADO PARA O SLOT!");
                                miyoo_present_menu_frame(ctx, ui, toast, save_dir_override);
                                usleep(320000);
                                break;
                            } else {
                                snprintf(toast, sizeof(toast), "FALHA AO IMPORTAR ARQUIVO .SAV!");
                                toast_until = now + 1800;
                            }
                        } else {
                            if (miyoo_import_state_file_to_slot(ctx, e.path, ui.imp_dst_slot,
                                                                true, save_dir_override)) {
                                snprintf(toast, sizeof(toast), "ESTADO IMPORTADO NO SLOT %d!", ui.imp_dst_slot);
                                miyoo_present_menu_frame(ctx, ui, toast, save_dir_override);
                                usleep(260000);
                                break;
                            } else {
                                snprintf(toast, sizeof(toast), "FALHA AO IMPORTAR SAVE STATE!");
                                toast_until = now + 1800;
                            }
                        }
                    } else if (ui.sel == 4) {
                        char picked[512] = "";
                        if (miyoo_browse_sd_for_file(false, picked, sizeof(picked))) {
                            const char* bn = strrchr(picked, '/');
                            miyoo_try_add_import_file(picked, "SD/", bn ? bn + 1 : picked, false, NULL);
                            for (int k = 0; k < g_imp_count; k++) {
                                if (strcmp(g_imp_list[k].path, picked) == 0) { ui.imp_idx = k; break; }
                            }
                            ui.sel = 1;
                            miyoo_sync_import_defaults(ctx, ui);
                        }
                    } else if (ui.sel == 5) {
                        ui.page = MM_PAGE_MAIN;
                        ui.sel  = 3;
                    }
                }
            }
        }

        if (toast[0] && now > toast_until) toast[0] = '\0';
        miyoo_present_menu_frame(ctx, ui, toast, save_dir_override);
        usleep(14000);
    }

    if (!g_miyoo_quit_req) {
        for (int guard = 0; guard < 25; guard++) {
            int mdown = 0; bool qwin = false;
            uint16_t b = mm_poll_ui_controls(&mdown, &qwin);
            if (qwin) { g_miyoo_quit_req = true; break; }
            if (!mdown && !(b & (MM_BT_A | MM_BT_B))) break;
            usleep(10000);
        }
        g_fb_border_dirty = 2;
        if (g_audio_device) SDL_PauseAudioDevice(g_audio_device, 0);
    }
}

#endif /* MIYOO_OVERLAY_MENU_H */
