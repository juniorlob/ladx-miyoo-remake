/*
 * Link's Awakening DX — "Switch remake" style controls for the Miyoo Mini.
 *
 * The recompiled game only understands the Game Boy's two item channels:
 *   B slot (0xDB00) + B button, and A slot (0xDB01) + A button.
 * The remake gives Link dedicated buttons instead:
 *   A = talk/confirm/lift, B = sword, X/Y = items, R = shield, L = dash.
 *
 * We reproduce that without touching generated code: every frame we look at
 * the real pad, borrow the A channel for shield/dash/bracelet and the B
 * channel for sword/items, poke the inventory slots for exactly one frame,
 * and restore them on the next poll.  The game's own CheckItemsToUse then
 * behaves as if those items were equipped, while the real equipment (and the
 * HUD, which is only drawn on room load) stays untouched.
 *
 * This file is driven from gb_platform_input_hook() at the end of
 * gb_platform_poll_events() (see platform_sdl.cpp), i.e. after the runtime
 * has rebuilt g_joypad_* and before the next gb_run_frame().
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdint.h>

#if defined(__linux__) && !defined(__ANDROID__)
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#define LA_HAVE_EVDEV 1
#endif

#include <SDL.h>

#include "gbrt.h"
#include "platform_sdl.h"

/* WRAM addresses (bank 1 during gameplay; gb_read8/gb_write8 handle the bank). */
#define ADDR_INV_B_SLOT     0xDB00
#define ADDR_INV_A_SLOT     0xDB01
#define ADDR_INV_END        0xDB0B
#define ADDR_BRACELET_LVL   0xDB43
#define ADDR_SHIELD_LVL     0xDB44
#define ADDR_ARROW_CNT      0xDB45
#define ADDR_POWDER_CNT     0xDB4C
#define ADDR_BOMB_CNT       0xDB4D
#define ADDR_SWORD_LVL      0xDB4E
#define ADDR_GAMEPLAY_TYPE  0xDB95
#define ADDR_GAMEPLAY_SUB   0xDB96
#define ADDR_DIALOG_STATE   0xC19F

#define GAMEPLAY_INTRO              0x00
#define GAMEPLAY_FILE_SELECT        0x02
#define GAMEPLAY_WORLD              0x0B
#define GAMEPLAY_WORLD_INTERACTIVE  0x07
#define GAMEPLAY_INVENTORY          0x0C
#define GAMEPLAY_WORLD_MAP          0x0E

#define INV_SWORD       0x01
#define INV_BOMBS       0x02
#define INV_BRACELET    0x03
#define INV_SHIELD      0x04
#define INV_BOW         0x05
#define INV_BOOTS       0x08
#define INV_POWDER      0x09

/* Joypad register masks (active low), same layout as the runtime. */
#define PAD_UP     0x04
#define PAD_DOWN   0x08
#define PAD_LEFT   0x02
#define PAD_RIGHT  0x01
#define PAD_A      0x01
#define PAD_B      0x02
#define PAD_SELECT 0x04
#define PAD_START  0x08

typedef struct {
    int key;   /* SDL scancode, -1 = unused */
    int joy;   /* joystick button index, -1 = unused */
} Binding;

typedef struct {
    int modern;
    Binding a, b, x, y;
    Binding l1, l2, r1, r2;
    Binding start, select;
    Binding up, down, left, right;
} LaConfig;

static LaConfig cfg;
static int      inited;
static int      dbg;
static SDL_Joystick* js;
static uint32_t frame_no;

/* One-frame slot pokes (the values the running frame is seeing). */
static int     poked_b, poked_a;
static uint8_t poke_b_val, poke_a_val;
static uint8_t real_b, real_a;
static int     prev_l;
static int     g_native_save_frames = 0;

/* Optional scripted input for headless testing:
 *   LA_TEST_INPUT="100:5:a+b;200:30:r"  (frame:duration:tokens;...)
 * Tokens: up down left right a b x y l r start select, joined with '+'. */
typedef struct { uint32_t start, dur; uint16_t mask; } TestEntry;
#define MAX_TEST 64
static TestEntry tests[MAX_TEST];
static int test_count;

enum {
    BT_UP = 1 << 0, BT_DOWN = 1 << 1, BT_LEFT = 1 << 2, BT_RIGHT = 1 << 3,
    BT_A = 1 << 4, BT_B = 1 << 5, BT_X = 1 << 6, BT_Y = 1 << 7,
    BT_L = 1 << 8, BT_R = 1 << 9, BT_START = 1 << 10, BT_SELECT = 1 << 11
};

/* ------------------------------------------------------------------ config */

static int scancode_for_token(const char* tok) {
    static const struct { const char* name; SDL_Scancode sc; } known[] = {
        { "SPACE",      SDL_SCANCODE_SPACE },
        { "LEFTCTRL",   SDL_SCANCODE_LCTRL },
        { "LCTRL",      SDL_SCANCODE_LCTRL },
        { "CTRL",       SDL_SCANCODE_LCTRL },
        { "LEFTSHIFT",  SDL_SCANCODE_LSHIFT },
        { "LSHIFT",     SDL_SCANCODE_LSHIFT },
        { "SHIFT",      SDL_SCANCODE_LSHIFT },
        { "LEFTALT",    SDL_SCANCODE_LALT },
        { "LALT",       SDL_SCANCODE_LALT },
        { "ALT",        SDL_SCANCODE_LALT },
        { "RIGHTCTRL",  SDL_SCANCODE_RCTRL },
        { "RCTRL",      SDL_SCANCODE_RCTRL },
        { "TAB",        SDL_SCANCODE_TAB },
        { "BACKSPACE",  SDL_SCANCODE_BACKSPACE },
        { "ENTER",      SDL_SCANCODE_RETURN },
        { "RETURN",     SDL_SCANCODE_RETURN },
        { "ESC",        SDL_SCANCODE_ESCAPE },
        { "ESCAPE",     SDL_SCANCODE_ESCAPE },
        { "UP",         SDL_SCANCODE_UP },
        { "DOWN",       SDL_SCANCODE_DOWN },
        { "LEFT",       SDL_SCANCODE_LEFT },
        { "RIGHT",      SDL_SCANCODE_RIGHT },
    };
    char up[32];
    size_t n = strlen(tok);
    if (n >= sizeof(up)) n = sizeof(up) - 1;
    for (size_t i = 0; i < n; i++) up[i] = (char)toupper((unsigned char)tok[i]);
    up[n] = 0;

    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
        if (strcmp(up, known[i].name) == 0) return known[i].sc;

    if (n == 1 && up[0] >= 'A' && up[0] <= 'Z')
        return SDL_SCANCODE_A + (up[0] - 'A');
    if (n == 1 && up[0] >= '0' && up[0] <= '9')
        return SDL_SCANCODE_0 + (up[0] - '0');

    SDL_Scancode sc = SDL_GetScancodeFromName(tok);
    if (sc != SDL_SCANCODE_UNKNOWN) return (int)sc;
    return -1;
}

static void cfg_defaults(void) {
    memset(&cfg, 0, sizeof(cfg));
    cfg.modern = 1;
    cfg.a.key = SDL_SCANCODE_SPACE;      cfg.a.joy = 0;
    cfg.b.key = SDL_SCANCODE_LCTRL;      cfg.b.joy = 1;
    cfg.x.key = SDL_SCANCODE_LSHIFT;     cfg.x.joy = 2;
    cfg.y.key = SDL_SCANCODE_LALT;       cfg.y.joy = 3;
    cfg.l1.key = SDL_SCANCODE_E;         cfg.l1.joy = 4;
    cfg.r1.key = SDL_SCANCODE_T;         cfg.r1.joy = 5;
    cfg.l2.key = SDL_SCANCODE_TAB;       cfg.l2.joy = 6;
    cfg.r2.key = SDL_SCANCODE_BACKSPACE; cfg.r2.joy = 7;
    cfg.select.key = SDL_SCANCODE_RCTRL; cfg.select.joy = 8;
    cfg.start.key = SDL_SCANCODE_RETURN; cfg.start.joy = 9;
    cfg.up.key = SDL_SCANCODE_UP;        cfg.up.joy = 11;
    cfg.down.key = SDL_SCANCODE_DOWN;    cfg.down.joy = 12;
    cfg.left.key = SDL_SCANCODE_LEFT;    cfg.left.joy = 13;
    cfg.right.key = SDL_SCANCODE_RIGHT;  cfg.right.joy = 14;
}

