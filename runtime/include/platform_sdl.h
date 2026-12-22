/**
 * @file platform_sdl.h
 * @brief SDL2 + Miyoo /dev/fb0 platform layer for Link's Awakening DX Remake
 */

#ifndef GB_PLATFORM_SDL_H
#define GB_PLATFORM_SDL_H

#include <stdbool.h>
#include <stdint.h>

#ifndef GBRT_SAVE_NAME
#define GBRT_SAVE_NAME "ladx-remake"
#endif

#ifdef __cplusplus
extern "C" {
#endif

extern uint8_t g_joypad_buttons;
extern uint8_t g_joypad_dpad;

typedef struct GBContext GBContext;

bool    gb_platform_init(int scale);
void    gb_platform_register_context(GBContext* ctx);
void    gb_platform_shutdown(void);
bool    gb_platform_poll_events(GBContext* ctx);
void    gb_platform_render_frame(const uint32_t* framebuffer);
uint8_t gb_platform_get_joypad(void);
void    gb_platform_vsync(void);
void    gb_platform_set_title(const char* title);
void    gb_platform_set_save_dir(const char* path);
void    gb_platform_save_state(GBContext* ctx);
void    gb_platform_load_state(GBContext* ctx);

/*Automation / headless testing hooks */
void    gb_platform_set_input_script(const char* script);
void    gb_platform_set_dump_frames(const char* frames_csv);
void    gb_platform_set_screenshot_prefix(const char* prefix);

/* Dynamic ROM & Power-Off Auto-Save lifecycle hooks */
bool    gb_platform_ensure_rom_ready(char* out_rom_path, int out_sz, bool force_wizard);
void    gb_platform_on_boot(GBContext* ctx);
void    gb_platform_on_exit(GBContext* ctx);
bool    gb_platform_take_pending_reload(char* out_rom_path, int out_sz);

#ifdef __cplusplus
}
#endif

#endif /* GB_PLATFORM_SDL_H */
