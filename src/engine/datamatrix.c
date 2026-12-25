#include "engine/datamatrix.h"

#include <string.h>

enum {
    DM_MAX_DATA_CW = 62,
    DM_MAX_EC_CW = 36,
    DM_MAX_TOTAL_CW = DM_MAX_DATA_CW + DM_MAX_EC_CW,
    DM_MAX_MAP = 28,
};

typedef struct dm_spec {
    uint8_t rows;
    uint8_t cols;
    uint8_t reg_rows;
    uint8_t reg_cols;
    uint8_t data_cw;
    uint8_t ec_cw;
} dm_spec;

static const dm_spec dm_specs[] = {
    {.rows = 10, .cols = 10, .reg_rows = 1, .reg_cols = 1, .data_cw = 3, .ec_cw = 5},
    {.rows = 12, .cols = 12, .reg_rows = 1, .reg_cols = 1, .data_cw = 5, .ec_cw = 7},
    {.rows = 14, .cols = 14, .reg_rows = 1, .reg_cols = 1, .data_cw = 8, .ec_cw = 10},
    {.rows = 16, .cols = 16, .reg_rows = 1, .reg_cols = 1, .data_cw = 12, .ec_cw = 12},
    {.rows = 18, .cols = 18, .reg_rows = 1, .reg_cols = 1, .data_cw = 18, .ec_cw = 14},
    {.rows = 20, .cols = 20, .reg_rows = 1, .reg_cols = 1, .data_cw = 22, .ec_cw = 18},
    {.rows = 22, .cols = 22, .reg_rows = 1, .reg_cols = 1, .data_cw = 30, .ec_cw = 20},
    {.rows = 24, .cols = 24, .reg_rows = 1, .reg_cols = 1, .data_cw = 36, .ec_cw = 24},
    {.rows = 26, .cols = 26, .reg_rows = 1, .reg_cols = 1, .data_cw = 44, .ec_cw = 28},
    {.rows = 32, .cols = 32, .reg_rows = 2, .reg_cols = 2, .data_cw = 62, .ec_cw = 36},
};

typedef struct gf256 {
    uint8_t exp_tbl[512];
    uint8_t log_tbl[256];
} gf256;

static void gf256_init(gf256 *gf) {
    memset(gf, 0, sizeof *gf);
    uint32_t x = 1;
    for (uint32_t i = 0; i < 255; ++i) {
        gf->exp_tbl[i] = (uint8_t)x;
        gf->exp_tbl[i + 255] = (uint8_t)x;
        gf->log_tbl[x] = (uint8_t)i;
        x <<= 1;
        if ((x & 0x100U) != 0) {
            x ^= 301U;
        }
    }
    gf->exp_tbl[510] = gf->exp_tbl[0];
    gf->exp_tbl[511] = gf->exp_tbl[1];
}

static uint8_t gf256_mul(const gf256 *gf, uint8_t a, uint8_t b) {
    if (a == 0 || b == 0) {
        return 0;
    }
    return gf->exp_tbl[(uint32_t)gf->log_tbl[a] + (uint32_t)gf->log_tbl[b]];
}

static void rs_compute(const uint8_t *data, size_t data_len, uint8_t *ec, size_t ec_len) {
    gf256 gf;
    gf256_init(&gf);

    uint8_t gen[DM_MAX_EC_CW + 1];
    memset(gen, 0, sizeof gen);
    gen[0] = 1;
    for (size_t i = 1; i <= ec_len; ++i) {
        uint8_t root = gf.exp_tbl[i];
        gen[i] = gf256_mul(&gf, gen[i - 1], root);
        for (size_t j = i - 1; j > 0; --j) {
            gen[j] = (uint8_t)(gen[j] ^ gf256_mul(&gf, gen[j - 1], root));
        }
    }

    memset(ec, 0, ec_len);
    for (size_t i = 0; i < data_len; ++i) {
        uint8_t factor = (uint8_t)(data[i] ^ ec[0]);
        for (size_t j = 0; j + 1 < ec_len; ++j) {
            ec[j] = (uint8_t)(ec[j + 1] ^ gf256_mul(&gf, gen[j + 1], factor));
        }
        ec[ec_len - 1] = gf256_mul(&gf, gen[ec_len], factor);
    }
}

