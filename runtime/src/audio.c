/**
 * @file audio.c
 * @brief GameBoy Audio Processing Unit implementation
 */

#include "audio.h"
#include "gbrt_debug.h"
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Internal Structures
 * ========================================================================== */

typedef struct {
    /* Registers */
    uint8_t nr10; /* Sweep */
    uint8_t nr11; /* Duty/Length */
    uint8_t nr12; /* Envelope */
    uint8_t nr13; /* Freq Lo */
    uint8_t nr14; /* Freq Hi */

    /* Internal State */
    uint16_t freq;       /* Calculated frequency */
    int length_counter;  /* Length counter */
    bool length_enabled;
    int volume;
    int env_timer;
    bool enabled;

    /* Sweep State */
    int sweep_timer;
    uint16_t shadow_freq;
    bool sweep_enabled;

    /* Generation */
    uint32_t timer;
    int wave_pos;
} Channel1;

typedef struct {
    uint8_t nr21;
    uint8_t nr22;
    uint8_t nr23;
    uint8_t nr24;

    uint16_t freq;
    int length_counter;
    bool length_enabled;
    int volume;
    int env_timer;
    bool enabled;

    uint32_t timer;
    int wave_pos;
} Channel2;

typedef struct {
    uint8_t nr30; /* Enable */
    uint8_t nr31; /* Length */
    uint8_t nr32; /* Level */
    uint8_t nr33; /* Freq Lo */
    uint8_t nr34; /* Freq Hi */

    uint8_t wave_ram[16];

    uint16_t freq;
    int length_counter;
    bool length_enabled;
    bool enabled;
    int wave_pos;

    /* Generation */
    uint32_t timer;
} Channel3;

typedef struct {
    uint8_t nr41; /* Length */
    uint8_t nr42; /* Envelope */
    uint8_t nr43; /* Poly */
    uint8_t nr44; /* Counter/Consecutive */

    int length_counter;
    bool length_enabled;
    int volume;
    int env_timer;
    uint16_t lfsr;
    bool enabled;
    uint32_t timer;   /* Cycle accumulator for LFSR clocking */
} Channel4;

typedef struct GBAudio {
    Channel1 ch1;
    Channel2 ch2;
    Channel3 ch3;
    Channel4 ch4;

    uint8_t nr50; /* Channel control / ON-OFF / Volume */
    uint8_t nr51; /* Selection of Sound output terminal */
    uint8_t nr52; /* Sound on/off */

    /* Frame Sequencer */
    uint32_t fs_timer;
    int fs_step;

    /* Sample Generation (16.16 fixed-point T-cycles/sample + box-filter integration) */
    uint32_t sample_rate;
    uint32_t sample_period_fp;
    int32_t  sample_timer_fp;
    int64_t  acc_l;
    int64_t  acc_r;
    uint32_t acc_cycles;

    /* Analog CGB Output Stage: High-Pass DC Blocker + Reconstruction Low-Pass */
    int32_t  hp_prev_l, hp_prev_r;
    int32_t  hp_out_l,  hp_out_r;
    int32_t  lp_out_l,  lp_out_r;

} GBAudio;

/* ============================================================================
 * Internal Helpers
 * ========================================================================== */

static const uint8_t DUTY_CYCLES[4][8] = {
    {0, 0, 0, 0, 0, 0, 0, 1}, /* 12.5% */
    {1, 0, 0, 0, 0, 0, 0, 1}, /* 25% */
    {1, 0, 0, 0, 0, 1, 1, 1}, /* 50% */
    {0, 1, 1, 1, 1, 1, 1, 0}  /* 75% */
};

/* Noise Divisors: (Divider code) => (Divisor) */
static const int NOISE_DIVISORS[8] = { 8, 16, 32, 48, 64, 80, 96, 112 };

static uint16_t calc_sweep(Channel1* ch) {
    uint16_t new_freq = ch->shadow_freq;
    uint8_t shift = ch->nr10 & 0x07;
    bool sub = (ch->nr10 & 0x08) != 0;

    if (shift > 0) {
        uint16_t delta = new_freq >> shift;
        if (sub) new_freq -= delta;
        else     new_freq += delta;
    }
    return new_freq;
}

