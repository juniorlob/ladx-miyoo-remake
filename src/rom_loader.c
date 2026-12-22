/**
 * @file rom_loader.c
 * @brief Dynamic Link's Awakening DX ROM loader (.gbc / .gb / .zip via zlib),
 *        header validator, CRC32 calculator, and language/edition detector.
 */

#include "rom_loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "tiny_deflate_png.h"

/* Official Nintendo boot logo at 0x0104..0x0133 (48 bytes) */
static const uint8_t NINTENDO_LOGO[48] = {
    0xCE,0xED,0x66,0x66,0xCC,0x0D,0x00,0x0B,0x03,0x73,0x00,0x83,0x00,0x0C,0x00,0x0D,
    0x00,0x08,0x11,0x1F,0x88,0x89,0x00,0x0E,0xDC,0xCC,0x6E,0xE6,0xDD,0xDD,0xD9,0x99,
    0xBB,0xBB,0x67,0x63,0x6E,0x0E,0xEC,0xCC,0xDD,0xDC,0x99,0x9F,0xBB,0xB9,0x33,0x3E
};

uint32_t ladx_crc32(const uint8_t* data, size_t len) {
    return tdp_crc32(data, len);
}

static bool buf_contains_ci(const uint8_t* hay, size_t hay_len, const char* needle) {
    size_t nl = strlen(needle);
    if (nl == 0 || hay_len < nl) return false;
    unsigned char first_lo = (unsigned char)tolower((unsigned char)needle[0]);
    unsigned char first_hi = (unsigned char)toupper((unsigned char)needle[0]);
    size_t limit = hay_len - nl;
    for (size_t i = 0; i <= limit; i++) {
        uint8_t c = hay[i];
        if (c != first_lo && c != first_hi) continue;
        bool match = true;
        for (size_t j = 1; j < nl; j++) {
            if (tolower((unsigned char)hay[i + j]) != tolower((unsigned char)needle[j])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

static int count_vocab_hits(const uint8_t* rom, size_t size, const char* const* words, int nwords) {
    int hits = 0;
    for (int i = 0; i < nwords; i++) {
        if (buf_contains_ci(rom, size, words[i])) hits++;
    }
    return hits;
}

static void detect_ladx_edition(const uint8_t* rom, size_t size, uint32_t crc,
                                const char* hint_name, char* out_label, size_t out_sz) {
    /* 1. Exact No-Intro CRC32 database for official releases */
    static const struct { uint32_t crc; const char* label; } known[] = {
        { 0x06887A34u, "USA/EUR (ENGLISH) DX v1.0" },
        { 0x7351DAA3u, "USA/EUR (ENGLISH) DX v1.1" },
        { 0x9ACE70F4u, "USA/EUR (ENGLISH) DX v1.2" },
        { 0x3FD0D14Au, "FRANCE (FRANCAIS) DX v1.0" },
        { 0x72FB2178u, "FRANCE (FRANCAIS) DX v1.1" },
        { 0x2277B8E8u, "GERMANY (DEUTSCH) DX v1.0" },
        { 0xAD7BD37Au, "GERMANY (DEUTSCH) DX v1.1" },
        { 0x00025C7Cu, "JAPAN (NIHONGO) DX v1.0"   },
        { 0xA9F2386Au, "JAPAN (NIHONGO) DX v1.1"   },
        { 0xB8CC3873u, "JAPAN (NIHONGO) DX v1.2"   },
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (known[i].crc == crc) {
            snprintf(out_label, out_sz, "%s", known[i].label);
            return;
        }
    }

    uint8_t region = rom[0x014A];
    uint8_t rev    = rom[0x014C];

    /* 2. Scan ROM dialog banks for language-specific vocabulary (catches PT-BR, ES, IT, FR, DE fan translations!) */
    static const char* const pt_words[] = {
        "espada", "escudo", "coruja", "pesadelo", "koholint", "voce ", " voce", "salvar", "inventario", "masmorra"
    };
    static const char* const es_words[] = {
        "escudo", "espada", "pesadilla", "mazmorra", "guardar", "puedes", "isla "
    };
    static const char* const fr_words[] = {
        "bouclier", "cauchemar", "hibou", "sauvegarder", "aventure", "coffre"
    };
    static const char* const de_words[] = {
        "schwert", "schild", "alptraum", "eule", "speichern", "insel"
    };
    static const char* const it_words[] = {
        "scudo", "incubo", "gufo", "salvare", "isola ", "spada"
    };
    static const char* const en_words[] = {
        "shield", "sword", "nightmare", "koholint", "dungeon", "island"
    };

    int pt = count_vocab_hits(rom, size, pt_words, 10);
    int es = count_vocab_hits(rom, size, es_words, 7);
    int fr = count_vocab_hits(rom, size, fr_words, 6);
    int de = count_vocab_hits(rom, size, de_words, 6);
    int it = count_vocab_hits(rom, size, it_words, 6);
    int en = count_vocab_hits(rom, size, en_words, 6);

    if (hint_name && *hint_name) {
        size_t hl = strlen(hint_name);
        const uint8_t* hb = (const uint8_t*)hint_name;
        if (buf_contains_ci(hb, hl, "pt-br") || buf_contains_ci(hb, hl, "ptbr") ||
            buf_contains_ci(hb, hl, "portugues") || buf_contains_ci(hb, hl, "(pt)") ||
            buf_contains_ci(hb, hl, "[pt"))
            pt += 4;
        if (buf_contains_ci(hb, hl, "spanish") || buf_contains_ci(hb, hl, "espanol") || buf_contains_ci(hb, hl, "(es)"))
            es += 3;
        if (buf_contains_ci(hb, hl, "french") || buf_contains_ci(hb, hl, "francais") || buf_contains_ci(hb, hl, "(fr)") || buf_contains_ci(hb, hl, "(france)"))
            fr += 3;
        if (buf_contains_ci(hb, hl, "german") || buf_contains_ci(hb, hl, "deutsch") || buf_contains_ci(hb, hl, "(de)") || buf_contains_ci(hb, hl, "(germany)"))
            de += 3;
        if (buf_contains_ci(hb, hl, "italian") || buf_contains_ci(hb, hl, "(it)"))
            it += 3;
        if (buf_contains_ci(hb, hl, "japan") || buf_contains_ci(hb, hl, "(jp)") || buf_contains_ci(hb, hl, "(j)"))
            region = 0x00;
    }

    const char* lang = NULL;
    int best = 2; /* minimum threshold for non-EN match */
    if (pt > best && pt >= es) { lang = "PORTUGUES (PT-BR)"; best = pt; }
    if (es > best && es > pt)  { lang = "ESPANOL (ES)";      best = es; }
    if (fr > best)             { lang = "FRANCAIS (FR)";     best = fr; }
    if (de > best)             { lang = "DEUTSCH (DE)";      best = de; }
    if (it > best)             { lang = "ITALIANO (IT)";     best = it; }

    if (!lang) {
        if (region == 0x00 && en < 3) lang = "JAPAN (JP)";
        else if (en >= 2)             lang = "ENGLISH (EN)";
        else                          lang = (region == 0x00) ? "JAPAN (JP)" : "CUSTOM / TRADUCAO";
    }

    snprintf(out_label, out_sz, "%s DX v1.%u [%08X]", lang, (unsigned)(rev & 0x0F), crc);
}

bool ladx_inspect_rom_buffer(const uint8_t* data, size_t size, const char* rom_hint_name, LadxRomInfo* info) {
    LadxRomInfo local;
    memset(&local, 0, sizeof(local));
    if (!info) info = &local;
    else memset(info, 0, sizeof(*info));

    if (!data || size < 0x80000) {
        snprintf(info->error_msg, sizeof(info->error_msg), "ARQUIVO MUITO PEQUENO (%zu KB)", size / 1024);
        return false;
    }
    if (size > 0x400000) {
        snprintf(info->error_msg, sizeof(info->error_msg), "ARQUIVO MUITO GRANDE (>4 MB)");
        return false;
    }

    info->rom_size     = size;
    info->cgb_flag     = data[0x0143];
    info->mbc_type     = data[0x0147];
    info->region_code  = data[0x014A];
    info->mask_version = data[0x014C];
    info->crc32        = ladx_crc32(data, size);

    for (int i = 0; i < 15; i++) {
        uint8_t c = data[0x0134 + i];
        if (c == 0 || (i == 15 && (c & 0x80))) break;
        info->header_title[i] = (c >= 32 && c <= 126) ? (char)c : '?';
    }

    bool logo_ok  = (memcmp(data + 0x0104, NINTENDO_LOGO, 48) == 0);
    bool title_ok = (strncasecmp(info->header_title, "ZELDA", 5) == 0);

    if (!logo_ok && !title_ok) {
        snprintf(info->error_msg, sizeof(info->error_msg), "NAO E UMA ROM DE GAME BOY VALIDA");
        return false;
    }

    /* Check if user selected another Zelda GBC title (Oracle of Ages / Seasons = "ZELDA NAYRU" / "ZELDA DIN") */
    if (strncasecmp(info->header_title, "ZELDA NAYRU", 11) == 0 ||
        strncasecmp(info->header_title, "ZELDA DIN", 9) == 0) {
        snprintf(info->error_msg, sizeof(info->error_msg), "ESSA ROM E ORACLE OF AGES/SEASONS (USE LADX)");
        return false;
    }

    if (!title_ok) {
        /* Double-check if a fan-hack changed 0x134 title: look for LADX signature (MBC5 0x1B + 1MB + Koholint/SRAM code) */
        if (!(size == 1048576 && info->mbc_type == 0x1B && (info->cgb_flag & 0x80))) {
            snprintf(info->error_msg, sizeof(info->error_msg), "TITULO '%s' NAO E LINK'S AWAKENING DX",
                     info->header_title[0] ? info->header_title : "?");
            return false;
        }
    }

    /* Distinguish 1993 monochrome Link's Awakening (512 KB, no CGB flag) from 1998 Link's Awakening DX (1 MB, CGB 0x80) */
    if (!(info->cgb_flag & 0x80) || size < 1048576) {
        info->is_dmg_1993 = true;
        snprintf(info->error_msg, sizeof(info->error_msg), "VERSAO PB 1993 DETECTADA! USE A ROM DX (.GBC)");
        return false;
    }

    info->valid_ladx_dx = true;
    detect_ladx_edition(data, size, info->crc32, rom_hint_name, info->edition_label, sizeof(info->edition_label));
    return true;
}

/* ============================================================================
 * Minimal In-Memory ZIP Extractor (uses zlib raw inflate - zero external tools)
 * ========================================================================== */

static uint16_t rd_le16(const uint8_t* p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool extract_rom_from_zip_bytes(const uint8_t* zbuf, size_t zlen,
                                       uint8_t** out_rom, size_t* out_rom_sz,
                                       char* out_entry_name, size_t entry_name_sz,
                                       char* err_buf, size_t err_sz) {
    /* Locate End of Central Directory (EOCD: PK\x05\x06) near end of file */
    size_t search_min = (zlen > 65557) ? (zlen - 65557) : 0;
    size_t eocd_pos = (size_t)-1;
    for (size_t p = zlen - 22; p >= search_min; p--) {
        if (zbuf[p] == 0x50 && zbuf[p + 1] == 0x4B && zbuf[p + 2] == 0x05 && zbuf[p + 3] == 0x06) {
            eocd_pos = p;
            break;
        }
        if (p == 0) break;
    }
    if (eocd_pos == (size_t)-1) {
        snprintf(err_buf, err_sz, "ARQUIVO .ZIP CORROMPIDO (SEM EOCD)");
        return false;
    }

    uint16_t num_entries = rd_le16(zbuf + eocd_pos + 10);
    uint32_t cd_offset   = rd_le32(zbuf + eocd_pos + 16);
    if ((size_t)cd_offset >= zlen) {
        snprintf(err_buf, err_sz, "DIRETORIO CENTRAL DO .ZIP INVALIDO");
        return false;
    }

    /* Find best candidate entry (.gbc preferred over .gb, or 1MB file) */
    size_t pos = cd_offset;
    int best_score = -1;
    uint32_t best_lh_off = 0, best_comp_sz = 0, best_uncomp_sz = 0;
    uint16_t best_method = 0;
    char best_name[256] = "";

    for (uint16_t i = 0; i < num_entries && pos + 46 <= zlen; i++) {
        if (rd_le32(zbuf + pos) != 0x02014B50u) break; /* PK\x01\x02 */
        uint16_t method    = rd_le16(zbuf + pos + 10);
        uint32_t comp_sz   = rd_le32(zbuf + pos + 20);
        uint32_t uncomp_sz = rd_le32(zbuf + pos + 24);
        uint16_t fn_len    = rd_le16(zbuf + pos + 28);
        uint16_t ex_len    = rd_le16(zbuf + pos + 30);
        uint16_t cm_len    = rd_le16(zbuf + pos + 32);
        uint32_t lh_off    = rd_le32(zbuf + pos + 42);

        if (pos + 46 + fn_len > zlen) break;
        char fname[256];
        size_t copy_n = (fn_len < sizeof(fname) - 1) ? fn_len : (sizeof(fname) - 1);
        memcpy(fname, zbuf + pos + 46, copy_n);
        fname[copy_n] = '\0';

        pos += 46 + (size_t)fn_len + (size_t)ex_len + (size_t)cm_len;

        if (uncomp_sz < 0x80000 || uncomp_sz > 0x400000) continue;
        if (method != 0 && method != 8) continue; /* Stored (0) or Deflate (8) */

        int score = 0;
        size_t fl = strlen(fname);
        if (fl >= 4 && strcasecmp(fname + fl - 4, ".gbc") == 0) score += 100;
        else if (fl >= 3 && strcasecmp(fname + fl - 3, ".gb") == 0) score += 60;
        else if (fl >= 4 && strcasecmp(fname + fl - 4, ".bin") == 0) score += 20;
        if (uncomp_sz == 1048576) score += 50;

        if (score > best_score) {
            best_score     = score;
            best_lh_off    = lh_off;
            best_comp_sz   = comp_sz;
            best_uncomp_sz = uncomp_sz;
            best_method    = method;
            snprintf(best_name, sizeof(best_name), "%s", fname);
        }
    }

    if (best_score < 0) {
        snprintf(err_buf, err_sz, "NENHUMA ROM .GBC (1MB) DENTRO DO .ZIP");
        return false;
    }

    if ((size_t)best_lh_off + 30 > zlen || rd_le32(zbuf + best_lh_off) != 0x04034B50u) {
        snprintf(err_buf, err_sz, "CABECALHO LOCAL DO .ZIP INVALIDO");
        return false;
    }
    uint16_t l_fn = rd_le16(zbuf + best_lh_off + 26);
    uint16_t l_ex = rd_le16(zbuf + best_lh_off + 28);
    size_t data_off = (size_t)best_lh_off + 30 + (size_t)l_fn + (size_t)l_ex;
    if (data_off + (size_t)best_comp_sz > zlen) {
        snprintf(err_buf, err_sz, "DADOS TRUNCADOS DENTRO DO .ZIP");
        return false;
    }

    if (best_method == 0) {
        if (best_comp_sz != best_uncomp_sz) {
            snprintf(err_buf, err_sz, "TAMANHO INVALIDO NO .ZIP");
            return false;
        }
        uint8_t* dst = (uint8_t*)malloc(best_uncomp_sz);
        if (!dst) {
            snprintf(err_buf, err_sz, "SEM MEMORIA PARA DESCOMPACTAR ROM");
            return false;
        }
        memcpy(dst, zbuf + data_off, best_uncomp_sz);
        *out_rom    = dst;
        *out_rom_sz = best_uncomp_sz;
    } else {
        uint8_t* dst = NULL;
        size_t   dlen = 0;
        if (!tdp_inflate_raw(zbuf + data_off, best_comp_sz, &dst, &dlen, best_uncomp_sz) ||
            dlen != best_uncomp_sz) {
            free(dst);
            snprintf(err_buf, err_sz, "FALHA AO DESCOMPACTAR .ZIP (DEFLATE)");
            return false;
        }
        *out_rom    = dst;
        *out_rom_sz = dlen;
    }

    if (out_entry_name && entry_name_sz > 0)
        snprintf(out_entry_name, entry_name_sz, "%s", best_name);
    return true;
}

bool ladx_load_rom_file(const char* filepath, uint8_t** out_data, size_t* out_size, LadxRomInfo* out_info) {
    if (out_data) *out_data = NULL;
    if (out_size) *out_size = 0;

    LadxRomInfo local_info;
    LadxRomInfo* info = out_info ? out_info : &local_info;
    memset(info, 0, sizeof(*info));

    if (!filepath || !*filepath) {
        snprintf(info->error_msg, sizeof(info->error_msg), "CAMINHO DE ROM VAZIO");
        return false;
    }

    FILE* f = fopen(filepath, "rb");
    if (!f) {
        snprintf(info->error_msg, sizeof(info->error_msg), "NAO FOI POSSIVEL ABRIR O ARQUIVO");
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long fsz = ftell(f);
    if (fsz < 22 || fsz > (16 * 1024 * 1024)) {
        fclose(f);
        snprintf(info->error_msg, sizeof(info->error_msg), "TAMANHO DE ARQUIVO INVALIDO");
        return false;
    }
    rewind(f);

    uint8_t* raw = (uint8_t*)malloc((size_t)fsz);
    if (!raw) {
        fclose(f);
        snprintf(info->error_msg, sizeof(info->error_msg), "MEMORIA INSUFICIENTE");
        return false;
    }
    size_t nread = fread(raw, 1, (size_t)fsz, f);
    fclose(f);
    if (nread != (size_t)fsz) {
        free(raw);
        snprintf(info->error_msg, sizeof(info->error_msg), "ERRO DE LEITURA NO SD CARD");
        return false;
    }

    uint8_t* rom_buf = NULL;
    size_t   rom_sz  = 0;
    char     hint_name[512];
    snprintf(hint_name, sizeof(hint_name), "%s", filepath);

    /* Detect PK\x03\x04 ZIP archive signature */
    if (nread >= 22 && raw[0] == 0x50 && raw[1] == 0x4B && raw[2] == 0x03 && raw[3] == 0x04) {
        char entry_name[256] = "";
        bool zok = extract_rom_from_zip_bytes(raw, nread, &rom_buf, &rom_sz,
                                              entry_name, sizeof(entry_name),
                                              info->error_msg, sizeof(info->error_msg));
        free(raw);
        if (!zok) return false;
        if (entry_name[0]) {
            snprintf(hint_name, sizeof(hint_name), "%s/%s", filepath, entry_name);
        }
    } else {
        rom_buf = raw;
        rom_sz  = nread;
    }

    if (!ladx_inspect_rom_buffer(rom_buf, rom_sz, hint_name, info)) {
        free(rom_buf);
        return false;
    }

    if (out_data && out_size) {
        *out_data = rom_buf;
        *out_size = rom_sz;
    } else {
        free(rom_buf);
    }
    return true;
}

bool ladx_probe_rom_file(const char* filepath, LadxRomInfo* out_info) {
    return ladx_load_rom_file(filepath, NULL, NULL, out_info);
}