static uint8_t pad_byte(size_t one_based_pos) {
    uint32_t r = ((149U * (uint32_t)one_based_pos) % 253U) + 1U;
    uint32_t v = 129U + r;
    return (uint8_t)(v <= 254U ? v : v - 254U);
}

static bool is_ascii_digit(uint8_t c) {
    return c >= '0' && c <= '9';
}

static bool ascii_encode(const char *data, size_t len, uint8_t *cw, size_t capacity, size_t *out_len) {
    size_t n = 0;
    size_t i = 0;
    while (i < len) {
        uint8_t c = (uint8_t)data[i];
        if (i + 1 < len && is_ascii_digit(c) && is_ascii_digit((uint8_t)data[i + 1])) {
            if (n >= capacity) {
                return false;
            }
            uint8_t pair = (uint8_t)((c - '0') * 10 + ((uint8_t)data[i + 1] - '0'));
            cw[n++] = (uint8_t)(130U + pair);
            i += 2;
        } else if (c <= 127U) {
            if (n >= capacity) {
                return false;
            }
            cw[n++] = (uint8_t)(c + 1U);
            i += 1;
        } else {
            if (n + 2 > capacity) {
                return false;
            }
            cw[n++] = 235U;
            cw[n++] = (uint8_t)(c - 128U + 1U);
            i += 1;
        }
    }
    *out_len = n;
    return true;
}

static bool ascii_decode(const uint8_t *cw, size_t data_cw, char *out, size_t capacity, size_t *out_len) {
    size_t pos = 0;
    size_t i = 0;
    while (i < data_cw) {
        uint8_t v = cw[i++];
        if (v == 129U) {
            for (size_t p = i; p < data_cw; ++p) {
                if (cw[p] != pad_byte(p + 1)) {
                    return false;
                }
            }
            break;
        }
        if (v >= 1U && v <= 128U) {
            if (pos + 1 >= capacity) {
                return false;
            }
            out[pos++] = (char)(v - 1U);
        } else if (v >= 130U && v <= 229U) {
            if (pos + 2 >= capacity) {
                return false;
            }
            uint8_t pair = (uint8_t)(v - 130U);
            out[pos++] = (char)('0' + pair / 10U);
            out[pos++] = (char)('0' + pair % 10U);
        } else if (v == 235U) {
            if (i >= data_cw || cw[i] < 1U || cw[i] > 128U || pos + 1 >= capacity) {
                return false;
            }
            out[pos++] = (char)(cw[i++] - 1U + 128U);
        } else {
            return false;
        }
    }
    if (pos >= capacity) {
        return false;
    }
    out[pos] = '\0';
    *out_len = pos;
    return true;
}

typedef struct place_ctx {
    int nrow;
    int ncol;
    uint8_t *bits;
    uint8_t *seen;
    bool reading;
} place_ctx;

static void touch_bit(place_ctx *ctx, int r, int c, uint8_t *byte, int bit_shift) {
    if (r < 0) {
        r += ctx->nrow;
        c += 4 - ((ctx->nrow + 4) % 8);
    }
    if (c < 0) {
        c += ctx->ncol;
        r += 4 - ((ctx->ncol + 4) % 8);
    }
    if (r < 0 || r >= ctx->nrow || c < 0 || c >= ctx->ncol) {
        return;
    }
    size_t idx = (size_t)r * (size_t)ctx->ncol + (size_t)c;
    ctx->seen[idx] = 1;
    if (ctx->reading) {
        *byte |= (uint8_t)((ctx->bits[idx] & 1U) << (unsigned)bit_shift);
    } else {
        ctx->bits[idx] = (uint8_t)(((unsigned)*byte >> (unsigned)bit_shift) & 1U);
    }
}