static void step_envelope(int* timer, int* volume, uint8_t env_reg) {
    if (*timer > 0) {
        (*timer)--;
        if (*timer == 0) {
            uint8_t period = env_reg & 0x07;
            if (period > 0) {
                *timer = period;
                bool up = (env_reg & 0x08) != 0;
                if (up && *volume < 15) (*volume)++;
                else if (!up && *volume > 0) (*volume)--;
            } else {
                *timer = 8;
            }
        }
    }
}

/* ============================================================================
 * Public Interface
 * ========================================================================== */

void* gb_audio_create(void) {
    GBAudio* apu = (GBAudio*)calloc(1, sizeof(GBAudio));
    if (!apu) return NULL;

    /* Default 44100 Hz; platform overrides via gb_audio_set_sample_rate. */
    gb_audio_set_sample_rate(apu, 44100);

    return apu;
}

void gb_audio_destroy(void* apu) {
    free(apu);
}

void gb_audio_set_sample_rate(void* apu_ptr, int hz) {
    GBAudio* apu = (GBAudio*)apu_ptr;
    if (!apu || hz <= 0) return;
    apu->sample_rate = (uint32_t)hz;
    apu->sample_period_fp = (uint32_t)(((uint64_t)4194304 << 16) / (uint32_t)hz);
    if (apu->sample_period_fp < 0x10000u) apu->sample_period_fp = 0x10000u;
    apu->sample_timer_fp = (int32_t)apu->sample_period_fp;
}

void gb_audio_reset(void* apu_ptr) {
    GBAudio* apu = (GBAudio*)apu_ptr;
    if (!apu) return;
    uint32_t saved_rate = (apu->sample_rate > 0) ? apu->sample_rate : 44100;
    memset(apu, 0, sizeof(GBAudio));
    gb_audio_set_sample_rate(apu, (int)saved_rate);

    /* Initial Register Values (Standard DMG) */
    apu->ch1.nr10 = 0x80;
    apu->ch1.nr11 = 0xBF;
    apu->ch1.nr12 = 0xF3;
    apu->ch1.nr14 = 0xBF;

    apu->ch2.nr21 = 0x3F;
    apu->ch2.nr22 = 0x00;
    apu->ch2.nr24 = 0xBF;

    apu->ch3.nr30 = 0x7F;
    apu->ch3.nr31 = 0xFF;
    apu->ch3.nr32 = 0x9F;
    apu->ch3.nr34 = 0xBF;

    apu->ch4.nr41 = 0xFF;
    apu->ch4.nr42 = 0x00;
    apu->ch4.nr43 = 0x00;
    apu->ch4.nr44 = 0xBF;

    apu->nr50 = 0x77;
    apu->nr51 = 0xF3;
    apu->nr52 = 0xF1; /* Audio ON */
}

uint8_t gb_audio_read(GBContext* ctx, uint16_t addr) {
    GBAudio* apu = (GBAudio*)ctx->apu;
    if (!apu) return 0xFF;

    switch (addr) {
        /* Channel 1 */
        case 0xFF10: return apu->ch1.nr10 | 0x80;
        case 0xFF11: return apu->ch1.nr11 | 0x3F;
        case 0xFF12: return apu->ch1.nr12;
        case 0xFF13: return 0xFF; /* Write only */
        case 0xFF14: return apu->ch1.nr14 | 0xBF;

        /* Channel 2 */
        case 0xFF15: return 0xFF; /* Not used */
        case 0xFF16: return apu->ch2.nr21 | 0x3F;
        case 0xFF17: return apu->ch2.nr22;
        case 0xFF18: return 0xFF; /* Write only */
        case 0xFF19: return apu->ch2.nr24 | 0xBF;

        /* Channel 3 */
        case 0xFF1A: return apu->ch3.nr30 | 0x7F;
        case 0xFF1B: return 0xFF; /* Write only */
        case 0xFF1C: return apu->ch3.nr32 | 0x9F;
        case 0xFF1D: return 0xFF; /* Write only */
        case 0xFF1E: return apu->ch3.nr34 | 0xBF;

        /* Channel 4 */
        case 0xFF1F: return 0xFF; /* Not used */
        case 0xFF20: return apu->ch4.nr41 | 0xFF;
        case 0xFF21: return apu->ch4.nr42;
        case 0xFF22: return apu->ch4.nr43;
        case 0xFF23: return apu->ch4.nr44 | 0xBF;

        /* Control */
        case 0xFF24: return apu->nr50;
        case 0xFF25: return apu->nr51;
        case 0xFF26: {
            /* NR52 - Power Status */
            uint8_t val = (apu->nr52 & 0x80) | 0x70;
            if (apu->ch1.enabled) val |= 0x01;
            if (apu->ch2.enabled) val |= 0x02;
            if (apu->ch3.enabled) val |= 0x04;
            if (apu->ch4.enabled) val |= 0x08;
            return val;
        }

        /* Wave RAM */
        case 0xFF30: case 0xFF31: case 0xFF32: case 0xFF33:
        case 0xFF34: case 0xFF35: case 0xFF36: case 0xFF37:
        case 0xFF38: case 0xFF39: case 0xFF3A: case 0xFF3B:
        case 0xFF3C: case 0xFF3D: case 0xFF3E: case 0xFF3F:
            if (apu->ch3.enabled) {
                return apu->ch3.wave_ram[(apu->ch3.wave_pos >> 1) & 0x0F];
            }
            return apu->ch3.wave_ram[addr - 0xFF30];

        default: return 0xFF;
    }
}

