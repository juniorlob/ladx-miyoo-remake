/**
 * @file main.c
 * @brief Entry point for Link's Awakening DX — Miyoo Mini Remake Utility.
 *
 * Contains zero copyrighted game data: on first boot (or `--setup`), opens
 * an interactive graphical Setup Wizard right on the Miyoo Mini screen to
 * select any Link's Awakening DX ROM (.gbc or .zip, in any language) and
 * optionally import existing battery saves (.srm / .sav).
 */

#include "gbrt.h"
#include "platform_sdl.h"
#include "audio.h"
#include "ppu.h"
#include "rom_loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

extern int  g_audio_actual_rate;
extern void la_post_frame_restore(GBContext* ctx);
extern void la_prepare_for_save(GBContext* ctx);
extern void la_on_state_loaded(GBContext* ctx);

#ifdef _WIN32
#  define set_env(k, v) _putenv_s(k, v)
#else
#  define set_env(k, v) setenv(k, v, 1)
#endif

static GBContext* g_ctx = NULL;
static int        g_max_frames = 0;
static int        g_frame_count = 0;
static int        g_headless = 0;

static volatile sig_atomic_t g_signal_quit = 0;

static void on_quit_signal(int sig) {
    (void)sig;
    g_signal_quit = 1;
}

static void install_signal_handlers(void) {
#ifndef _WIN32
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_quit_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGHUP,  &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
#else
    signal(SIGINT,  on_quit_signal);
    signal(SIGTERM, on_quit_signal);
#endif
}

static bool boot_rom_into_context(GBContext* ctx, const char* rom_path) {
    uint8_t* rom_bytes = NULL;
    size_t   rom_size  = 0;
    LadxRomInfo info;
    if (!ladx_load_rom_file(rom_path, &rom_bytes, &rom_size, &info)) {
        fprintf(stderr, "[LADX] Failed to load ROM '%s': %s\n", rom_path, info.error_msg);
        return false;
    }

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

    bool ok = gb_context_load_rom(ctx, rom_bytes, rom_size);
    if (ok) {
        ctx->mbc_type = rom_bytes[0x0147];
        gb_audio_set_sample_rate(ctx->apu, g_audio_actual_rate);
        la_on_state_loaded(ctx);
        fprintf(stderr, "[LADX] Loaded '%s' (%s)\n", rom_path, info.edition_label);
    }
    free(rom_bytes);
    return ok;
}

static int frame_step(void) {
    if (g_signal_quit) return 0;

    char reload_rom[512];
    if (gb_platform_take_pending_reload(reload_rom, sizeof(reload_rom))) {
        if (!boot_rom_into_context(g_ctx, reload_rom)) return 0;
    }

    gb_run_frame(g_ctx);
    la_post_frame_restore(g_ctx);
    if (!gb_platform_poll_events(g_ctx)) return 0;
    if (!g_ctx->frame_done) return 1;

    const uint32_t* fb = gb_get_framebuffer(g_ctx);
    if (fb) gb_platform_render_frame(fb);

    gb_reset_frame(g_ctx);
    g_ctx->stopped = 0;
    if (!g_headless) gb_platform_vsync();
    return !(g_max_frames > 0 && ++g_frame_count >= g_max_frames);
}

int main(int argc, char* argv[]) {
    const char* cli_rom  = NULL;
    bool force_setup     = false;

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--rom") == 0 && i + 1 < argc) {
            cli_rom = argv[++i];
        } else if (strcmp(argv[i], "--save-dir") == 0 && i + 1 < argc) {
            gb_platform_set_save_dir(argv[++i]);
        } else if (strcmp(argv[i], "--setup") == 0 || strcmp(argv[i], "--wizard") == 0) {
            force_setup = true;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            g_max_frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--headless") == 0) {
            g_headless = 1;
        } else if (strcmp(argv[i], "--input") == 0 && i + 1 < argc) {
            gb_platform_set_input_script(argv[++i]);
        } else if (strcmp(argv[i], "--dump-frames") == 0 && i + 1 < argc) {
            gb_platform_set_dump_frames(argv[++i]);
        } else if (strcmp(argv[i], "--screenshot-prefix") == 0 && i + 1 < argc) {
            gb_platform_set_screenshot_prefix(argv[++i]);
        } else if (argv[i][0] != '-') {
            cli_rom = argv[i];
        } else {
            fprintf(stderr, "Usage: %s [--setup] [--rom PATH.gbc|.zip] [--save-dir DIR] [--headless] [--frames N]\n", argv[0]);
            return 2;
        }
    }

    if (g_headless) {
        set_env("SDL_VIDEODRIVER", "dummy");
        set_env("SDL_AUDIODRIVER", "dummy");
    }

    install_signal_handlers();

    if (!gb_platform_init(3)) {
        fprintf(stderr, "[LADX] Platform init failed\n");
        return 1;
    }

    char active_rom_path[512] = "";
    if (cli_rom && cli_rom[0]) {
        snprintf(active_rom_path, sizeof(active_rom_path), "%s", cli_rom);
    } else {
        if (!gb_platform_ensure_rom_ready(active_rom_path, sizeof(active_rom_path), force_setup)) {
            gb_platform_shutdown();
            return 0;
        }
    }

    g_ctx = gb_context_create(NULL);
    if (!g_ctx) {
        gb_platform_shutdown();
        return 1;
    }
    gb_platform_register_context(g_ctx);

    if (!boot_rom_into_context(g_ctx, active_rom_path)) {
        /* Configured ROM missing or corrupt -> fall back to On-Device Setup Wizard */
        if (!cli_rom && gb_platform_ensure_rom_ready(active_rom_path, sizeof(active_rom_path), true) &&
            boot_rom_into_context(g_ctx, active_rom_path)) {
            /* Recovered cleanly */
        } else {
            gb_context_destroy(g_ctx);
            gb_platform_shutdown();
            return 1;
        }
    }

    gb_platform_on_boot(g_ctx);

    while (frame_step()) {}

    gb_platform_on_exit(g_ctx);
    gb_platform_shutdown();
    gb_context_destroy(g_ctx);
    return 0;
}