static void touch_utah(place_ctx *ctx, int r, int c, uint8_t *byte) {
    if (ctx->reading) {
        *byte = 0;
    }
    touch_bit(ctx, r - 2, c - 2, byte, 7);
    touch_bit(ctx, r - 2, c - 1, byte, 6);
    touch_bit(ctx, r - 1, c - 2, byte, 5);
    touch_bit(ctx, r - 1, c - 1, byte, 4);
    touch_bit(ctx, r - 1, c, byte, 3);
    touch_bit(ctx, r, c - 2, byte, 2);
    touch_bit(ctx, r, c - 1, byte, 1);
    touch_bit(ctx, r, c, byte, 0);
}

static void touch_corner(place_ctx *ctx, int kind, uint8_t *byte) {
    int nr = ctx->nrow;
    int nc = ctx->ncol;
    if (ctx->reading) {
        *byte = 0;
    }
    if (kind == 1) {
        touch_bit(ctx, nr - 1, 0, byte, 7);
        touch_bit(ctx, nr - 1, 1, byte, 6);
        touch_bit(ctx, nr - 1, 2, byte, 5);
        touch_bit(ctx, 0, nc - 2, byte, 4);
        touch_bit(ctx, 0, nc - 1, byte, 3);
        touch_bit(ctx, 1, nc - 1, byte, 2);
        touch_bit(ctx, 2, nc - 1, byte, 1);
        touch_bit(ctx, 3, nc - 1, byte, 0);
    } else if (kind == 2) {
        touch_bit(ctx, nr - 3, 0, byte, 7);
        touch_bit(ctx, nr - 2, 0, byte, 6);
        touch_bit(ctx, nr - 1, 0, byte, 5);
        touch_bit(ctx, 0, nc - 4, byte, 4);
        touch_bit(ctx, 0, nc - 3, byte, 3);
        touch_bit(ctx, 0, nc - 2, byte, 2);
        touch_bit(ctx, 0, nc - 1, byte, 1);
        touch_bit(ctx, 1, nc - 1, byte, 0);
    } else if (kind == 3) {
        touch_bit(ctx, nr - 3, 0, byte, 7);
        touch_bit(ctx, nr - 2, 0, byte, 6);
        touch_bit(ctx, nr - 1, 0, byte, 5);
        touch_bit(ctx, 0, nc - 2, byte, 4);
        touch_bit(ctx, 0, nc - 1, byte, 3);
        touch_bit(ctx, 1, nc - 1, byte, 2);
        touch_bit(ctx, 2, nc - 1, byte, 1);
        touch_bit(ctx, 3, nc - 1, byte, 0);
    } else {
        touch_bit(ctx, nr - 1, 0, byte, 7);
        touch_bit(ctx, nr - 1, nc - 1, byte, 6);
        touch_bit(ctx, 0, nc - 3, byte, 5);
        touch_bit(ctx, 0, nc - 2, byte, 4);
        touch_bit(ctx, 0, nc - 1, byte, 3);
        touch_bit(ctx, 1, nc - 3, byte, 2);
        touch_bit(ctx, 1, nc - 2, byte, 1);
        touch_bit(ctx, 1, nc - 1, byte, 0);
    }
}