void gb_audio_write(GBContext* ctx, uint16_t addr, uint8_t value) {
    GBAudio* apu = (GBAudio*)ctx->apu;
    if (!apu) return;

    bool power_on = (apu->nr52 & 0x80) != 0;

    if (addr == 0xFF26) {
        /* NR52 - Power Control */
        apu->nr52 = (apu->nr52 & 0x0F) | (value & 0x80);
        if (!(value & 0x80)) {
            memset(&apu->ch1, 0, sizeof(Channel1));
            memset(&apu->ch2, 0, sizeof(Channel2));
            /* Note: Wave RAM survives NR52 power-off on DMG/CGB! */
            uint8_t saved_wave[16];
            memcpy(saved_wave, apu->ch3.wave_ram, sizeof(saved_wave));
            memset(&apu->ch3, 0, sizeof(Channel3));
            memcpy(apu->ch3.wave_ram, saved_wave, sizeof(saved_wave));
            memset(&apu->ch4, 0, sizeof(Channel4));
            apu->nr50 = 0;
            apu->nr51 = 0;
        }
        return;
    }

    if (!power_on && addr != 0xFF26 && !(addr >= 0xFF30 && addr <= 0xFF3F)) {
        return;
    }

    switch (addr) {
        /* Channel 1 */
        case 0xFF10: apu->ch1.nr10 = value; break;
        case 0xFF11:
            apu->ch1.nr11 = value;
            apu->ch1.length_counter = 64 - (value & 0x3F);
            break;
        case 0xFF12:
            apu->ch1.nr12 = value;
            if ((value & 0xF8) == 0) apu->ch1.enabled = false;
            break;
        case 0xFF13: apu->ch1.nr13 = value; break;
        case 0xFF14:
            apu->ch1.nr14 = value;
            apu->ch1.length_enabled = (value & 0x40) != 0;
            if (value & 0x80) {
                apu->ch1.enabled = (apu->ch1.nr12 & 0xF8) != 0;
                if (apu->ch1.length_counter == 0) apu->ch1.length_counter = 64;
                apu->ch1.timer = 0;
                apu->ch1.volume = (apu->ch1.nr12 >> 4);
                apu->ch1.env_timer = (apu->ch1.nr12 & 0x07);
                if (apu->ch1.env_timer == 0) apu->ch1.env_timer = 8;

                apu->ch1.shadow_freq = apu->ch1.nr13 | ((apu->ch1.nr14 & 0x07) << 8);
                uint8_t sweep_period = (apu->ch1.nr10 >> 4) & 0x07;
                apu->ch1.sweep_timer = (sweep_period == 0) ? 8 : sweep_period;
                apu->ch1.sweep_enabled = (sweep_period > 0) || ((apu->ch1.nr10 & 0x07) > 0);
                if ((apu->ch1.nr10 & 0x07) > 0) {
                    if (calc_sweep(&apu->ch1) > 2047) apu->ch1.enabled = false;
                }
            }
            break;

        /* Channel 2 */
        case 0xFF16:
            apu->ch2.nr21 = value;
            apu->ch2.length_counter = 64 - (value & 0x3F);
            break;
        case 0xFF17:
            apu->ch2.nr22 = value;
            if ((value & 0xF8) == 0) apu->ch2.enabled = false;
            break;
        case 0xFF18: apu->ch2.nr23 = value; break;
        case 0xFF19:
            apu->ch2.nr24 = value;
            apu->ch2.length_enabled = (value & 0x40) != 0;
            if (value & 0x80) {
                apu->ch2.enabled = (apu->ch2.nr22 & 0xF8) != 0;
                if (apu->ch2.length_counter == 0) apu->ch2.length_counter = 64;
                apu->ch2.timer = 0;
                apu->ch2.volume = (apu->ch2.nr22 >> 4);
                apu->ch2.env_timer = (apu->ch2.nr22 & 0x07);
                if (apu->ch2.env_timer == 0) apu->ch2.env_timer = 8;
            }
            break;

        /* Channel 3 */
        case 0xFF1A:
            apu->ch3.nr30 = value;
            if (!(value & 0x80)) apu->ch3.enabled = false;
            break;
        case 0xFF1B:
            apu->ch3.nr31 = value;
            apu->ch3.length_counter = 256 - value;
            break;
        case 0xFF1C: apu->ch3.nr32 = value; break;
        case 0xFF1D: apu->ch3.nr33 = value; break;
        case 0xFF1E:
            apu->ch3.nr34 = value;
            apu->ch3.length_enabled = (value & 0x40) != 0;
            if (value & 0x80) {
                apu->ch3.enabled = (apu->ch3.nr30 & 0x80) != 0;
                if (apu->ch3.length_counter == 0) apu->ch3.length_counter = 256;
                apu->ch3.wave_pos = 0;
                apu->ch3.timer = 0;
            }
            break;

        /* Channel 4 */
        case 0xFF20:
            apu->ch4.nr41 = value;
            apu->ch4.length_counter = 64 - (value & 0x3F);
            break;
        case 0xFF21:
            apu->ch4.nr42 = value;
            if ((value & 0xF8) == 0) apu->ch4.enabled = false;
            break;
        case 0xFF22: apu->ch4.nr43 = value; break;
        case 0xFF23:
            apu->ch4.nr44 = value;
            apu->ch4.length_enabled = (value & 0x40) != 0;
            if (value & 0x80) {
                apu->ch4.enabled = (apu->ch4.nr42 & 0xF8) != 0;
                if (apu->ch4.length_counter == 0) apu->ch4.length_counter = 64;
                apu->ch4.volume = (apu->ch4.nr42 >> 4);
                apu->ch4.env_timer = (apu->ch4.nr42 & 0x07);
                if (apu->ch4.env_timer == 0) apu->ch4.env_timer = 8;
                apu->ch4.lfsr = 0x7FFF;
                apu->ch4.timer = 0;
            }
            break;

        /* Control */
        case 0xFF24: apu->nr50 = value; break;
        case 0xFF25: apu->nr51 = value; break;

        /* Wave RAM */
        case 0xFF30: case 0xFF31: case 0xFF32: case 0xFF33:
        case 0xFF34: case 0xFF35: case 0xFF36: case 0xFF37:
        case 0xFF38: case 0xFF39: case 0xFF3A: case 0xFF3B:
        case 0xFF3C: case 0xFF3D: case 0xFF3E: case 0xFF3F:
            if (!apu->ch3.enabled || !(apu->ch3.nr30 & 0x80)) {
                apu->ch3.wave_ram[addr - 0xFF30] = value;
            } else {
                /* CGB hardware behavior: writes while active hit current wave byte */
                apu->ch3.wave_ram[(apu->ch3.wave_pos >> 1) & 0x0F] = value;
            }
            break;
    }
}