static void write_default_cfg(const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    fputs("# Link's Awakening DX - Miyoo controls\n"
          "# mode: modern (Switch remake: A talk, B sword, X/Y items,\n"
          "#                     R shield, L dash) or classic (GB A/B + shoulders)\n"
          "mode = modern\n"
          "\n# Keyboard (Onion / Red Onion hardware keys)\n"
          "a = SPACE\n"
          "b = LEFTCTRL\n"
          "x = LEFTSHIFT\n"
          "y = LEFTALT\n"
          "l1 = E\n"
          "r1 = T\n"
          "l2 = TAB\n"
          "r2 = BACKSPACE\n"
          "start = ENTER\n"
          "select = RIGHTCTRL\n"
          "up = UP\n"
          "down = DOWN\n"
          "left = LEFT\n"
          "right = RIGHT\n"
          "\n# Joystick buttons (-1 disables). Same indices as SDL sees them.\n"
          "ja = 0\njb = 1\njx = 2\njy = 3\n"
          "jl1 = 4\njr1 = 5\njl2 = 6\njr2 = 7\n"
          "jselect = 8\njstart = 9\n"
          "jup = 11\njdown = 12\njleft = 13\njright = 14\n",
          f);
    fclose(f);
}

static char* trim(char* s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char* e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static void parse_binding(const char* val, Binding* bind, int joy) {
    char tmp[64];
    snprintf(tmp, sizeof tmp, "%s", val);
    /* Joystick lines take one integer; keyboard lines take one key name. */
    if (joy) {
        char* end = NULL;
        long v = strtol(tmp, &end, 10);
        if (end && end != tmp) bind->joy = (int)v;
        else bind->joy = -1;
    } else {
        char* tok = strtok(tmp, " \t,");
        if (tok) bind->key = scancode_for_token(tok);
    }
}

static void load_config(void) {
    cfg_defaults();

    char path[1024];
    char* base = SDL_GetBasePath();
    if (base) {
        snprintf(path, sizeof path, "%scontrols.cfg", base);
        SDL_free(base);
    } else {
        snprintf(path, sizeof path, "controls.cfg");
    }

    FILE* f = fopen(path, "r");
    if (!f) {
        write_default_cfg(path);
        if (dbg) fprintf(stderr, "[LAC] wrote default %s\n", path);
        return;
    }

    char line[256];
    while (fgets(line, sizeof line, f)) {
        char* hash = strchr(line, '#');
        if (hash) *hash = 0;
        char* s = trim(line);
        if (!*s) continue;
        char* eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char* key = trim(s);
        char* val = trim(eq + 1);
        for (char* p = key; *p; p++) *p = (char)tolower((unsigned char)*p);
        if      (!strcmp(key, "mode")) cfg.modern = strcasecmp(val, "classic") != 0;
        else if (!strcmp(key, "a"))    parse_binding(val, &cfg.a, 0);
        else if (!strcmp(key, "b"))    parse_binding(val, &cfg.b, 0);
        else if (!strcmp(key, "x"))    parse_binding(val, &cfg.x, 0);
        else if (!strcmp(key, "y"))    parse_binding(val, &cfg.y, 0);
        else if (!strcmp(key, "l1"))   parse_binding(val, &cfg.l1, 0);
        else if (!strcmp(key, "l2"))   parse_binding(val, &cfg.l2, 0);
        else if (!strcmp(key, "r1"))   parse_binding(val, &cfg.r1, 0);
        else if (!strcmp(key, "r2"))   parse_binding(val, &cfg.r2, 0);
        else if (!strcmp(key, "start"))parse_binding(val, &cfg.start, 0);
        else if (!strcmp(key, "select"))parse_binding(val, &cfg.select, 0);
        else if (!strcmp(key, "up"))   parse_binding(val, &cfg.up, 0);
        else if (!strcmp(key, "down")) parse_binding(val, &cfg.down, 0);
        else if (!strcmp(key, "left")) parse_binding(val, &cfg.left, 0);
        else if (!strcmp(key, "right"))parse_binding(val, &cfg.right, 0);
        else if (!strcmp(key, "ja"))   parse_binding(val, &cfg.a, 1);
        else if (!strcmp(key, "jb"))   parse_binding(val, &cfg.b, 1);
        else if (!strcmp(key, "jx"))   parse_binding(val, &cfg.x, 1);
        else if (!strcmp(key, "jy"))   parse_binding(val, &cfg.y, 1);
        else if (!strcmp(key, "jl1"))  parse_binding(val, &cfg.l1, 1);
        else if (!strcmp(key, "jl2"))  parse_binding(val, &cfg.l2, 1);
        else if (!strcmp(key, "jr1"))  parse_binding(val, &cfg.r1, 1);
        else if (!strcmp(key, "jr2"))  parse_binding(val, &cfg.r2, 1);
        else if (!strcmp(key, "jstart"))parse_binding(val, &cfg.start, 1);
        else if (!strcmp(key, "jselect"))parse_binding(val, &cfg.select, 1);
        else if (!strcmp(key, "jup"))  parse_binding(val, &cfg.up, 1);
        else if (!strcmp(key, "jdown"))parse_binding(val, &cfg.down, 1);
        else if (!strcmp(key, "jleft"))parse_binding(val, &cfg.left, 1);
        else if (!strcmp(key, "jright"))parse_binding(val, &cfg.right, 1);
    }
    fclose(f);
    if (dbg) fprintf(stderr, "[LAC] config loaded: mode=%s\n",
                     cfg.modern ? "modern" : "classic");
}

/* ------------------------------------------------------------------- tests */

static uint16_t tokens_to_mask(char* toks) {
    uint16_t m = 0;
    char* save = NULL;
    for (char* t = strtok_r(toks, "+ ,", &save); t; t = strtok_r(NULL, "+ ,", &save)) {
        if      (!strcasecmp(t, "up"))     m |= BT_UP;
        else if (!strcasecmp(t, "down"))   m |= BT_DOWN;
        else if (!strcasecmp(t, "left"))   m |= BT_LEFT;
        else if (!strcasecmp(t, "right"))  m |= BT_RIGHT;
        else if (!strcasecmp(t, "a"))      m |= BT_A;
        else if (!strcasecmp(t, "b"))      m |= BT_B;
        else if (!strcasecmp(t, "x"))      m |= BT_X;
        else if (!strcasecmp(t, "y"))      m |= BT_Y;
        else if (!strcasecmp(t, "l"))      m |= BT_L;
        else if (!strcasecmp(t, "r"))      m |= BT_R;
        else if (!strcasecmp(t, "start"))  m |= BT_START;
        else if (!strcasecmp(t, "select")) m |= BT_SELECT;
        else if (dbg) fprintf(stderr, "[LAC] test token? '%s'\n", t);
    }
    return m;
}

static void parse_test_input(void) {
    const char* env = getenv("LA_TEST_INPUT");
    if (!env) return;
    char* copy = strdup(env);
    if (!copy) return;
    char* save = NULL;
    for (char* e = strtok_r(copy, ";", &save); e && test_count < MAX_TEST;
         e = strtok_r(NULL, ";", &save)) {
        unsigned start = 0, dur = 0;
        char toks[128] = {0};
        if (sscanf(e, "%u:%u:%127s", &start, &dur, toks) == 3) {
            tests[test_count].start = start;
            tests[test_count].dur = dur;
            tests[test_count].mask = tokens_to_mask(toks);
            test_count++;
        }
    }
    free(copy);
}

static uint16_t test_mask_at(uint32_t f) {
    uint16_t m = 0;
    for (int i = 0; i < test_count; i++)
        if (f >= tests[i].start && f < tests[i].start + tests[i].dur) m |= tests[i].mask;
    return m;
}

/* ------------------------------------------------------------------ input */

#ifdef LA_HAVE_EVDEV
/* Direct Linux evdev (/dev/input/event0) polling for Miyoo Mini / Mini Plus.
 *
 * Why bypass libSDL2's keyboard/joystick state on Miyoo?
 * Disassembly of steward-fu's libSDL2-2.0.so.0 (mmiyoo driver) showed two
 * severe bugs in EventUpdate / MMIYOO_PumpEvents:
 *   1. Pressing L2 (KEY_TAB, code 15) toggles libSDL2's Virtual Mouse Mode
 *      (evt.mode = 1), which completely halts SDL_SendKeyboardKey events and
 *      leaves any held D-Pad direction stuck forever!
 *   2. EventUpdate calls usleep(16666) after reading each single 16-byte
 *      input_event (including EV_SYN), adding 100-200ms lag on simultaneous
 *      multi-button chords (like D-Pad + L + X).
 *
 * Querying EVIOCGKEY directly on /dev/input/event0 gives 0ms live GPIO state
 * for all simultaneous buttons without disturbing OnionOS keymon. */
static int     ev_fd = -1;
static int     ev_ok = 0;
static uint8_t ev_bits[(KEY_MAX + 7) / 8];

static void evdev_init(void) {
    ev_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    if (ev_fd >= 0) {
        memset(ev_bits, 0, sizeof ev_bits);
        if (ioctl(ev_fd, EVIOCGKEY(sizeof ev_bits), ev_bits) >= 0) {
            ev_ok = 1;
            if (dbg) fprintf(stderr, "[LAC] Direct /dev/input/event0 evdev active (fd=%d)\n", ev_fd);
        } else {
            if (dbg) fprintf(stderr, "[LAC] /dev/input/event0 EVIOCGKEY unsupported, using SDL\n");
            close(ev_fd);
            ev_fd = -1;
        }
    } else if (dbg) {
        fprintf(stderr, "[LAC] /dev/input/event0 unavailable, using SDL input\n");
    }
}

static void evdev_poll(void) {
    if (ev_fd < 0) return;
    struct input_event ev[32];
    while (read(ev_fd, ev, sizeof ev) > 0) {
        /* Drain kernel client ring so it never overflows */
    }
    if (ioctl(ev_fd, EVIOCGKEY(sizeof ev_bits), ev_bits) >= 0) {
        ev_ok = 1;
    }
}

static int scancode_to_evkey(int sc) {
    switch (sc) {
        case SDL_SCANCODE_UP:        return KEY_UP;         /* 103 */
        case SDL_SCANCODE_DOWN:      return KEY_DOWN;       /* 108 */
        case SDL_SCANCODE_LEFT:      return KEY_LEFT;       /* 105 */
        case SDL_SCANCODE_RIGHT:     return KEY_RIGHT;      /* 106 */
        case SDL_SCANCODE_SPACE:     return KEY_SPACE;      /* 57 (Miyoo A) */
        case SDL_SCANCODE_LCTRL:     return KEY_LEFTCTRL;   /* 29 (Miyoo B) */
        case SDL_SCANCODE_LSHIFT:    return KEY_LEFTSHIFT;  /* 42 (Miyoo X) */
        case SDL_SCANCODE_LALT:      return KEY_LEFTALT;    /* 56 (Miyoo Y) */
        case SDL_SCANCODE_E:         return KEY_E;          /* 18 (Miyoo L1) */
        case SDL_SCANCODE_T:         return KEY_T;          /* 20 (Miyoo R1) */
        case SDL_SCANCODE_TAB:       return KEY_TAB;        /* 15 (Miyoo L2) */
        case SDL_SCANCODE_BACKSPACE: return KEY_BACKSPACE;  /* 14 (Miyoo R2) */
        case SDL_SCANCODE_RETURN:    return KEY_ENTER;      /* 28 (Miyoo START) */
        case SDL_SCANCODE_RCTRL:     return KEY_RIGHTCTRL;  /* 97 (Miyoo SELECT) */
        case SDL_SCANCODE_ESCAPE:    return KEY_ESC;        /* 1  (Miyoo MENU) */
        case SDL_SCANCODE_RSHIFT:    return KEY_RIGHTSHIFT; /* 54 */
        case SDL_SCANCODE_RALT:      return KEY_RIGHTALT;   /* 100 */
        case SDL_SCANCODE_A: return KEY_A;
        case SDL_SCANCODE_B: return KEY_B;
        case SDL_SCANCODE_C: return KEY_C;
        case SDL_SCANCODE_D: return KEY_D;
        case SDL_SCANCODE_F: return KEY_F;
        case SDL_SCANCODE_G: return KEY_G;
        case SDL_SCANCODE_H: return KEY_H;
        case SDL_SCANCODE_I: return KEY_I;
        case SDL_SCANCODE_J: return KEY_J;
        case SDL_SCANCODE_K: return KEY_K;
        case SDL_SCANCODE_L: return KEY_L;
        case SDL_SCANCODE_M: return KEY_M;
        case SDL_SCANCODE_N: return KEY_N;
        case SDL_SCANCODE_O: return KEY_O;
        case SDL_SCANCODE_P: return KEY_P;
        case SDL_SCANCODE_Q: return KEY_Q;
        case SDL_SCANCODE_R: return KEY_R;
        case SDL_SCANCODE_S: return KEY_S;
        case SDL_SCANCODE_U: return KEY_U;
        case SDL_SCANCODE_V: return KEY_V;
        case SDL_SCANCODE_W: return KEY_W;
        case SDL_SCANCODE_X: return KEY_X;
        case SDL_SCANCODE_Y: return KEY_Y;
        case SDL_SCANCODE_Z: return KEY_Z;
        case SDL_SCANCODE_1: return KEY_1;
        case SDL_SCANCODE_2: return KEY_2;
        case SDL_SCANCODE_3: return KEY_3;
        case SDL_SCANCODE_4: return KEY_4;
        case SDL_SCANCODE_5: return KEY_5;
        case SDL_SCANCODE_6: return KEY_6;
        case SDL_SCANCODE_7: return KEY_7;
        case SDL_SCANCODE_8: return KEY_8;
        case SDL_SCANCODE_9: return KEY_9;
        case SDL_SCANCODE_0: return KEY_0;
        default: return -1;
    }
}

static int evdev_key_down(int sc) {
    int kc = scancode_to_evkey(sc);
    if (kc < 0 || kc > KEY_MAX) return 0;
    return (ev_bits[kc >> 3] >> (kc & 7)) & 1;
}
#endif /* LA_HAVE_EVDEV */

static void open_joystick(void) {
#ifdef LA_HAVE_EVDEV
    if (ev_ok) return;
#endif
    if (js && SDL_JoystickGetAttached(js)) return;
    if (js) { SDL_JoystickClose(js); js = NULL; }
    if (SDL_NumJoysticks() > 0) {
        js = SDL_JoystickOpen(0);
        if (js && dbg)
            fprintf(stderr, "[LAC] joystick: %s (%d buttons, %d axes, %d hats)\n",
                    SDL_JoystickName(js), SDL_JoystickNumButtons(js),
                    SDL_JoystickNumAxes(js), SDL_JoystickNumHats(js));
    }
}

static int key_down(int sc) {
    if (sc < 0) return 0;
#ifdef LA_HAVE_EVDEV
    if (ev_ok) return evdev_key_down(sc);
#endif
    const Uint8* kb = SDL_GetKeyboardState(NULL);
    return kb && kb[sc] ? 1 : 0;
}

static int joy_down(int idx) {
#ifdef LA_HAVE_EVDEV
    if (ev_ok) return 0; /* Never mix broken mmiyoo SDL joystick state */
#endif
    if (!js || idx < 0 || idx >= SDL_JoystickNumButtons(js)) return 0;
    return SDL_JoystickGetButton(js, idx) ? 1 : 0;
}

static int held(const Binding* b) {
    return key_down(b->key) || joy_down(b->joy);
}

/* D-pad: configured button, plus the usual raw hat / button / axis layouts. */
static void read_dpad(int* up, int* down, int* left, int* right) {
    *up = held(&cfg.up);
    *down = held(&cfg.down);
    *left = held(&cfg.left);
    *right = held(&cfg.right);
#ifdef LA_HAVE_EVDEV
    if (ev_ok) {
        if (*up && *down)   { *up = 0; *down = 0; }
        if (*left && *right){ *left = 0; *right = 0; }
        return;
    }
#endif
    if (js) {
        if (SDL_JoystickNumHats(js) > 0) {
            Uint8 h = SDL_JoystickGetHat(js, 0);
            if (h & SDL_HAT_UP) *up = 1;
            if (h & SDL_HAT_DOWN) *down = 1;
            if (h & SDL_HAT_LEFT) *left = 1;
            if (h & SDL_HAT_RIGHT) *right = 1;
        }
        if (SDL_JoystickNumAxes(js) >= 2) {
            Sint16 x = SDL_JoystickGetAxis(js, 0);
            Sint16 y = SDL_JoystickGetAxis(js, 1);
            if (x < -16000) *left = 1;
            if (x >  16000) *right = 1;
            if (y < -16000) *up = 1;
            if (y >  16000) *down = 1;
        }
    }
    if (*up && *down)   { *up = 0; *down = 0; }
    if (*left && *right){ *left = 0; *right = 0; }
}

#if 0 /* superseded by la_compose_frame() below */
/* -------------------------------------------------------------- HUD overlay */
/* Draw a tiny Switch-like prompt row over the bottom HUD when modern mode is
 * active during gameplay. We paint into the 160x144 ARGB framebuffer using the
 * game's own DMG palette colors so it blends with Link's Awakening's assets.
 * This does NOT touch game logic/ROM; it's a post-render overlay. */

static inline void px(uint32_t* fb, int x, int y, uint32_t c) {
    if ((unsigned)x < 160u && (unsigned)y < 144u) fb[y*160+x] = c;
}
static void fillrect(uint32_t* fb,int x,int y,int w,int h,uint32_t c){
    for(int yy=y; yy<y+h; yy++) for(int xx=x; xx<x+w; xx++) px(fb,xx,yy,c);
}
/* 3x5 tiny glyphs */
static const unsigned char GLYPH_A[5] = {0x2,0x5,0x7,0x5,0x5};
static const unsigned char GLYPH_B[5] = {0x6,0x5,0x6,0x5,0x6};
static const unsigned char GLYPH_X[5] = {0x5,0x5,0x2,0x5,0x5};
static const unsigned char GLYPH_Y[5] = {0x5,0x5,0x2,0x2,0x2};
static const unsigned char GLYPH_L[5] = {0x4,0x4,0x4,0x4,0x7};
static const unsigned char GLYPH_R[5] = {0x6,0x5,0x6,0x5,0x5};
static void draw_glyph(uint32_t* fb,int x,int y,const unsigned char*g,uint32_t c){
    for(int r=0;r<5;r++) for(int col=0;col<3;col++) if(g[r]&(4>>col)) px(fb,x+col,y+r,c);
}
/* 8x8 icons in 2 colors: bit0=dark, bit1=light (0=transparent) */
static void draw_icon8(uint32_t* fb,int x,int y,const uint8_t*bm,uint32_t dark,uint32_t light){
    for(int r=0;r<8;r++) for(int c=0;c<8;c++){
        int v=(bm[r*2 + (c>=4?0:1)] >> ((c>=4? (7-c): (3-c))*2)) & 3;
        if(v==1) px(fb,x+c,y+r,dark);
        else if(v==2) px(fb,x+c,y+r,light);
        else if(v==3) px(fb,x+c,y+r,0xFFF8F8F8);
    }
}
/* sword 8x8 (simple) */
static const uint8_t ICON_SWORD[16] = {
    0x00,0x10, 0x00,0x10, 0x00,0x10, 0x00,0x10,
    0x00,0x10, 0x00,0x54, 0x01,0x90, 0x00,0x40,
};
/* shield 8x8 */
static const uint8_t ICON_SHIELD[16] = {
    0x15,0x54, 0x56,0xA4, 0x6A,0xA9, 0x6A,0xA9,
    0x6A,0xA9, 0x1A,0xA4, 0x05,0x50, 0x01,0x40,
};
/* boot 8x8 */
static const uint8_t ICON_BOOT[16] = {
    0x00,0x00, 0x06,0x40, 0x05,0x40, 0x05,0x40,
    0x06,0x90, 0x1A,0xA4, 0x16,0xA4, 0x15,0x50,
};
/* bag/item dot 8x8 */
static const uint8_t ICON_ITEM[16] = {
    0x00,0x00, 0x01,0x40, 0x05,0x50, 0x16,0x94,
    0x1A,0xA4, 0x1A,0xA4, 0x16,0x94, 0x05,0x50,
};

void la_hud_overlay(uint32_t* fb) {
    if (!fb || !inited || !cfg.modern) return;
    /* only during gameplay */
    /* we don't have ctx here; rely on last sampled state: overlay only when poked/in_world
     * tracked via frame_no>0 and a static flag set in hook */
    extern void la_hud_overlay_set_active(int a); /* no-op, marker */
    /* active flag stored in static below */
}

/* actually we need ctx-less state; set by hook */
static int hud_active;
static uint8_t hud_slot_a, hud_slot_b;

void la_hud_overlay_render(uint32_t* fb) {
    if (!fb || !inited || !cfg.modern || !hud_active) return;
    /* palette-ish colors (ARGB) approximating DMG green */
    const uint32_t dark = 0xFF081820;
    const uint32_t light = 0xFFE0F8D0;
    const uint32_t mid = 0xFF346856;
    /* cover the original B/A boxes area (bottom HUD rows 128-143, left side boxes) */
    /* original HUD: bottom bar is y 128..143. B box around x~0-23, A around x~24-47, etc.
     * We draw a compact strip: [B sword] [Y Bslot] [X Aslot] [R shld] [L boot] [A act] */
    fillrect(fb, 0, 128, 96, 16, light);
    /* separators */
    for(int x=0;x<96;x+=16) for(int y=128;y<144;y++) px(fb,x,y,dark);

    /* B = sword */
    draw_glyph(fb, 2, 129, GLYPH_B, dark);
    draw_icon8(fb, 7, 131, ICON_SWORD, dark, mid);

    /* Y = B-slot item */
    draw_glyph(fb, 18, 129, GLYPH_Y, dark);
    draw_icon8(fb, 23, 131, ICON_ITEM, dark, mid);

    /* X = A-slot item */
    draw_glyph(fb, 34, 129, GLYPH_X, dark);
    draw_icon8(fb, 39, 131, ICON_ITEM, dark, mid);

    /* R = shield */
    draw_glyph(fb, 50, 129, GLYPH_R, dark);
    draw_icon8(fb, 55, 131, ICON_SHIELD, dark, mid);

    /* L = boots */
    draw_glyph(fb, 66, 129, GLYPH_L, dark);
    draw_icon8(fb, 71, 131, ICON_BOOT, dark, mid);

    /* A = action (hand) */
    draw_glyph(fb, 82, 129, GLYPH_A, dark);
    /* small hand dot */
    fillrect(fb, 87, 134, 3, 3, mid);
    fillrect(fb, 88, 132, 1, 2, mid);

    /* border bottom */
    for(int x=0;x<96;x++) px(fb,x,143,dark);
}


#endif /* old overlay */

/* ======================================================================
 * Integrated In-Game Remake HUD (drawn directly into the 160x144 GB frame).
 *
 * Instead of an external emulator-style bezel, we modify the game's own
 * 160x16 HUD bar in native Game Boy Color pixels and live palette:
 *   x=0..23   : Y[ item (+ammo) ]   (assigned with Y in Inventory)
 *   x=25..48  : X[ item (+ammo) ]   (assigned with X in Inventory)
 *   x=50..59  : B + Sword mini-tile (permanent when Sword is owned)
 *   x=60..69  : R + Shield mini-tile(permanent when Shield is owned)
 *   x=70..79  : L + Boots mini-tile (permanent when Pegasus Boots owned)
 *   x=80..159 : Original Rupees + Hearts untouched!
 *
 * Works identically during normal gameplay (row 128) and while the START
 * Inventory subscreen slides up and rests at row 0.
 * ==================================================================== */

#define RGB565(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

static int      hud_active;
static uint8_t  hud_gtype = GAMEPLAY_WORLD;
static int      hud_in_save = 1;
static uint16_t hud_btn;       /* BT_* mask of physically held buttons */
static uint8_t  hud_slot_a, hud_slot_b;
static uint8_t  hud_has_sword = 1, hud_has_shield = 1, hud_has_bracelet = 1, hud_has_boots = 1;
static uint8_t  hud_sword_lvl = 1, hud_shield_lvl = 1;
static uint8_t  hud_bombs = 0x23, hud_arrows = 0x06, hud_powder = 0x20; /* BCD counts */

/* Stashed permanent items while the Inventory screen (0x0C) is open so Sword,
 * Shield, Power Bracelet, and Pegasus Boots don't clutter the item grid. */
static uint8_t  inv_stash[8];
static int      inv_stash_n = 0;
static int      inv_stashed = 0;

static int is_perm_item(uint8_t id) {
    return id == INV_SWORD || id == INV_BRACELET || id == INV_SHIELD || id == INV_BOOTS;
}

static inline void fb_px(uint32_t* fb, int x, int y, uint32_t c) {
    if ((unsigned)x < 160u && (unsigned)y < 144u) fb[y * 160 + x] = c;
}

static void fb_rect(uint32_t* fb, int x, int y, int w, int h, uint32_t c) {
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++)
            fb_px(fb, xx, yy, c);
}

