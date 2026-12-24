// qr_svg.c - minimal QR encoder + SVG renderer for Matter setup payloads (see qr_svg.h).
//
// Byte mode, ECC level M, versions 2 and 3 (25x25 / 29x29), mask pattern 0.
// Codeword/alignment tables are from ISO/IEC 18004. Only these versions/modes
// are supported; the payload must fit the chosen version. The encoder was
// validated by decoding the generated matrix with OpenCV (permanent and
// temporary MT:Y... pairing payloads). RS divisor construction and MSB-first
// format-bit placement are the two easy-to-break parts. GET /api/qr?fmt=json
// returns the matrix for that test.
// See docs/HTTP_API.md, docs/ARCHITECTURE.md 5.3, docs/CODE_MAP.md.

#include "qr_svg.h"

#include <stdio.h>
#include <string.h>

#define QRC_MAX 29

/* version 2 -> index 0, version 3 -> index 1 (ECC level M) */
static const int k_data_cw[2] = { 28, 44 };
static const int k_ecc_cw[2]  = { 16, 26 };
static const int k_align[2]   = { 18, 22 };  /* single alignment pattern centre */

static unsigned char s_mod[QRC_MAX][QRC_MAX];
static unsigned char s_fn[QRC_MAX][QRC_MAX];  /* 1 = function pattern (not data) */
static int s_size;

/* --- GF(256) ------------------------------------------------------------- */
static unsigned char s_exp[512];
static unsigned char s_log[256];

static void gf_init(void)
{
    static int done;
    if (done) {
        return;
    }
    int x = 1;
    for (int i = 0; i < 255; i++) {
        s_exp[i] = (unsigned char)x;
        s_log[x] = (unsigned char)i;
        x <<= 1;
        if (x & 0x100) {
            x ^= 0x11d;
        }
    }
    for (int i = 255; i < 512; i++) {
        s_exp[i] = s_exp[i - 255];
    }
    done = 1;
}

static unsigned char gf_mul(unsigned char a, unsigned char b)
{
    if (a == 0 || b == 0) {
        return 0;
    }
    return s_exp[s_log[a] + s_log[b]];
}

/* Reed-Solomon remainder: ecc[0..n-1] for data[0..len-1].
 * Divisor construction follows the standard QR formulation (multiply by
 * (x - a^i) with the "shift-and-xor" step), which is what every decoder
 * expects - an earlier hand-rolled variant produced mismatching parity. */
static void rs_encode(const unsigned char *data, int len, unsigned char *ecc, int n)
{
    unsigned char div[64];
    memset(div, 0, sizeof(div));
    div[n - 1] = 1;
    unsigned char root = 1;
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) {
            div[j] = gf_mul(div[j], root);
            if (j + 1 < n) {
                div[j] ^= div[j + 1];
            }
        }
        root = gf_mul(root, 0x02);
    }

    memset(ecc, 0, (size_t)n);
    for (int i = 0; i < len; i++) {
        unsigned char factor = (unsigned char)(data[i] ^ ecc[0]);
        memmove(ecc, ecc + 1, (size_t)(n - 1));
        ecc[n - 1] = 0;
        for (int j = 0; j < n; j++) {
            ecc[j] = (unsigned char)(ecc[j] ^ gf_mul(div[j], factor));
        }
    }
}

/* --- matrix drawing ------------------------------------------------------ */
static void set_fn(int r, int c, int dark)
{
    if (r < 0 || c < 0 || r >= s_size || c >= s_size) {
        return;
    }
    s_mod[r][c] = (unsigned char)(dark ? 1 : 0);
    s_fn[r][c] = 1;
}

static void draw_finder(int r0, int c0)
{
    for (int r = -1; r <= 7; r++) {
        for (int c = -1; c <= 7; c++) {
            int rr = r0 + r, cc = c0 + c;
            int in = (r >= 0 && r <= 6 && c >= 0 && c <= 6);
            int dark = 0;
            if (in) {
                int ring = (r == 0 || r == 6 || c == 0 || c == 6);
                int core = (r >= 2 && r <= 4 && c >= 2 && c <= 4);
                dark = ring || core;
            }
            set_fn(rr, cc, dark);
        }
    }
}

static void draw_alignment(int r0, int c0)
{
    for (int r = -2; r <= 2; r++) {
        for (int c = -2; c <= 2; c++) {
            int ring = (r == -2 || r == 2 || c == -2 || c == 2);
            int core = (r == 0 && c == 0);
            set_fn(r0 + r, c0 + c, ring || core);
        }
    }
}

/* Format information for ECC level M (00) and mask 0 (000). */
static void draw_format(void)
{
    unsigned int data = 0;             /* ecc bits 00 + mask 000 */
    unsigned int d = data << 10;
    for (int i = 14; i >= 10; i--) {
        if (d & (1u << i)) {
            d ^= 0x537u << (i - 10);
        }
    }
    unsigned int bits = ((data << 10) | d) ^ 0x5412u;

    /* Format bits go out MOST-significant first: bit 14 lands on (8,0). */
    for (int i = 0; i <= 5; i++) {
        set_fn(8, i, (bits >> (14 - i)) & 1);
    }
    set_fn(8, 7, (bits >> (14 - 6)) & 1);
    set_fn(8, 8, (bits >> (14 - 7)) & 1);
    set_fn(7, 8, (bits >> (14 - 8)) & 1);
    for (int i = 9; i <= 14; i++) {
        set_fn(14 - i, 8, (bits >> (14 - i)) & 1);
    }
    for (int i = 0; i <= 7; i++) {
        set_fn(s_size - 1 - i, 8, (bits >> (14 - i)) & 1);
    }
    for (int i = 8; i <= 14; i++) {
        set_fn(8, s_size - 15 + i, (bits >> (14 - i)) & 1);
    }
    /* Dark module: always set, at (row 8, column size-8). */
    set_fn(8, s_size - 8, 1);
}