/* ISO/IEC 16022 Annex F placement sweep; returns false if fixed corner bits fail on read. */
static bool map_codewords(int nrow, int ncol, uint8_t *bits, uint8_t *cw, size_t cw_count, bool reading) {
    if (nrow < 8 || ncol < 8 || nrow > DM_MAX_MAP || ncol > DM_MAX_MAP) {
        return false;
    }
    uint8_t seen[DM_MAX_MAP * DM_MAX_MAP];
    memset(seen, 0, sizeof seen);
    if (!reading) {
        memset(bits, 0, (size_t)nrow * (size_t)ncol);
    }

    place_ctx ctx = {.nrow = nrow, .ncol = ncol, .bits = bits, .seen = seen, .reading = reading};
    size_t idx = 0;
    int r = 4;
    int c = 0;

    do {
        if (r == nrow && c == 0 && idx < cw_count) {
            touch_corner(&ctx, 1, &cw[idx++]);
        }
        if (r == nrow - 2 && c == 0 && (ncol % 4) != 0 && idx < cw_count) {
            touch_corner(&ctx, 2, &cw[idx++]);
        }
        if (r == nrow - 2 && c == 0 && (ncol % 8) == 4 && idx < cw_count) {
            touch_corner(&ctx, 3, &cw[idx++]);
        }
        if (r == nrow + 4 && c == 2 && (ncol % 8) == 0 && idx < cw_count) {
            touch_corner(&ctx, 4, &cw[idx++]);
        }
        do {
            if (r < nrow && c >= 0 && seen[(size_t)r * (size_t)ncol + (size_t)c] == 0 && idx < cw_count) {
                touch_utah(&ctx, r, c, &cw[idx++]);
            }
            r -= 2;
            c += 2;
        } while (r >= 0 && c < ncol);
        r += 1;
        c += 3;

        do {
            if (r >= 0 && c < ncol && seen[(size_t)r * (size_t)ncol + (size_t)c] == 0 && idx < cw_count) {
                touch_utah(&ctx, r, c, &cw[idx++]);
            }
            r += 2;
            c -= 2;
        } while (r < nrow && c >= 0);
        r += 3;
        c += 1;
    } while (r < nrow || c < ncol);

    if (idx != cw_count) {
        return false;
    }

    size_t br = (size_t)(nrow - 1) * (size_t)ncol + (size_t)(ncol - 1);
    if (seen[br] == 0) {
        size_t p00 = (size_t)(nrow - 2) * (size_t)ncol + (size_t)(ncol - 2);
        size_t p01 = p00 + 1;
        size_t p10 = br - 1;
        if (reading) {
            if (bits[p00] != 1 || bits[p01] != 0 || bits[p10] != 0 || bits[br] != 1) {
                return false;
            }
        } else {
            bits[p00] = 1;
            bits[p01] = 0;
            bits[p10] = 0;
            bits[br] = 1;
        }
    }
    return true;
}

static bool is_finder_expected(uint8_t lr, uint8_t lc, uint8_t reg_h, uint8_t reg_w, uint8_t *out_val) {
    if (lc == 0 || lr == reg_h - 1U) {
        *out_val = 1;
        return true;
    }
    if (lr == 0) {
        *out_val = (uint8_t)((lc & 1U) == 0 ? 1 : 0);
        return true;
    }
    if (lc == reg_w - 1U) {
        *out_val = (uint8_t)((lr & 1U) == 1 ? 1 : 0);
        return true;
    }
    return false;
}

static const dm_spec *find_spec_for_size(uint8_t rows, uint8_t cols) {
    for (size_t i = 0; i < sizeof dm_specs / sizeof dm_specs[0]; ++i) {
        if (dm_specs[i].rows == rows && dm_specs[i].cols == cols) {
            return &dm_specs[i];
        }
    }
    return NULL;
}

bool rot_dm_encode(const char *data, size_t len, rot_dm_symbol *out) {
    if ((data == NULL && len > 0) || out == NULL) {
        return false;
    }

    uint8_t cw[DM_MAX_TOTAL_CW];
    size_t used = 0;
    if (!ascii_encode(data, len, cw, DM_MAX_DATA_CW, &used)) {
        return false;
    }

    const dm_spec *spec = NULL;
    for (size_t i = 0; i < sizeof dm_specs / sizeof dm_specs[0]; ++i) {
        if (used <= dm_specs[i].data_cw) {
            spec = &dm_specs[i];
            break;
        }
    }
    if (spec == NULL) {
        return false;
    }

    if (used < spec->data_cw) {
        cw[used++] = 129U;
        while (used < spec->data_cw) {
            cw[used] = pad_byte(used + 1);
            used++;
        }
    }
    rs_compute(cw, spec->data_cw, cw + spec->data_cw, spec->ec_cw);

    int map_r = (int)(spec->rows - 2U * spec->reg_rows);
    int map_c = (int)(spec->cols - 2U * spec->reg_cols);
    uint8_t bits[DM_MAX_MAP * DM_MAX_MAP];
    if (!map_codewords(map_r, map_c, bits, cw, (size_t)spec->data_cw + spec->ec_cw, false)) {
        return false;
    }

    rot_dm_symbol sym = {.rows = spec->rows, .cols = spec->cols};
    uint8_t reg_h = (uint8_t)(spec->rows / spec->reg_rows);
    uint8_t reg_w = (uint8_t)(spec->cols / spec->reg_cols);
    uint8_t data_h = (uint8_t)(reg_h - 2U);
    uint8_t data_w = (uint8_t)(reg_w - 2U);

    for (uint8_t r = 0; r < spec->rows; ++r) {
        uint8_t rr = (uint8_t)(r / reg_h);
        uint8_t lr = (uint8_t)(r % reg_h);
        for (uint8_t c = 0; c < spec->cols; ++c) {
            uint8_t rc = (uint8_t)(c / reg_w);
            uint8_t lc = (uint8_t)(c % reg_w);
            uint8_t val = 0;
            if (!is_finder_expected(lr, lc, reg_h, reg_w, &val)) {
                size_t mr = (size_t)rr * data_h + (size_t)(lr - 1U);
                size_t mc = (size_t)rc * data_w + (size_t)(lc - 1U);
                val = bits[mr * (size_t)map_c + mc];
            }
            sym.modules[(size_t)r * spec->cols + c] = val;
        }
    }

    *out = sym;
    return true;
}