/* Interpolate a target CGB RGB color between live `fg` (black) and `bg` (light)
 * so custom HUD pixels automatically match screen fades (to white/black) and
 * custom DMG palettes! */
static uint32_t hud_shade(uint32_t fg, uint32_t bg, int cr, int cg, int cb) {
    int fr = (fg >> 16) & 0xFF, fg_g = (fg >> 8) & 0xFF, fb_b = fg & 0xFF;
    int br = (bg >> 16) & 0xFF, bg_g = (bg >> 8) & 0xFF, bb_b = bg & 0xFF;
    int r = fr + ((cr * (br - fr)) / 255);
    int g = fg_g + ((cg * (bg_g - fg_g)) / 255);
    int b = fb_b + ((cb * (bb_b - fb_b)) / 255);
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* 3x5 tiny digits & letters for uniform native-GB HUD slots */
static const uint8_t MINI_DIGITS[10][5] = {
    {7,5,5,5,7}, {2,6,2,2,7}, {7,1,7,4,7}, {7,1,7,1,7}, {5,5,7,1,1},
    {7,4,7,1,7}, {7,4,7,5,7}, {7,1,2,2,2}, {7,5,7,5,7}, {7,5,7,1,7},
};
static const uint8_t MINI_Y[5] = {5,5,2,2,2};
static const uint8_t MINI_X[5] = {5,5,2,5,5};
static const uint8_t MINI_B[5] = {6,5,6,5,6};
static const uint8_t MINI_R[5] = {6,5,6,5,5};
static const uint8_t MINI_L[5] = {4,4,4,4,7};

static void draw_bm3x5(uint32_t* fb, int x, int y, const uint8_t bm[5], uint32_t c) {
    for (int r = 0; r < 5; r++)
        for (int col = 0; col < 3; col++)
            if (bm[r] & (4 >> col)) fb_px(fb, x + col, y + r, c);
}

/* Uniform 8x14 authentic CGB sprites for B (Sword), R (Shield), and L (Boots),
 * matching the exact 8x14 visual bounding box (row0+1 .. row0+14) of native
 * LADX sub-items inside 5 identical 12x16 rounded GBC cards! */
static const char* const UNIFORM_SWORD_SPR[14] = {
    "...kk...",
    "..kwwk..",
    "..kwck..",
    "..kwck..",
    "..kwck..",
    "..kwck..",
    "..kwck..",
    "..kwck..",
    ".kkkkkk.",
    "kkcccckk",
    ".kkkkkk.",
    "...kk...",
    "..kcck..",
    "...kk...",
};
static const char* const UNIFORM_SHIELD_SPR[14] = {
    ".kkkkkk.",
    "kcccccck",
    "kcwwwwck",
    "kcwkwwck",
    "kcwwwwck",
    "kcwkwwck",
    "kcwwwwck",
    "kccwwcck",
    "kcccccck",
    "kcccccck",
    ".kcccck.",
    ".kcccck.",
    "..kcck..",
    "...kk...",
};
static const char* const UNIFORM_BOOT_SPR[14] = {
    "..kkkkk.",
    "..kwwwk.",
    "..kccck.",
    "..kccwk.",
    "..kccwk.",
    "..kccwk.",
    "..kccck.",
    ".kkccck.",
    "kccccck.",
    "kcccccck",
    "kwwwwwwk",
    "kkkkkkkk",
    ".kk..kk.",
    "........",
};

static void draw_mini_spr(uint32_t* fb, int x, int y, const char* const* rows, int h,
                          uint32_t fg, uint32_t white, uint32_t accent) {
    for (int r = 0; r < h; r++) {
        for (int col = 0; rows[r][col]; col++) {
            char ch = rows[r][col];
            if (ch == 'k')      fb_px(fb, x + col, y + r, fg);
            else if (ch == 'w') fb_px(fb, x + col, y + r, white);
            else if (ch == 'c') fb_px(fb, x + col, y + r, accent);
        }
    }
}

/* Detect whether GB scanline `row0` (0..128) is the top of LADX's 16px HUD bar
 * ("B[ ... ] A[ ... ]"). Matches both normal gameplay (row0=128) and every
 * single scroll line of the Inventory subscreen (row0=128..0), while never
 * matching Title Screen, File Select, Overworld Map, or cutscenes. */
static int is_ba_hud_row(const uint32_t* fb, int row0) {
    if (row0 < 0 || row0 > 128) return 0;
    const uint32_t* r1  = fb + (row0 + 1)  * 160;
    const uint32_t* r4  = fb + (row0 + 4)  * 160;
    const uint32_t* r8  = fb + (row0 + 8)  * 160;
    const uint32_t* r14 = fb + (row0 + 14) * 160;
    uint32_t bg = r1[0], fg = r1[1];
    if (bg == fg) return 0;
    /* 'B' at x=1..4, '[' at x=6..7 */
    if (r1[2] != fg || r1[3] != fg || r1[4] != bg || r1[5] != bg) return 0;
    if (r1[6] != fg || r1[7] != fg || r8[6] != fg || r14[6] != fg || r14[7] != fg) return 0;
    if (r8[1] != bg || r8[2] != bg || r8[3] != bg) return 0;
    /* 'A' at x=41..44, '[' at x=46..47 */
    if (r1[42] != fg || r1[43] != fg || r1[45] != bg || r1[46] != fg || r1[47] != fg) return 0;
    if (r4[41] != fg || r4[42] != fg || r4[43] != fg || r4[44] != fg) return 0;
    if (r8[46] != fg || r14[46] != fg || r14[47] != fg) return 0;
    return 1;
}

static int find_ba_hud_row(const uint32_t* fb) {
    if (is_ba_hud_row(fb, 128)) return 128;
    if (is_ba_hud_row(fb, 0))   return 0;
    for (int r = 1; r < 128; r++)
        if (is_ba_hud_row(fb, r)) return r;
    return -1;
}

static int item_ammo_bcd(uint8_t id, uint8_t* out_bcd) {
    if (id == INV_BOMBS)  { *out_bcd = hud_bombs;  return 1; }
    if (id == INV_BOW)    { *out_bcd = hud_arrows; return 1; }
    if (id == INV_POWDER) { *out_bcd = hud_powder; return 1; }
    return 0;
}

/* Draw one uniform 15x16 (`x0 .. x0+14`, `row0 .. row0+15`) Remake HUD card:
 *   - 12x16 rounded GBC weapon frame at `x0+3 .. x0+14` (10px interior `x0+4..x0+13`,
 *     giving 1px clean padding on BOTH sides of every 8px weapon icon at `x0+5..x0+12`!)
 *   - Integrated 5x7 rounded corner badge tab (`x0 .. x0+4`, `row0 .. row0+6`)
 *     carrying a high-contrast 3x5 button glyph ('Y', 'X', 'B', 'R', 'L'). */
static void draw_uniform_slot_frame(uint32_t* fb, int row0, int x0, const uint8_t label_bm[5],
                                    int pressed, uint32_t bg, uint32_t fg) {
    int bl = x0 + 3, br = x0 + 14;
    if (pressed) {
        uint32_t hi = hud_shade(fg, bg, 236, 206, 96);
        fb_rect(fb, bl + 1, row0 + 1, br - bl - 1, 14, hi);
    }
    for (int xx = bl + 1; xx < br; xx++) {
        fb_px(fb, xx, row0,      fg);
        fb_px(fb, xx, row0 + 15, fg);
    }
    for (int dy = 1; dy <= 14; dy++) {
        fb_px(fb, bl, row0 + dy, fg);
        fb_px(fb, br, row0 + dy, fg);
    }

    uint32_t tab_text = pressed ? hud_shade(fg, bg, 255, 255, 255) : bg;
    for (int dy = 0; dy < 7; dy++) {
        for (int dx = 0; dx < 5; dx++) {
            if (dx == 0 && (dy == 0 || dy == 6)) continue; /* rounded left corners */
            fb_px(fb, x0 + dx, row0 + dy, fg);
        }
    }
    draw_bm3x5(fb, x0 + 1, row0 + 1, label_bm, tab_text);
}

static void draw_hud_xy_slot(uint32_t* fb, int row0, int x0, const uint8_t label_bm[5],
                             int pressed, uint8_t item_id, const uint32_t spr[16][8],
                             uint32_t bg, uint32_t fg) {
    draw_uniform_slot_frame(fb, row0, x0, label_bm, pressed, bg, fg);
    if (item_id == 0 || is_perm_item(item_id)) return;

    uint32_t card_bg = pressed ? hud_shade(fg, bg, 236, 206, 96) : bg;
    uint8_t bcd = 0;
    int has_ammo = item_ammo_bcd(item_id, &bcd);
    int sy_off = has_ammo ? -2 : 0;
    int sx = x0 + 5;
    for (int dy = 0; dy < 16; dy++) {
        int yy = row0 + dy + sy_off;
        if (yy < row0 + 1 || yy > row0 + 14) continue;
        for (int dx = 0; dx < 8; dx++) {
            uint32_t p = spr[dy][dx];
            if (p != bg) fb_px(fb, sx + dx, yy, p);
        }
    }
    if (has_ammo) {
        int d_hi = (bcd >> 4) & 0xF, d_lo = bcd & 0xF;
        if (d_hi > 9) d_hi = 9;
        if (d_lo > 9) d_lo = 9;
        /* Crisp 2-digit ammo counter inside bottom of card (`row0+10..row0+14`) */
        fb_rect(fb, sx, row0 + 9, 8, 6, card_bg);
        draw_bm3x5(fb, sx,     row0 + 10, MINI_DIGITS[d_hi], fg);
        draw_bm3x5(fb, sx + 5, row0 + 10, MINI_DIGITS[d_lo], fg);
    }
}

void la_hud_overlay_render(uint32_t* fb) {
    if (!fb || !cfg.modern) return;

    int row0 = find_ba_hud_row(fb);
    if (row0 < 0) return;

    uint32_t bg = fb[(row0 + 1) * 160 + 0];
    uint32_t fg = fb[(row0 + 1) * 160 + 1];

    /* 1. Lift the game's own live CGB 8x16 sprites for B-slot (Y, x=8..15) and
     *    A-slot (X, x=48..55) before repainting x=0..79. */
    uint32_t spr_y[16][8], spr_x[16][8];
    for (int dy = 0; dy < 16; dy++) {
        for (int dx = 0; dx < 8; dx++) {
            spr_y[dy][dx] = fb[(row0 + dy) * 160 + 8  + dx];
            spr_x[dy][dx] = fb[(row0 + dy) * 160 + 48 + dx];
        }
    }

    /* 2. Clear x=0..79 of the HUD bar to `bg` (x=81..159 Rupees & Hearts stay untouched!). */
    fb_rect(fb, 0, row0, 80, 16, bg);

    /* 3. Five 100% uniform, identically-sized 15x16 weapon cards (`x0 = 0, 16, 32, 48, 64`)
     *    with 1px clean separator between cards and 2px gap before Rupees at x=81! */
    draw_hud_xy_slot(fb, row0, 0,  MINI_Y, !!(hud_btn & BT_Y), hud_slot_b, spr_y, bg, fg);
    draw_hud_xy_slot(fb, row0, 16, MINI_X, !!(hud_btn & BT_X), hud_slot_a, spr_x, bg, fg);

    uint32_t c_white = hud_shade(fg, bg, 255, 255, 255);

    /* Slot 3: B[ Sword ] (x=32..46) */
    draw_uniform_slot_frame(fb, row0, 32, MINI_B, !!(hud_btn & BT_B), bg, fg);
    if (hud_has_sword) {
        uint32_t c_sw = (hud_sword_lvl >= 2)
            ? hud_shade(fg, bg, 248, 64,  48)
            : hud_shade(fg, bg, 240, 184, 32);
        draw_mini_spr(fb, 32 + 5, row0 + 1, UNIFORM_SWORD_SPR, 14, fg, c_white, c_sw);
    }

    /* Slot 4: R[ Shield ] (x=48..62) */
    draw_uniform_slot_frame(fb, row0, 48, MINI_R, !!(hud_btn & BT_R), bg, fg);
    if (hud_has_shield) {
        uint32_t c_sh = (hud_shield_lvl >= 2)
            ? hud_shade(fg, bg, 48,  128, 248)
            : hud_shade(fg, bg, 216, 120, 32);
        draw_mini_spr(fb, 48 + 5, row0 + 1, UNIFORM_SHIELD_SPR, 14, fg, c_white, c_sh);
    }

    /* Slot 5: L[ Boots ] (x=64..78) */
    draw_uniform_slot_frame(fb, row0, 64, MINI_L, !!(hud_btn & BT_L), bg, fg);
    if (hud_has_boots) {
        uint32_t c_bt = hud_shade(fg, bg, 48, 136, 248);
        draw_mini_spr(fb, 64 + 5, row0 + 1, UNIFORM_BOOT_SPR, 14, fg, c_white, c_bt);
    }
}

/* Fallback 640x480 RGB565 composer (used by offline preview harness or if
 * direct /dev/fb0 mmap is unavailable): clean aspect-correct 534x480 sharp
 * scale with pure black 53px margins - no external bezel! */
void la_compose_frame(const uint32_t* fb, uint16_t* dst, int pitch_px) {
    uint32_t work[160 * 144];
    memcpy(work, fb, sizeof work);
    la_hud_overlay_render(work);

    for (int y = 0; y < 480; y++) {
        uint16_t* row = dst + y * pitch_px;
        memset(row, 0, 640 * sizeof(uint16_t));
        int sy = (y * 144) / 480;
        const uint32_t* s = work + sy * 160;
        for (int dx = 0; dx < 534; dx++) {
            uint32_t p = s[(dx * 160) / 534];
            row[53 + dx] = RGB565((p >> 16) & 0xFF, (p >> 8) & 0xFF, p & 0xFF);
        }
    }
}

/* Test hook for the offline layout harness. */
void la_test_set(int modern, unsigned btn) {
    cfg.modern = modern;
    hud_btn = (uint16_t)btn;
    hud_in_save = 1;
    hud_gtype = GAMEPLAY_WORLD;
    /* Simulate two real sub-items in Y and X (e.g. Bombs in Y with 23 ammo, Feather/Ocarina in X) */
    hud_slot_b = INV_BOMBS;
    hud_slot_a = 0x0A;
    hud_bombs  = 0x23;
    hud_has_sword = 1; hud_has_shield = 1; hud_has_bracelet = 1; hud_has_boots = 1;
    hud_sword_lvl = 1; hud_shield_lvl = 1;
}

static void la_init(void) {
    dbg = getenv("LA_DEBUG") != NULL;
    if (dbg) {
        char logp[1024];
        char* b = SDL_GetBasePath();
        if (b) {
            snprintf(logp, sizeof logp, "%sladx.log", b);
            SDL_free(b);
            if (!freopen(logp, "w", stderr))
                fprintf(stderr, "[LAC] cannot write %s\n", logp);
            else
                setvbuf(stderr, NULL, _IOFBF, 4096);
        }
    }
    load_config();
    parse_test_input();
#ifdef LA_HAVE_EVDEV
    evdev_init();
#endif
    if (
#ifdef LA_HAVE_EVDEV
        !ev_ok
#else
        1
#endif
    ) {
        SDL_InitSubSystem(SDL_INIT_JOYSTICK);
        open_joystick();
    }
    inited = 1;
}

/* Debug aid for the first run on the device: log the scancodes / joystick
 * buttons that are physically down, whenever the set changes. */
static void log_input_probe(void) {
#ifdef LA_HAVE_EVDEV
    if (ev_ok) {
        static uint8_t last_ev[sizeof ev_bits];
        if (memcmp(last_ev, ev_bits, sizeof ev_bits) == 0) return;
        memcpy(last_ev, ev_bits, sizeof ev_bits);
        for (int kc = 0; kc <= KEY_MAX; kc++) {
            if ((ev_bits[kc >> 3] >> (kc & 7)) & 1)
                fprintf(stderr, "[LAC] evkey %d down\n", kc);
        }
        return;
    }
#endif
    static uint8_t last_kb[SDL_NUM_SCANCODES];
    static uint32_t last_js;
    uint8_t cur[SDL_NUM_SCANCODES];
    const Uint8* st = SDL_GetKeyboardState(NULL);
    int changed = 0;

    for (int i = 0; i < SDL_NUM_SCANCODES; i++) {
        cur[i] = (st && st[i]) ? 1 : 0;
        if (cur[i] != last_kb[i]) changed = 1;
    }

    uint32_t jsbits = 0;
    if (js) {
        int nb = SDL_JoystickNumButtons(js);
        for (int i = 0; i < nb && i < 32; i++)
            if (SDL_JoystickGetButton(js, i)) jsbits |= 1u << i;
    }
    if (!changed && jsbits == last_js) return;

    memcpy(last_kb, cur, sizeof cur);
    last_js = jsbits;
    for (int i = 0; i < SDL_NUM_SCANCODES; i++)
        if (cur[i]) fprintf(stderr, "[LAC] key %d '%s'\n", i, SDL_GetScancodeName((SDL_Scancode)i));
    if (jsbits) fprintf(stderr, "[LAC] joy mask %08x\n", jsbits);
}

static int owns_item(GBContext* ctx, uint8_t id) {
    for (uint16_t a = ADDR_INV_B_SLOT; a <= ADDR_INV_END; a++)
        if (gb_read8(ctx, a) == id) return 1;
    for (int i = 0; i < inv_stash_n; i++)
        if (inv_stash[i] == id) return 1;
    return 0;
}

/* Move permanent Remake items (Sword, Shield, Bracelet, Boots) out of the Y/X
 * slots (0xDB00/0xDB01) into the subscreen slots, swapping in a selectable
 * sub-weapon if available. */
static void evict_perm_from_xy_slots(GBContext* ctx) {
    for (uint16_t slot = ADDR_INV_B_SLOT; slot <= ADDR_INV_A_SLOT; slot++) {
        uint8_t cur = gb_read8(ctx, slot);
        if (!is_perm_item(cur)) continue;
        int swapped = 0;
        for (uint16_t g = 0xDB02; g <= ADDR_INV_END; g++) {
            uint8_t gv = gb_read8(ctx, g);
            if (gv != 0 && !is_perm_item(gv)) {
                gb_write8(ctx, slot, gv);
                gb_write8(ctx, g, cur);
                swapped = 1;
                break;
            }
        }
        if (!swapped) {
            for (uint16_t g = 0xDB02; g <= ADDR_INV_END; g++) {
                if (gb_read8(ctx, g) == 0) {
                    gb_write8(ctx, slot, 0);
                    gb_write8(ctx, g, cur);
                    break;
                }
            }
        }
    }
}

static void stash_perm_for_inventory(GBContext* ctx) {
    if (inv_stashed) return;
    evict_perm_from_xy_slots(ctx);
    uint8_t clean[10];
    int clean_n = 0;
    inv_stash_n = 0;
    for (uint16_t g = 0xDB02; g <= ADDR_INV_END; g++) {
        uint8_t v = gb_read8(ctx, g);
        if (is_perm_item(v)) {
            int dup = 0;
            for (int i = 0; i < inv_stash_n; i++) if (inv_stash[i] == v) dup = 1;
            if (!dup && inv_stash_n < 8) inv_stash[inv_stash_n++] = v;
        } else if (v != 0) {
            clean[clean_n++] = v;
        }
    }
    for (int i = 0; i < 10; i++) {
        gb_write8(ctx, (uint16_t)(0xDB02 + i), (i < clean_n) ? clean[i] : 0);
    }
    inv_stashed = 1;
}

void la_restore_stashed_inventory(GBContext* ctx) {
    if (!ctx || !inv_stashed) return;
    for (int i = 0; i < inv_stash_n; i++) {
        uint8_t id = inv_stash[i];
        int exists = 0;
        for (uint16_t a = ADDR_INV_B_SLOT; a <= ADDR_INV_END; a++)
            if (gb_read8(ctx, a) == id) { exists = 1; break; }
        if (!exists) {
            for (uint16_t g = 0xDB02; g <= ADDR_INV_END; g++) {
                if (gb_read8(ctx, g) == 0) {
                    gb_write8(ctx, g, id);
                    break;
                }
            }
        }
    }
    inv_stash_n = 0;
    inv_stashed = 0;
}

int la_is_inventory_stashed(void) {
    return inv_stashed;
}

/* Restore temporary 1-frame slot pokes immediately after gb_run_frame() so
 * rendering, SRAM auto-saves, save-states, and game transitions NEVER see
 * poked equipment (Sword/Shield/Bracelet/Boots) inside 0xDB00/0xDB01! */
void la_post_frame_restore(GBContext* ctx) {
    if (!ctx) return;
    if (poked_b) {
        uint8_t cur = gb_read8(ctx, ADDR_INV_B_SLOT);
        if (cur == poke_b_val) gb_write8(ctx, ADDR_INV_B_SLOT, real_b);
        poked_b = 0;
    }
    if (poked_a) {
        uint8_t cur = gb_read8(ctx, ADDR_INV_A_SLOT);
        if (cur == poke_a_val) gb_write8(ctx, ADDR_INV_A_SLOT, real_a);
        poked_a = 0;
    }
}

void la_prepare_for_save(GBContext* ctx) {
    if (!ctx) return;
    la_post_frame_restore(ctx);
    la_restore_stashed_inventory(ctx);
}

void la_on_state_loaded(GBContext* ctx) {
    (void)ctx;
    poked_a = 0;
    poked_b = 0;
    inv_stashed = 0;
    inv_stash_n = 0;
    prev_l = 0;
    g_native_save_frames = 0;
}

void la_request_native_save_combo(int frames) {
    g_native_save_frames = frames;
}

int la_poll_power_key(void) {
    if (!inited) la_init();
#ifdef LA_HAVE_EVDEV
    if (ev_ok) {
        evdev_poll();
        const int kc = KEY_POWER; /* 116 on Miyoo Mini / Mini Plus */
        if (kc >= 0 && kc <= KEY_MAX)
            return (ev_bits[kc >> 3] >> (kc & 7)) & 1;
    }
#endif
    return 0;
}

/* Poll hardware buttons directly (via /dev/input/event0 evdev on Miyoo, or SDL
 * keyboard fallback on desktop) for the central MENU button overlay UI. */
uint16_t la_poll_menu_buttons(int* out_menu_down) {
    if (!inited) la_init();
#ifdef LA_HAVE_EVDEV
    evdev_poll();
#endif
    if (out_menu_down) {
        *out_menu_down = key_down(SDL_SCANCODE_ESCAPE);
    }
    int jup, jdown, jleft, jright;
    read_dpad(&jup, &jdown, &jleft, &jright);
    uint16_t m = 0;
    if (jup)    m |= BT_UP;
    if (jdown)  m |= BT_DOWN;
    if (jleft)  m |= BT_LEFT;
    if (jright) m |= BT_RIGHT;
    if (held(&cfg.a)) m |= BT_A;
    if (held(&cfg.b)) m |= BT_B;
    if (held(&cfg.x)) m |= BT_X;
    if (held(&cfg.y)) m |= BT_Y;
    if (held(&cfg.l1) || held(&cfg.l2)) m |= BT_L;
    if (held(&cfg.r1) || held(&cfg.r2)) m |= BT_R;
    if (held(&cfg.start))  m |= BT_START;
    if (held(&cfg.select)) m |= BT_SELECT;
    return m;
}

void gb_platform_input_hook(GBContext* ctx) {
    if (!ctx) return;

#ifdef __ANDROID__
    return; /* touch controls keep the stock behaviour */
#endif
#ifdef __EMSCRIPTEN__
    return;
#endif

    if (!inited) la_init();
    frame_no++;

#ifdef LA_HAVE_EVDEV
    evdev_poll();
#endif

    if (dbg) log_input_probe();

    if ((frame_no & 0x7F) == 0) open_joystick();

    /* Put the real inventory slots back before the game sees them again. */
    la_post_frame_restore(ctx);

    uint8_t type = gb_read8(ctx, ADDR_GAMEPLAY_TYPE);
    uint8_t sub  = gb_read8(ctx, ADDR_GAMEPLAY_SUB);

    int save_combo_req = (g_native_save_frames > 0);
    if (save_combo_req) g_native_save_frames--;

    /* Hide Sword, Shield, Power Bracelet, and Pegasus Boots from the START
     * Inventory screen (0x0C) and keep them out of the Y/X item slots! */
    if (cfg.modern && !save_combo_req) {
        if (type == GAMEPLAY_INVENTORY) {
            stash_perm_for_inventory(ctx);
        } else {
            if (inv_stashed) la_restore_stashed_inventory(ctx);
            if (type == GAMEPLAY_WORLD && sub == GAMEPLAY_WORLD_INTERACTIVE)
                evict_perm_from_xy_slots(ctx);
        }
    } else if (inv_stashed) {
        la_restore_stashed_inventory(ctx);
    }

    real_b = gb_read8(ctx, ADDR_INV_B_SLOT);
    real_a = gb_read8(ctx, ADDR_INV_A_SLOT);

    /* Sample owned permanent equipment so we never grant items the player
     * hasn't found yet, and so the Remake HUD reflects true progression. */
    int has_sword    = owns_item(ctx, INV_SWORD);
    int has_shield   = owns_item(ctx, INV_SHIELD);
    int has_bracelet = owns_item(ctx, INV_BRACELET);
    int has_boots    = owns_item(ctx, INV_BOOTS);

    /* Physical buttons. */
    int jup, jdown, jleft, jright;
    read_dpad(&jup, &jdown, &jleft, &jright);
    int pa = held(&cfg.a), pb = held(&cfg.b);
    int px = held(&cfg.x), py = held(&cfg.y);
    int pl = held(&cfg.l1) || held(&cfg.l2);
    int pr = held(&cfg.r1) || held(&cfg.r2);
    int pstart = held(&cfg.start), pselect = held(&cfg.select);

    if (test_count) {
        uint16_t tm = test_mask_at(frame_no);
        if (tm & BT_UP) jup = 1;
        if (tm & BT_DOWN) jdown = 1;
        if (tm & BT_LEFT) jleft = 1;
        if (tm & BT_RIGHT) jright = 1;
        if (tm & BT_A) pa = 1;
        if (tm & BT_B) pb = 1;
        if (tm & BT_X) px = 1;
        if (tm & BT_Y) py = 1;
        if (tm & BT_L) pl = 1;
        if (tm & BT_R) pr = 1;
        if (tm & BT_START) pstart = 1;
        if (tm & BT_SELECT) pselect = 1;
    }

    if (save_combo_req) {
        pa = 1; pb = 1; pstart = 1; pselect = 1;
        px = 0; py = 0; pl = 0; pr = 0;
        jup = jdown = jleft = jright = 0;
    }

    /* Whenever START + SELECT are held together (native Save & Quit combo!),
     * immediately unstash permanent items and NEVER poke 0xDB00/0xDB01 so the
     * game saves the 100% authentic inventory to cartridge SRAM! */
    int native_save_chord = (pstart && pselect);
    if (native_save_chord && inv_stashed) {
        la_restore_stashed_inventory(ctx);
        real_b = gb_read8(ctx, ADDR_INV_B_SLOT);
        real_a = gb_read8(ctx, ADDR_INV_A_SLOT);
    }

    int dialog_open = (gb_read8(ctx, ADDR_DIALOG_STATE) & 0x7F) != 0;
    int in_world = (type == GAMEPLAY_WORLD && sub == GAMEPLAY_WORLD_INTERACTIVE);

    int want_a = 0, want_b = 0;
    uint8_t slot_a = real_a, slot_b = real_b;
    int poke_a = 0, poke_b = 0;

    int l_released = (prev_l && !pl && has_boots) ? 1 : 0;

    if (cfg.modern && type == GAMEPLAY_WORLD && has_boots) {
        /* Switch Remake Hold-to-Dash (L):
         * In original GB LADX, releasing the Boots button only zeroed the charge
         * meter (0xC14B), leaving Link running forever (0xC14A != 0) until he
         * hit a wall or got a new D-Pad press edge. In Remake mode:
         *   - Releasing L while charging cancels 0xC14B immediately.
         *   - Releasing L while dashing stops Link cleanly as soon as he is on
         *     the ground (preserving mid-air momentum during a L+X dash-jump!). */
        if (!pl || dialog_open || native_save_chord) {
            uint8_t dashing = gb_read8(ctx, 0xC14A);
            uint8_t in_air  = (uint8_t)(gb_read8(ctx, 0xC146) | gb_read8(ctx, 0xFFA2));
            if (!dashing) {
                if (gb_read8(ctx, 0xC14B) != 0) gb_write8(ctx, 0xC14B, 0);
            } else if (!in_air) {
                gb_write8(ctx, 0xC14B, 0);
                gb_write8(ctx, 0xC14A, 0);
                if (sub == GAMEPLAY_WORLD_INTERACTIVE) {
                    gb_write8(ctx, 0xFF9A, 0);
                    gb_write8(ctx, 0xFF9B, 0);
                }
                if (!pb && gb_read8(ctx, 0xC137) == 0x05)
                    gb_write8(ctx, 0xC137, 0);
            }
        }
    }

    if (native_save_chord) {
        want_a = pa;
        want_b = pb;
    } else if (in_world && (!dialog_open || (!cfg.modern && l_released))) {
        if (cfg.modern) {
            int a_busy = 0;
            if (pr && has_shield) {
                slot_a = INV_SHIELD; poke_a = 1; want_a = 1; a_busy = 1;
            } else if (pl && has_boots) {
                slot_a = INV_BOOTS;  poke_a = 1; want_a = 1; a_busy = 1;
                /* Switch Remake Sword-Dash: once Pegasus dash launches (0xC14A != 0),
                 * replicate Bank 0 00:1183..00:11B7 natively so Link holds his Sword
                 * forward (0xC137 = 5, 0xC16A = 5) without occupying slot_b or PAD_B.
                 * Note: do NOT check 0xC160 (set to 1 by 03:714F whenever an enemy
                 * takes sword damage and never cleared until a manual B swing!), and
                 * do NOT clear 0xC1AC during active 0xC16D hit-recoil frames. */
                if (has_sword && !pb && gb_read8(ctx, 0xC14A) != 0 &&
                    (gb_read8(ctx, 0xC167) | gb_read8(ctx, 0xC1A4) | gb_read8(ctx, 0xC117)) == 0 &&
                    (gb_read8(ctx, 0xC1AD) & 0x03) == 0) {
                    uint8_t sw = gb_read8(ctx, 0xC137);
                    uint8_t recoil_done = (gb_read8(ctx, 0xC146) == 0 &&
                                           gb_read8(ctx, 0xC16D) == 0 &&
                                           (sw == 0x03 || sw == 0x04));
                    if (sw == 0 || sw >= 0x05 || recoil_done) {
                        gb_write8(ctx, 0xC137, 0x05);
                        gb_write8(ctx, 0xC16A, 0x05);
                        gb_write8(ctx, 0xC138, 0x00);
                        gb_write8(ctx, 0xC122, 0x00);
                    }
                }
            } else if (pa) {
                /* Action button: always sends PAD_A to talk/read/open chests;
                 * pokes Bracelet if owned, or 0x00 if not so pressing A never
                 * accidentally fires the X-slot item. */
                slot_a = has_bracelet ? INV_BRACELET : 0x00;
                poke_a = 1; want_a = 1; a_busy = 1;
            }

            /* B channel + X/Y items (supports simultaneous combos: X+Y Bomb-Arrows,
             * X+B Jump-Slash, L+X / L+Y Dash-Jump, R+B Shield+Sword). */
            if (pb) {
                if (has_sword) { slot_b = INV_SWORD; poke_b = 1; want_b = 1; }
                if (px && !a_busy && real_a != 0) { want_a = 1; a_busy = 1; }
            } else if (px && py) {
                /* Simultaneous X + Y (e.g. Bomb + Bow = Bomb-Arrow!) */
                if (!a_busy && real_a != 0) { want_a = 1; a_busy = 1; }
                if (real_b != 0)            { want_b = 1; }
            } else if (px) {
                if (!a_busy) {
                    if (real_a != 0) { want_a = 1; a_busy = 1; }
                } else if (real_a != 0) {
                    slot_b = real_a; poke_b = 1; want_b = 1;
                }
            } else if (py) {
                if (real_b != 0) { want_b = 1; }
            }
        } else { /* classic: A/B stay as they are, shoulders borrow the A channel */
            want_a = pa || py;
            want_b = pb || px;
            if (l_released) {
                slot_a = INV_BOOTS; poke_a = 1; want_a = 0;
            } else if (pr && has_shield) {
                slot_a = INV_SHIELD; poke_a = 1; want_a = 1;
            } else if (pl && has_boots) {
                slot_a = INV_BOOTS;  poke_a = 1; want_a = 1;
            }
        }

        if (poke_a && slot_a != real_a) {
            gb_write8(ctx, ADDR_INV_A_SLOT, slot_a);
            poke_a_val = slot_a;
            poked_a = 1;
        } else {
            poke_a = 0;
        }
        if (poke_b && slot_b != real_b) {
            gb_write8(ctx, ADDR_INV_B_SLOT, slot_b);
            poke_b_val = slot_b;
            poked_b = 1;
        } else {
            poke_b = 0;
        }
    } else if (cfg.modern && type == GAMEPLAY_INVENTORY && !dialog_open) {
        /* Inventory subscreen (0x0C): X equips directly to X (A-slot) and
         * Y equips directly to Y (B-slot)! Keep A+B+Start+Select Save&Quit working. */
        if (pstart && pselect) {
            want_a = pa;
            want_b = pb;
        } else {
            want_a = px;
            want_b = py;
        }
    } else {
        /* Dialogs, map, title, file select: plain Game Boy A/B behaviour. */
        want_a = pa;
        want_b = pb;
    }

    /* Rebuild the joypad from scratch: the runtime's default pad bindings
     * map X/Y to Select/Start, which is exactly what we must not do.
     * If no LA_TEST_INPUT is active and no physical key/button is held,
     * leave the runtime's state alone so --input scripts still work. */
    uint8_t dpad = g_joypad_dpad;
    uint8_t buttons = g_joypad_buttons;
    int any_physical = jup||jdown||jleft||jright||pa||pb||px||py||pl||pr||pstart||pselect;
    int force_rebuild =
#ifdef LA_HAVE_EVDEV
        ev_ok ? 1 : 0;
#else
        0;
#endif
    if (force_rebuild || test_count || any_physical || type == GAMEPLAY_WORLD || type == GAMEPLAY_INVENTORY) {
        dpad = 0xFF; buttons = 0xFF;
        if (jup)    dpad &= (uint8_t)~PAD_UP;
        if (jdown)  dpad &= (uint8_t)~PAD_DOWN;
        if (jleft)  dpad &= (uint8_t)~PAD_LEFT;
        if (jright) dpad &= (uint8_t)~PAD_RIGHT;
        if (want_a) buttons &= (uint8_t)~PAD_A;
        if (want_b) buttons &= (uint8_t)~PAD_B;
        if (pselect)buttons &= (uint8_t)~PAD_SELECT;
        if (pstart) buttons &= (uint8_t)~PAD_START;
        g_joypad_dpad = dpad;
        g_joypad_buttons = buttons;
    }

    hud_btn = (uint16_t)((jup ? BT_UP : 0) | (jdown ? BT_DOWN : 0) | (jleft ? BT_LEFT : 0) |
                         (jright ? BT_RIGHT : 0) | (pa ? BT_A : 0) | (pb ? BT_B : 0) |
                         (px ? BT_X : 0) | (py ? BT_Y : 0) | (pl ? BT_L : 0) | (pr ? BT_R : 0) |
                         (pstart ? BT_START : 0) | (pselect ? BT_SELECT : 0));
    hud_active = in_world ? 1 : 0;
    hud_gtype  = type;
    hud_in_save = (type != GAMEPLAY_INTRO && type != GAMEPLAY_FILE_SELECT);
    hud_slot_a = real_a;
    hud_slot_b = real_b;
    hud_has_sword    = (uint8_t)has_sword;
    hud_has_shield   = (uint8_t)has_shield;
    hud_has_bracelet = (uint8_t)has_bracelet;
    hud_has_boots    = (uint8_t)has_boots;
    hud_sword_lvl    = gb_read8(ctx, ADDR_SWORD_LVL);
    hud_shield_lvl   = gb_read8(ctx, ADDR_SHIELD_LVL);
    hud_bombs        = gb_read8(ctx, ADDR_BOMB_CNT);
    hud_arrows       = gb_read8(ctx, ADDR_ARROW_CNT);
    hud_powder       = gb_read8(ctx, ADDR_POWDER_CNT);

    if (dbg) {
        static uint8_t lt = 0xFF, ls = 0xFF;
        static int last = -1;
        int state = (in_world ? 1 : 0) | (poke_a ? 2 : 0) | (poke_b ? 4 : 0) |
                    (want_a ? 8 : 0) | (want_b ? 16 : 0) | (pr << 5) | (pl << 6);
        if (type != lt || sub != ls || state != last) {
            lt = type; ls = sub; last = state;
            fprintf(stderr,
                    "[LAC] f=%u type=%02X sub=%02X world=%d A:%d->%02X B:%d->%02X "
                    "btn=%02X dpad=%02X (a=%d b=%d x=%d y=%d l=%d r=%d st=%d se=%d)\n",
                    frame_no, type, sub, in_world, poke_a, poke_a ? poke_a_val : real_a,
                    poke_b, poke_b ? poke_b_val : real_b, buttons, dpad,
                    pa, pb, px, py, pl, pr, pstart, pselect);
        }
    }

    prev_l = (pl && has_boots) ? 1 : 0;
}