static void apu_emit_filtered_sample(GBContext* ctx, GBAudio* apu, int32_t raw_l, int32_t raw_r) {
    /* 1. CGB Capacitive High-Pass DC Blocker (~18 Hz cutoff):
     *    Eliminates any residual DC offset when channels toggle on/off so the
     *    speaker cone always rests strictly at 0. */
    int32_t hp_l = raw_l - apu->hp_prev_l + ((apu->hp_out_l * 32680) >> 15);
    int32_t hp_r = raw_r - apu->hp_prev_r + ((apu->hp_out_r * 32680) >> 15);
    apu->hp_prev_l = raw_l;
    apu->hp_prev_r = raw_r;
    apu->hp_out_l  = hp_l;
    apu->hp_out_r  = hp_r;

    /* 2. CGB Analog Output Reconstruction Low-Pass (~14 kHz cutoff):
     *    Softens harsh ultrasonic square/LFSR Nyquist edges just like real
     *    Game Boy Color analog hardware without dulling chiptune clarity. */
    int32_t lp_l = apu->lp_out_l + (((hp_l - apu->lp_out_l) * 23593) >> 15);
    int32_t lp_r = apu->lp_out_r + (((hp_r - apu->lp_out_r) * 23593) >> 15);
    apu->lp_out_l = lp_l;
    apu->lp_out_r = lp_r;

    if (lp_l >  32767) lp_l =  32767;
    if (lp_l < -32767) lp_l = -32767;
    if (lp_r >  32767) lp_r =  32767;
    if (lp_r < -32767) lp_r = -32767;

    gb_audio_callback(ctx, (int16_t)lp_l, (int16_t)lp_r);
}

