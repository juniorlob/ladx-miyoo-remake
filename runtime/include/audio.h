/**
 * @file audio.h
 * @brief GameBoy Audio Processing Unit definitions
 */

#ifndef AUDIO_H
#define AUDIO_H

#include "gbrt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Public Interface
 * ========================================================================== */

/**
 * @brief Create audio subsystem state
 */
void* gb_audio_create(void);

/**
 * @brief Destroy audio subsystem state
 */
void gb_audio_destroy(void* apu);
void gb_audio_set_sample_rate(void* apu, int hz);

/**
 * @brief Reset audio state
 */
void gb_audio_reset(void* apu);

/**
 * @brief Read from audio register
 */
uint8_t gb_audio_read(GBContext* ctx, uint16_t addr);

/**
 * @brief Write to audio register
 */
void gb_audio_write(GBContext* ctx, uint16_t addr, uint8_t value);

/**
 * @brief Step audio subsystem
 */
void gb_audio_step(GBContext* ctx, uint32_t cycles);

/**
 * @brief Reset Frame Sequencer (called on DIV write)
 */
void gb_audio_div_reset(void* apu);

size_t gb_audio_state_size(void);
void   gb_audio_save_state(const void* apu, void* out_buf);
void   gb_audio_load_state(void* apu, const void* in_buf, int current_hz);

/**
 * @brief Get current sample for left/right channels
 * @param apu Audio state
 * @param left Pointer to store left sample
 * @param right Pointer to store right sample
 */
void gb_audio_get_samples(void* apu, int16_t* left, int16_t* right);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_H */