static void draw_function_patterns(int ver_idx)
{
    memset(s_mod, 0, sizeof(s_mod));
    memset(s_fn, 0, sizeof(s_fn));

    draw_finder(0, 0);
    draw_finder(0, s_size - 7);
    draw_finder(s_size - 7, 0);

    for (int i = 8; i < s_size - 8; i++) {
        set_fn(6, i, (i % 2) == 0);
        set_fn(i, 6, (i % 2) == 0);
    }
    draw_alignment(k_align[ver_idx], k_align[ver_idx]);
    draw_format();
}

/* --- build --------------------------------------------------------------- */
static int build_matrix(const char *text, int *out_size)
{
    gf_init();
    int len = (int)strlen(text);

    /* pick the smallest version that fits: 4 bits mode + 8 bits count + data */
    int ver_idx = -1;
    for (int v = 0; v < 2; v++) {
        int need_bits = 4 + 8 + len * 8;
        if (need_bits <= k_data_cw[v] * 8) {
            ver_idx = v;
            break;
        }
    }
    if (ver_idx < 0) {
        return -1;
    }
    s_size = (ver_idx == 0) ? 25 : 29;

    /* bit stream: mode 0100, length, payload, terminator, pad */
    unsigned char data[64];
    memset(data, 0, sizeof(data));
    int bit = 0;
#define PUTBIT(val) do { if (val) data[bit >> 3] |= (unsigned char)(0x80 >> (bit & 7)); bit++; } while (0)
    PUTBIT(0); PUTBIT(1); PUTBIT(0); PUTBIT(0);          /* byte mode */
    for (int i = 7; i >= 0; i--) {
        PUTBIT((len >> i) & 1);
    }
    for (int i = 0; i < len; i++) {
        for (int b = 7; b >= 0; b--) {
            PUTBIT((text[i] >> b) & 1);
        }
    }
    int cap_bits = k_data_cw[ver_idx] * 8;
    for (int i = 0; i < 4 && bit < cap_bits; i++) {
        PUTBIT(0);                                        /* terminator */
    }
    while (bit & 7) {
        PUTBIT(0);                                        /* to byte boundary */
    }
    unsigned char pad = 0xEC;
    while ((bit >> 3) < k_data_cw[ver_idx]) {
        for (int b = 7; b >= 0; b--) {
            PUTBIT((pad >> b) & 1);
        }
        pad = (unsigned char)((pad == 0xEC) ? 0x11 : 0xEC);
    }
#undef PUTBIT

    unsigned char ecc[32];
    rs_encode(data, k_data_cw[ver_idx], ecc, k_ecc_cw[ver_idx]);

    draw_function_patterns(ver_idx);

    /* codewords = data || ecc, placed in the standard two-column zigzag */
    unsigned char all[80];
    memcpy(all, data, (size_t)k_data_cw[ver_idx]);
    memcpy(all + k_data_cw[ver_idx], ecc, (size_t)k_ecc_cw[ver_idx]);
    int total_bits = (k_data_cw[ver_idx] + k_ecc_cw[ver_idx]) * 8;
    int idx = 0;

    for (int right = s_size - 1; right >= 1; right -= 2) {
        if (right == 6) {
            right = 5;
        }
        for (int vert = 0; vert < s_size; vert++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                int upward = (((right + 1) & 2) == 0);
                int y = upward ? (s_size - 1 - vert) : vert;
                if (s_fn[y][x]) {
                    continue;
                }
                int bitval = 0;
                if (idx < total_bits) {
                    bitval = (all[idx >> 3] >> (7 - (idx & 7))) & 1;
                    idx++;
                }
                /* mask 0: invert where (row + col) is even */
                if (((y + x) & 1) == 0) {
                    bitval ^= 1;
                }
                s_mod[y][x] = (unsigned char)bitval;
            }
        }
    }

    *out_size = s_size;
    return 0;
}

int qr_matrix_build(const char *text, unsigned char *modules, int max_size, int *size)
{
    if (build_matrix(text, size) != 0) {
        return -1;
    }
    if (*size > max_size) {
        return -1;
    }
    for (int r = 0; r < *size; r++) {
        memcpy(modules + (size_t)r * (size_t)(*size), s_mod[r], (size_t)(*size));
    }
    return 0;
}

int qr_svg_build(const char *text, char *out, size_t out_len)
{
    int size = 0;
    if (build_matrix(text, &size) != 0) {
        return -1;
    }
    const int quiet = 4;
    const int dim = size + quiet * 2;

    int n = snprintf(out, out_len,
                     "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%d\" height=\"%d\" "
                     "viewBox=\"0 0 %d %d\" shape-rendering=\"crispEdges\">"
                     "<rect width=\"%d\" height=\"%d\" fill=\"#fff\"/><path fill=\"#000\" d=\"",
                     dim, dim, dim, dim, dim, dim);
    if (n < 0 || (size_t)n >= out_len) {
        return -1;
    }
    for (int r = 0; r < size; r++) {
        for (int c = 0; c < size; c++) {
            if (s_mod[r][c]) {
                int w = snprintf(out + n, out_len - (size_t)n, "M%d %dh1v1h-1z", c + quiet, r + quiet);
                if (w < 0 || (size_t)(n + w) >= out_len) {
                    return -1;
                }
                n += w;
            }
        }
    }
    int w = snprintf(out + n, out_len - (size_t)n, "\"/></svg>");
    if (w < 0 || (size_t)(n + w) >= out_len) {
        return -1;
    }
    return n + w;
}