static inline void apu_step_frame_sequencer(GBAudio* apu) {
    apu->fs_step = (apu->fs_step + 1) & 7;

    /* Step Length (256 Hz): Steps 0, 2, 4, 6 */
    if ((apu->fs_step & 1) == 0) {
        if (apu->ch1.length_enabled && apu->ch1.length_counter > 0) {
            if (--apu->ch1.length_counter == 0) apu->ch1.enabled = false;
        }
        if (apu->ch2.length_enabled && apu->ch2.length_counter > 0) {
            if (--apu->ch2.length_counter == 0) apu->ch2.enabled = false;
        }
        if (apu->ch3.length_enabled && apu->ch3.length_counter > 0) {
            if (--apu->ch3.length_counter == 0) apu->ch3.enabled = false;
        }
        if (apu->ch4.length_enabled && apu->ch4.length_counter > 0) {
            if (--apu->ch4.length_counter == 0) apu->ch4.enabled = false;
        }
    }

    /* Step Sweep (128 Hz): Steps 2, 6 */
    if (apu->fs_step == 2 || apu->fs_step == 6) {
        Channel1* ch1 = &apu->ch1;
        if (ch1->sweep_enabled && ch1->enabled) {
            ch1->sweep_timer--;
            if (ch1->sweep_timer <= 0) {
                uint8_t period = (ch1->nr10 >> 4) & 0x07;
                ch1->sweep_timer = (period == 0) ? 8 : period;
                if (period > 0 && (ch1->nr10 & 0x07) > 0) {
                    uint16_t new_freq = calc_sweep(ch1);
                    if (new_freq <= 2047) {
                        ch1->shadow_freq = new_freq;
                        ch1->nr13 = new_freq & 0xFF;
                        ch1->nr14 = (ch1->nr14 & ~0x07) | ((new_freq >> 8) & 0x07);
                        if (calc_sweep(ch1) > 2047) ch1->enabled = false;
                    } else {
                        ch1->enabled = false;
                    }
                }
            }
        }
    }

    /* Step Envelope (64 Hz): Step 7 */
    if (apu->fs_step == 7) {
        if (apu->ch1.enabled) step_envelope(&apu->ch1.env_timer, &apu->ch1.volume, apu->ch1.nr12);
        if (apu->ch2.enabled) step_envelope(&apu->ch2.env_timer, &apu->ch2.volume, apu->ch2.nr22);
        if (apu->ch4.enabled) step_envelope(&apu->ch4.env_timer, &apu->ch4.volume, apu->ch4.nr42);
    }
}

