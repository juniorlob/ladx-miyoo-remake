/**
 * @file tiny_deflate_png.h
 * @brief Self-contained MIT RFC-1951 DEFLATE / RFC-1950 ZLIB decompressor,
 *        IEEE 802.3 CRC32, and RFC-2083 PNG -> RGBA8888 decoder.
 *
 * Eliminates external libpng / zlib header and shared-library dependencies
 * across Miyoo Mini ARM Linux, Desktop Linux/WSL, Windows, and macOS.
 */

#ifndef TINY_DEFLATE_PNG_H
#define TINY_DEFLATE_PNG_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * IEEE 802.3 CRC32
 * ========================================================================== */

static inline uint32_t tdp_crc32(const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static int inited = 0;
    if (!inited) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        inited = 1;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

/* ============================================================================
 * RFC-1951 Raw DEFLATE + RFC-1950 ZLIB Decompressor
 * ========================================================================== */

typedef struct {
    const uint8_t* src;
    size_t         src_len;
    size_t         pos;
    uint32_t       bitbuf;
    int            bitcnt;
} TdpBits;

static inline bool tdp_ensure_bits(TdpBits* b, int n) {
    while (b->bitcnt < n) {
        if (b->pos >= b->src_len) return false;
        b->bitbuf |= (uint32_t)b->src[b->pos++] << b->bitcnt;
        b->bitcnt += 8;
    }
    return true;
}

static inline uint32_t tdp_read_bits(TdpBits* b, int n) {
    if (n == 0) return 0;
    tdp_ensure_bits(b, n);
    uint32_t v = b->bitbuf & ((1u << n) - 1u);
    b->bitbuf >>= n;
    b->bitcnt -= n;
    return v;
}

typedef struct {
    uint16_t counts[16];
    uint16_t symbols[288];
} TdpHuff;

static bool tdp_build_huff(TdpHuff* h, const uint8_t* lengths, int num_syms) {
    memset(h->counts, 0, sizeof(h->counts));
    for (int i = 0; i < num_syms; i++) {
        if (lengths[i] > 15) return false;
        h->counts[lengths[i]]++;
    }
    if (h->counts[0] == num_syms) return true;

    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h->counts[len];
        if (left < 0) return false;
    }

    uint16_t offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; len++)
        offs[len + 1] = offs[len] + h->counts[len];

    for (int sym = 0; sym < num_syms; sym++) {
        if (lengths[sym] != 0)
            h->symbols[offs[lengths[sym]]++] = (uint16_t)sym;
    }
    return true;
}