bool rot_dm_decode(const rot_dm_symbol *symbol, char *out, size_t capacity, size_t *out_len) {
    if (symbol == NULL || out == NULL || capacity == 0 || out_len == NULL) {
        return false;
    }
    const dm_spec *spec = find_spec_for_size(symbol->rows, symbol->cols);
    if (spec == NULL) {
        return false;
    }

    int map_r = (int)(spec->rows - 2U * spec->reg_rows);
    int map_c = (int)(spec->cols - 2U * spec->reg_cols);
    uint8_t bits[DM_MAX_MAP * DM_MAX_MAP];
    uint8_t reg_h = (uint8_t)(spec->rows / spec->reg_rows);
    uint8_t reg_w = (uint8_t)(spec->cols / spec->reg_cols);
    uint8_t data_h = (uint8_t)(reg_h - 2U);
    uint8_t data_w = (uint8_t)(reg_w - 2U);

    for (uint8_t r = 0; r < spec->rows; ++r) {
        uint8_t rr = (uint8_t)(r / reg_h);
        uint8_t lr = (uint8_t)(r % reg_h);
        for (uint8_t c = 0; c < spec->cols; ++c) {
            uint8_t rc = (uint8_t)(c / reg_w);
            uint8_t lc = (uint8_t)(c % reg_w);
            uint8_t got = symbol->modules[(size_t)r * spec->cols + c];
            if (got > 1U) {
                return false;
            }
            uint8_t expected = 0;
            if (is_finder_expected(lr, lc, reg_h, reg_w, &expected)) {
                if (got != expected) {
                    return false;
                }
            } else {
                size_t mr = (size_t)rr * data_h + (size_t)(lr - 1U);
                size_t mc = (size_t)rc * data_w + (size_t)(lc - 1U);
                bits[mr * (size_t)map_c + mc] = got;
            }
        }
    }

    uint8_t cw[DM_MAX_TOTAL_CW];
    size_t total = (size_t)spec->data_cw + spec->ec_cw;
    if (!map_codewords(map_r, map_c, bits, cw, total, true)) {
        return false;
    }

    uint8_t expected_ec[DM_MAX_EC_CW];
    rs_compute(cw, spec->data_cw, expected_ec, spec->ec_cw);
    if (memcmp(cw + spec->data_cw, expected_ec, spec->ec_cw) != 0) {
        return false;
    }

    char decoded[DM_MAX_DATA_CW * 2 + 1];
    size_t decoded_len = 0;
    if (!ascii_decode(cw, spec->data_cw, decoded, sizeof decoded, &decoded_len)) {
        return false;
    }
    if (decoded_len + 1 > capacity) {
        return false;
    }
    memcpy(out, decoded, decoded_len + 1);
    *out_len = decoded_len;
    return true;
}