void gb_audio_step(GBContext* ctx, uint32_t cycles) {
    GBAudio* apu = (GBAudio*)ctx->apu;
    if (!apu || cycles == 0) return;

    /* When NR52 bit 7 is off, still clock out clean DC-filtered silence so the
     * audio device queue never underruns during brief APU resets. */
    if (!(apu->nr52 & 0x80)) {
        apu->sample_timer_fp -= (int32_t)(cycles << 16);
        while (apu->sample_timer_fp <= 0) {
            apu->sample_timer_fp += (int32_t)apu->sample_period_fp;
            apu->acc_l = 0; apu->acc_r = 0; apu->acc_cycles = 0;
            apu_emit_filtered_sample(ctx, apu, 0, 0);
        }
        return;
    }

    /* Event-driven bandlimited box-filter integration at 4.194304 MHz:
     * Recompiled basic blocks call gb_tick() with up to 252 T-cycles at once.
     * Stepping directly from one channel/sequencer/sample event to the next
     * integrates every ultrasonic wave nibble, square transition, and LFSR
     * noise shift with exact 4.19 MHz precision (zero block-stepping aliasing)
     * and bipolar zero-centered DACs (zero +15000 DC bias or envelope clicks). */
    while (cycles > 0) {
        uint32_t dt = cycles;

        uint32_t fs_left = (apu->fs_timer < 8192u) ? (8192u - apu->fs_timer) : 1u;
        if (dt > fs_left) dt = fs_left;

        uint32_t samp_left = (apu->sample_timer_fp > 0)
            ? (uint32_t)(((uint32_t)apu->sample_timer_fp + 0xFFFFu) >> 16)
            : 1u;
        if (samp_left == 0) samp_left = 1u;
        if (dt > samp_left) dt = samp_left;

        uint32_t p1 = 4, p2 = 4, p3 = 2, p4 = 8;
        if (apu->ch1.enabled) {
            uint16_t f1 = apu->ch1.nr13 | ((apu->ch1.nr14 & 0x07) << 8);
            p1 = (uint32_t)(2048 - f1) * 4u;
            if (p1 < 4u) p1 = 4u;
            uint32_t left1 = (apu->ch1.timer < p1) ? (p1 - apu->ch1.timer) : 1u;
            if (dt > left1) dt = left1;
        }
        if (apu->ch2.enabled) {
            uint16_t f2 = apu->ch2.nr23 | ((apu->ch2.nr24 & 0x07) << 8);
            p2 = (uint32_t)(2048 - f2) * 4u;
            if (p2 < 4u) p2 = 4u;
            uint32_t left2 = (apu->ch2.timer < p2) ? (p2 - apu->ch2.timer) : 1u;
            if (dt > left2) dt = left2;
        }
        if (apu->ch3.enabled) {
            uint16_t f3 = apu->ch3.nr33 | ((apu->ch3.nr34 & 0x07) << 8);
            p3 = (uint32_t)(2048 - f3) * 2u;
            if (p3 < 2u) p3 = 2u;
            uint32_t left3 = (apu->ch3.timer < p3) ? (p3 - apu->ch3.timer) : 1u;
            if (dt > left3) dt = left3;
        }
        uint8_t ch4_s = apu->ch4.nr43 >> 4;
        if (apu->ch4.enabled && ch4_s < 14) {
            p4 = (uint32_t)NOISE_DIVISORS[apu->ch4.nr43 & 7] << ch4_s;
            if (p4 < 8u) p4 = 8u;
            uint32_t left4 = (apu->ch4.timer < p4) ? (p4 - apu->ch4.timer) : 1u;
            if (dt > left4) dt = left4;
        }
        if (dt == 0) dt = 1u;

        /* Instantaneous bipolar (-15..+15 per channel) stereo mix across `dt` */
        int32_t mix_l = 0, mix_r = 0;

        if (apu->ch1.enabled && (apu->ch1.nr12 & 0xF8)) {
            int duty = (apu->ch1.nr11 >> 6) & 3;
            int v = DUTY_CYCLES[duty][apu->ch1.wave_pos] ? apu->ch1.volume : -apu->ch1.volume;
            if (apu->nr51 & 0x01) mix_r += v;
            if (apu->nr51 & 0x10) mix_l += v;
        }
        if (apu->ch2.enabled && (apu->ch2.nr22 & 0xF8)) {
            int duty = (apu->ch2.nr21 >> 6) & 3;
            int v = DUTY_CYCLES[duty][apu->ch2.wave_pos] ? apu->ch2.volume : -apu->ch2.volume;
            if (apu->nr51 & 0x02) mix_r += v;
            if (apu->nr51 & 0x20) mix_l += v;
        }
        if (apu->ch3.enabled && (apu->ch3.nr30 & 0x80)) {
            uint8_t byte = apu->ch3.wave_ram[(apu->ch3.wave_pos >> 1) & 0x0F];
            uint8_t nib  = (apu->ch3.wave_pos & 1) ? (byte & 0x0F) : (byte >> 4);
            int w = (int)nib * 2 - 15; /* Centered -15..+15 before NR32 shift! */
            switch ((apu->ch3.nr32 >> 5) & 3) {
                case 0: w = 0;     break;
                case 1:            break;
                case 2: w /= 2;    break;
                case 3: w /= 4;    break;
            }
            if (apu->nr51 & 0x04) mix_r += w;
            if (apu->nr51 & 0x40) mix_l += w;
        }
        if (apu->ch4.enabled && (apu->ch4.nr42 & 0xF8)) {
            int v = (!(apu->ch4.lfsr & 1)) ? apu->ch4.volume : -apu->ch4.volume;
            if (apu->nr51 & 0x08) mix_r += v;
            if (apu->nr51 & 0x80) mix_l += v;
        }

        /* Master NR50 volume (1..8) * 38 -> ±18240 max 4-ch sum (-5.1 dBFS clean headroom) */
        int vol_l = ((apu->nr50 >> 4) & 7) + 1;
        int vol_r = (apu->nr50 & 7) + 1;
        int32_t inst_l = mix_l * vol_l * 38;
        int32_t inst_r = mix_r * vol_r * 38;

        apu->acc_l += (int64_t)inst_l * (int64_t)dt;
        apu->acc_r += (int64_t)inst_r * (int64_t)dt;
        apu->acc_cycles += dt;

        /* Advance timers by `dt` */
        cycles -= dt;

        apu->fs_timer += dt;
        while (apu->fs_timer >= 8192u) {
            apu->fs_timer -= 8192u;
            apu_step_frame_sequencer(apu);
        }

        if (apu->ch1.enabled) {
            apu->ch1.timer += dt;
            while (apu->ch1.timer >= p1) {
                apu->ch1.timer -= p1;
                apu->ch1.wave_pos = (apu->ch1.wave_pos + 1) & 7;
            }
        }
        if (apu->ch2.enabled) {
            apu->ch2.timer += dt;
            while (apu->ch2.timer >= p2) {
                apu->ch2.timer -= p2;
                apu->ch2.wave_pos = (apu->ch2.wave_pos + 1) & 7;
            }
        }
        if (apu->ch3.enabled) {
            apu->ch3.timer += dt;
            while (apu->ch3.timer >= p3) {
                apu->ch3.timer -= p3;
                apu->ch3.wave_pos = (apu->ch3.wave_pos + 1) & 31;
            }
        }
        if (apu->ch4.enabled && ch4_s < 14) {
            apu->ch4.timer += dt;
            while (apu->ch4.timer >= p4) {
                apu->ch4.timer -= p4;
                uint16_t lfsr = apu->ch4.lfsr;
                uint16_t xor_res = (uint16_t)((lfsr & 1u) ^ ((lfsr >> 1) & 1u));
                lfsr = (uint16_t)((lfsr >> 1) | (xor_res << 14));
                if (apu->ch4.nr43 & 0x08) {
                    lfsr = (uint16_t)((lfsr & ~0x40u) | (xor_res << 6));
                }
                apu->ch4.lfsr = lfsr;
            }
        }

        apu->sample_timer_fp -= (int32_t)(dt << 16);
        while (apu->sample_timer_fp <= 0) {
            apu->sample_timer_fp += (int32_t)apu->sample_period_fp;
            int32_t raw_l = (apu->acc_cycles > 0)
                ? (int32_t)(apu->acc_l / (int64_t)apu->acc_cycles)
                : inst_l;
            int32_t raw_r = (apu->acc_cycles > 0)
                ? (int32_t)(apu->acc_r / (int64_t)apu->acc_cycles)
                : inst_r;
            apu->acc_l = 0;
            apu->acc_r = 0;
            apu->acc_cycles = 0;
            apu_emit_filtered_sample(ctx, apu, raw_l, raw_r);
        }
    }
}

void gb_audio_div_reset(void* apu_ptr) {
    if (!apu_ptr) return;
    GBAudio* apu = (GBAudio*)apu_ptr;
    apu->fs_timer = 0;
}

size_t gb_audio_state_size(void) {
    return sizeof(GBAudio);
}

void gb_audio_save_state(const void* apu_ptr, void* out_buf) {
    if (!apu_ptr || !out_buf) return;
    memcpy(out_buf, apu_ptr, sizeof(GBAudio));
}

void gb_audio_load_state(void* apu_ptr, const void* in_buf, int current_hz) {
    if (!apu_ptr || !in_buf) return;
    GBAudio* apu = (GBAudio*)apu_ptr;
    memcpy(apu, in_buf, sizeof(GBAudio));
    if (current_hz > 0) {
        gb_audio_set_sample_rate(apu, current_hz);
    }
}