static int tdp_decode_sym(TdpBits* b, const TdpHuff* h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        if (!tdp_ensure_bits(b, 1)) return -1;
        code |= (int)(b->bitbuf & 1u);
        b->bitbuf >>= 1;
        b->bitcnt--;
        int count = h->counts[len];
        if (code - count < first)
            return h->symbols[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static inline bool tdp_out_reserve(uint8_t** buf, size_t* cap, size_t need) {
    if (need <= *cap) return true;
    size_t ncap = (*cap == 0) ? 65536 : *cap;
    while (ncap < need) ncap *= 2;
    uint8_t* nb = (uint8_t*)realloc(*buf, ncap);
    if (!nb) return false;
    *buf = nb;
    *cap = ncap;
    return true;
}

static bool tdp_inflate_raw(const uint8_t* src, size_t src_len,
                            uint8_t** out_buf, size_t* out_len, size_t expected_hint) {
    static const uint16_t LEN_BASE[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
        35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t LEN_EXTRA[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
        3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t DIST_BASE[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,
        257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t DIST_EXTRA[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,
        7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static const uint8_t CL_ORDER[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    TdpBits bits = { src, src_len, 0, 0, 0 };
    size_t cap = (expected_hint > 0) ? expected_hint : 65536;
    uint8_t* dst = (uint8_t*)malloc(cap);
    if (!dst) return false;
    size_t dpos = 0;

    int bfinal = 0;
    while (!bfinal) {
        if (!tdp_ensure_bits(&bits, 3)) { free(dst); return false; }
        bfinal = (int)tdp_read_bits(&bits, 1);
        int btype = (int)tdp_read_bits(&bits, 2);

        if (btype == 0) {
            /* Stored uncompressed block */
            bits.bitbuf = 0;
            bits.bitcnt = 0;
            if (bits.pos + 4 > bits.src_len) { free(dst); return false; }
            uint16_t len  = (uint16_t)bits.src[bits.pos] | ((uint16_t)bits.src[bits.pos + 1] << 8);
            uint16_t nlen = (uint16_t)bits.src[bits.pos + 2] | ((uint16_t)bits.src[bits.pos + 3] << 8);
            bits.pos += 4;
            if ((uint16_t)~len != nlen || bits.pos + len > bits.src_len) { free(dst); return false; }
            if (!tdp_out_reserve(&dst, &cap, dpos + len)) { free(dst); return false; }
            memcpy(dst + dpos, bits.src + bits.pos, len);
            bits.pos += len;
            dpos += len;
        } else if (btype == 1 || btype == 2) {
            TdpHuff lit_huff, dist_huff;
            uint8_t lengths[288 + 32];

            if (btype == 1) {
                for (int i = 0; i <= 143; i++)   lengths[i] = 8;
                for (int i = 144; i <= 255; i++) lengths[i] = 9;
                for (int i = 256; i <= 279; i++) lengths[i] = 7;
                for (int i = 280; i <= 287; i++) lengths[i] = 8;
                for (int i = 0; i < 32; i++)     lengths[288 + i] = 5;
                tdp_build_huff(&lit_huff, lengths, 288);
                tdp_build_huff(&dist_huff, lengths + 288, 32);
            } else {
                if (!tdp_ensure_bits(&bits, 14)) { free(dst); return false; }
                int hlit  = (int)tdp_read_bits(&bits, 5) + 257;
                int hdist = (int)tdp_read_bits(&bits, 5) + 1;
                int hclen = (int)tdp_read_bits(&bits, 4) + 4;
                if (hlit > 286 || hdist > 30) { free(dst); return false; }

                uint8_t cl_lens[19];
                memset(cl_lens, 0, sizeof(cl_lens));
                for (int i = 0; i < hclen; i++) {
                    if (!tdp_ensure_bits(&bits, 3)) { free(dst); return false; }
                    cl_lens[CL_ORDER[i]] = (uint8_t)tdp_read_bits(&bits, 3);
                }
                TdpHuff cl_huff;
                if (!tdp_build_huff(&cl_huff, cl_lens, 19)) { free(dst); return false; }

                int total = hlit + hdist;
                int idx = 0;
                while (idx < total) {
                    int sym = tdp_decode_sym(&bits, &cl_huff);
                    if (sym < 0) { free(dst); return false; }
                    if (sym < 16) {
                        lengths[idx++] = (uint8_t)sym;
                    } else {
                        int rep = 0;
                        uint8_t val = 0;
                        if (sym == 16) {
                            if (idx == 0 || !tdp_ensure_bits(&bits, 2)) { free(dst); return false; }
                            val = lengths[idx - 1];
                            rep = (int)tdp_read_bits(&bits, 2) + 3;
                        } else if (sym == 17) {
                            if (!tdp_ensure_bits(&bits, 3)) { free(dst); return false; }
                            rep = (int)tdp_read_bits(&bits, 3) + 3;
                        } else {
                            if (!tdp_ensure_bits(&bits, 7)) { free(dst); return false; }
                            rep = (int)tdp_read_bits(&bits, 7) + 11;
                        }
                        if (idx + rep > total) { free(dst); return false; }
                        while (rep-- > 0) lengths[idx++] = val;
                    }
                }
                if (!tdp_build_huff(&lit_huff, lengths, hlit) ||
                    !tdp_build_huff(&dist_huff, lengths + hlit, hdist)) {
                    free(dst);
                    return false;
                }
            }

            while (true) {
                int sym = tdp_decode_sym(&bits, &lit_huff);
                if (sym < 0) { free(dst); return false; }
                if (sym < 256) {
                    if (!tdp_out_reserve(&dst, &cap, dpos + 1)) { free(dst); return false; }
                    dst[dpos++] = (uint8_t)sym;
                } else if (sym == 256) {
                    break;
                } else {
                    sym -= 257;
                    if (sym >= 29) { free(dst); return false; }
                    if (!tdp_ensure_bits(&bits, LEN_EXTRA[sym])) { free(dst); return false; }
                    size_t copy_len = LEN_BASE[sym] + tdp_read_bits(&bits, LEN_EXTRA[sym]);

                    int dsym = tdp_decode_sym(&bits, &dist_huff);
                    if (dsym < 0 || dsym >= 30) { free(dst); return false; }
                    if (!tdp_ensure_bits(&bits, DIST_EXTRA[dsym])) { free(dst); return false; }
                    size_t dist = DIST_BASE[dsym] + tdp_read_bits(&bits, DIST_EXTRA[dsym]);
                    if (dist == 0 || dist > dpos) { free(dst); return false; }

                    if (!tdp_out_reserve(&dst, &cap, dpos + copy_len)) { free(dst); return false; }
                    for (size_t k = 0; k < copy_len; k++) {
                        dst[dpos] = dst[dpos - dist];
                        dpos++;
                    }
                }
            }
        } else {
            free(dst);
            return false;
        }
    }

    *out_buf = dst;
    *out_len = dpos;
    return true;
}

static bool tdp_inflate_zlib(const uint8_t* src, size_t src_len,
                             uint8_t** out_buf, size_t* out_len, size_t expected_hint) {
    if (!src || src_len < 6) return false;
    uint8_t cmf = src[0], flg = src[1];
    if ((cmf & 0x0Fu) != 8u || (((uint16_t)cmf << 8 | flg) % 31u) != 0u) return false;
    size_t off = (flg & 0x20u) ? 6u : 2u;
    if (off >= src_len) return false;
    return tdp_inflate_raw(src + off, src_len - off, out_buf, out_len, expected_hint);
}

/* ============================================================================
 * RFC-2083 PNG -> 8-bit RGBA Decoder (RGB, RGBA, Gray, Gray+A, Indexed + tRNS)
 * ========================================================================== */

static inline uint32_t tdp_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint8_t tdp_paeth(int a, int b, int c) {
    int p = a + b - c;
    int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    if (pb <= pc) return (uint8_t)b;
    return (uint8_t)c;
}

static bool tdp_decode_png_rgba(const uint8_t* png, size_t png_len,
                                uint8_t** out_rgba, uint32_t* out_w, uint32_t* out_h) {
    static const uint8_t SIG[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (!png || png_len < 33 || memcmp(png, SIG, 8) != 0) return false;

    uint32_t w = 0, h = 0;
    uint8_t bit_depth = 0, color_type = 0, interlace = 0;
    bool have_ihdr = false;

    uint8_t palette[256][4];
    for (int i = 0; i < 256; i++) { palette[i][0] = palette[i][1] = palette[i][2] = 0; palette[i][3] = 255; }
    bool have_trns_key = false;
    uint16_t trns_r = 0, trns_g = 0, trns_b = 0;

    uint8_t* idat = NULL;
    size_t idat_len = 0, idat_cap = 0;

    size_t pos = 8;
    while (pos + 12 <= png_len) {
        uint32_t clen  = tdp_be32(png + pos);
        uint32_t ctype = tdp_be32(png + pos + 4);
        pos += 8;
        if (pos + clen + 4 > png_len) { free(idat); return false; }
        const uint8_t* cdata = png + pos;

        if (ctype == 0x49484452u) { /* IHDR */
            if (clen < 13) { free(idat); return false; }
            w = tdp_be32(cdata);
            h = tdp_be32(cdata + 4);
            bit_depth  = cdata[8];
            color_type = cdata[9];
            interlace  = cdata[12];
            if (w == 0 || h == 0 || w > 4096 || h > 4096 || cdata[10] != 0 || cdata[11] != 0 || interlace != 0) {
                free(idat);
                return false;
            }
            have_ihdr = true;
        } else if (ctype == 0x504C5445u) { /* PLTE */
            uint32_t n = clen / 3;
            if (n > 256) n = 256;
            for (uint32_t i = 0; i < n; i++) {
                palette[i][0] = cdata[i * 3 + 0];
                palette[i][1] = cdata[i * 3 + 1];
                palette[i][2] = cdata[i * 3 + 2];
            }
        } else if (ctype == 0x74524E53u) { /* tRNS */
            if (color_type == 3) {
                uint32_t n = (clen < 256) ? clen : 256;
                for (uint32_t i = 0; i < n; i++) palette[i][3] = cdata[i];
            } else if (color_type == 0 && clen >= 2) {
                have_trns_key = true;
                trns_g = ((uint16_t)cdata[0] << 8) | cdata[1];
            } else if (color_type == 2 && clen >= 6) {
                have_trns_key = true;
                trns_r = ((uint16_t)cdata[0] << 8) | cdata[1];
                trns_g = ((uint16_t)cdata[2] << 8) | cdata[3];
                trns_b = ((uint16_t)cdata[4] << 8) | cdata[5];
            }
        } else if (ctype == 0x49444154u) { /* IDAT */
            if (!tdp_out_reserve(&idat, &idat_cap, idat_len + clen)) { free(idat); return false; }
            memcpy(idat + idat_len, cdata, clen);
            idat_len += clen;
        } else if (ctype == 0x49454E44u) { /* IEND */
            break;
        }
        pos += (size_t)clen + 4;
    }

    if (!have_ihdr || idat_len == 0) { free(idat); return false; }

    int channels = (color_type == 0) ? 1 : (color_type == 2) ? 3 :
                   (color_type == 3) ? 1 : (color_type == 4) ? 2 : (color_type == 6) ? 4 : 0;
    if (channels == 0) { free(idat); return false; }
    int bpp_bits = channels * (int)bit_depth;
    size_t stride = ((size_t)w * (size_t)bpp_bits + 7u) / 8u;
    size_t bpp_bytes = (bpp_bits + 7) / 8;
    size_t raw_expected = (size_t)h * (1u + stride);

    uint8_t* raw = NULL;
    size_t raw_len = 0;
    bool ok = tdp_inflate_zlib(idat, idat_len, &raw, &raw_len, raw_expected);
    free(idat);
    if (!ok || raw_len < raw_expected) { free(raw); return false; }

    uint8_t* rgba = (uint8_t*)malloc((size_t)w * (size_t)h * 4u);
    uint8_t* prev = (uint8_t*)calloc(1, stride);
    uint8_t* curr = (uint8_t*)malloc(stride);
    if (!rgba || !prev || !curr) { free(raw); free(rgba); free(prev); free(curr); return false; }

    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* srow = raw + (size_t)y * (1u + stride);
        uint8_t filt = srow[0];
        const uint8_t* sdata = srow + 1;

        for (size_t i = 0; i < stride; i++) {
            int a = (i >= bpp_bytes) ? curr[i - bpp_bytes] : 0;
            int b = prev[i];
            int c = (i >= bpp_bytes) ? prev[i - bpp_bytes] : 0;
            uint8_t x = sdata[i];
            if      (filt == 0) curr[i] = x;
            else if (filt == 1) curr[i] = (uint8_t)(x + a);
            else if (filt == 2) curr[i] = (uint8_t)(x + b);
            else if (filt == 3) curr[i] = (uint8_t)(x + ((a + b) >> 1));
            else if (filt == 4) curr[i] = (uint8_t)(x + tdp_paeth(a, b, c));
            else { free(raw); free(rgba); free(prev); free(curr); return false; }
        }

        uint8_t* d = rgba + (size_t)y * (size_t)w * 4u;
        for (uint32_t x = 0; x < w; x++) {
            uint8_t r = 0, g = 0, b = 0, a = 255;
            if (color_type == 6 && bit_depth == 8) {
                r = curr[x * 4 + 0]; g = curr[x * 4 + 1]; b = curr[x * 4 + 2]; a = curr[x * 4 + 3];
            } else if (color_type == 2 && bit_depth == 8) {
                r = curr[x * 3 + 0]; g = curr[x * 3 + 1]; b = curr[x * 3 + 2];
                if (have_trns_key && r == trns_r && g == trns_g && b == trns_b) a = 0;
            } else if (color_type == 3 && bit_depth <= 8) {
                int spb = 8 / bit_depth;
                int shift = (spb - 1 - ((int)x % spb)) * bit_depth;
                uint8_t idx = (curr[x / spb] >> shift) & ((1u << bit_depth) - 1u);
                r = palette[idx][0]; g = palette[idx][1]; b = palette[idx][2]; a = palette[idx][3];
            } else if (color_type == 0 && bit_depth <= 8) {
                int spb = 8 / bit_depth;
                int shift = (spb - 1 - ((int)x % spb)) * bit_depth;
                uint8_t v = (curr[x / spb] >> shift) & ((1u << bit_depth) - 1u);
                uint8_t g8 = (uint8_t)((v * 255u) / ((1u << bit_depth) - 1u));
                r = g = b = g8;
                if (have_trns_key && v == trns_g) a = 0;
            } else if (color_type == 4 && bit_depth == 8) {
                r = g = b = curr[x * 2 + 0]; a = curr[x * 2 + 1];
            } else if (bit_depth == 16) {
                if (color_type == 6)      { r = curr[x * 8]; g = curr[x * 8 + 2]; b = curr[x * 8 + 4]; a = curr[x * 8 + 6]; }
                else if (color_type == 2) { r = curr[x * 6]; g = curr[x * 6 + 2]; b = curr[x * 6 + 4]; }
                else if (color_type == 4) { r = g = b = curr[x * 4]; a = curr[x * 4 + 2]; }
                else                      { r = g = b = curr[x * 2]; }
            }
            d[x * 4 + 0] = r;
            d[x * 4 + 1] = g;
            d[x * 4 + 2] = b;
            d[x * 4 + 3] = a;
        }
        memcpy(prev, curr, stride);
    }

    free(raw);
    free(prev);
    free(curr);
    *out_rgba = rgba;
    *out_w = w;
    *out_h = h;
    return true;
}

#endif /* TINY_DEFLATE_PNG_H */
