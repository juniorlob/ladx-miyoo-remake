/**
 * @file rom_loader.h
 * @brief Dynamic Link's Awakening DX ROM loader (.gbc / .gb / .zip via zlib),
 *        header validator, CRC32 calculator, and language/edition detector.
 *
 * Zero copyrighted ROM data is shipped in this project; the user selects
 * their own legally obtained ROM directly on the Miyoo Mini / PC.
 */

#ifndef LADX_ROM_LOADER_H
#define LADX_ROM_LOADER_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     valid_ladx_dx;
    bool     is_dmg_1993;
    uint32_t crc32;
    size_t   rom_size;
    uint8_t  cgb_flag;
    uint8_t  mbc_type;
    uint8_t  mask_version;
    uint8_t  region_code;
    char     header_title[17];
    char     edition_label[64]; /* e.g. "PORTUGUES (PT-BR) DX v1.2" or "USA/EUR (EN) DX v1.2" */
    char     error_msg[96];
} LadxRomInfo;

/**
 * @brief Compute standard IEEE 802.3 CRC32.
 */
uint32_t ladx_crc32(const uint8_t* data, size_t len);

/**
 * @brief Inspect a loaded ROM buffer and populate `info` (validity + language/revision).
 * @param rom_hint_name Optional filename (used as an additional language hint for fan translations).
 */
bool ladx_inspect_rom_buffer(const uint8_t* data, size_t size, const char* rom_hint_name, LadxRomInfo* info);

/**
 * @brief Load a `.gbc`, `.gb`, or `.zip` (extracting the first `.gbc`/`.gb` entry in memory
 *        using zlib raw inflate) and validate it as Link's Awakening DX.
 * @param filepath       Path to `.gbc`, `.gb`, or `.zip` file.
 * @param out_data       Receives `malloc`-allocated ROM buffer on success (caller frees).
 * @param out_size       Receives ROM byte length on success.
 * @param out_info       Optional metadata / error details.
 * @return true if loaded and validated as a playable CGB Link's Awakening DX ROM.
 */
bool ladx_load_rom_file(const char* filepath, uint8_t** out_data, size_t* out_size, LadxRomInfo* out_info);

/**
 * @brief Quick header check on a `.gbc`/`.gb`/`.zip` file for fast directory scanning
 *        without keeping the 1 MB buffer allocated.
 */
bool ladx_probe_rom_file(const char* filepath, LadxRomInfo* out_info);

#ifdef __cplusplus
}
#endif

#endif /* LADX_ROM_LOADER_H */
