// Offline QR encoder (byte mode, versions 1-4, EC level L, mask 0).
// Strict capacity guard: returns 0 if len > 78 bytes instead of silently truncating.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline int qr_gf_mul(int x, int y) {
    int z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return z & 0xFF;
}

static inline void qr_rs_gen(int degree, uint8_t *g) {
    memset(g, 0, (size_t)degree);
    g[degree - 1] = 1;
    int root = 1;
    for (int i = 0; i < degree; i++) {
        for (int j = 0; j < degree; j++) {
            g[j] = (uint8_t)qr_gf_mul(g[j], root);
            if (j + 1 < degree) g[j] ^= g[j + 1];
        }
        root = qr_gf_mul(root, 0x02);
    }
}

static inline void qr_rs_ec(const uint8_t *data, int len, int ec, uint8_t *out) {
    uint8_t gen[32];
    qr_rs_gen(ec, gen);
    uint8_t rem[32];
    memset(rem, 0, sizeof(rem));
    for (int i = 0; i < len; i++) {
        int factor = data[i] ^ rem[0];
        memmove(rem, rem + 1, (size_t)(ec - 1));
        rem[ec - 1] = 0;
        for (int j = 0; j < ec; j++) rem[j] ^= (uint8_t)qr_gf_mul(gen[j], factor);
    }
    memcpy(out, rem, (size_t)ec);
}

// Encodes text into out[] (max 33*33=1089 bytes, 1 = dark module). Returns module width or 0 if empty/too long.
static inline int qr_encode_strict(const char *text, uint8_t *out) {
    if (!text || !out) return 0;
    static const int VER[4]     = {1, 2, 3, 4};
    static const int DATA_CW[4] = {19, 34, 55, 80};
    static const int EC_CW[4]   = {7, 10, 15, 20};
    int len = (int)strlen(text);
    if (len == 0) return 0;
    int vi = -1;
    for (int i = 0; i < 4; i++) {
        int cap_bytes = (DATA_CW[i] * 8 - 12) / 8;
        if (len <= cap_bytes) { vi = i; break; }
    }
    if (vi < 0) return 0; // Explicitly reject >78 bytes (no silent URL truncation)

    int ver = VER[vi], size = 17 + 4 * ver;
    int data_cw = DATA_CW[vi], ec_cw = EC_CW[vi], total_cw = data_cw + ec_cw;
    uint8_t cw[128];
    memset(cw, 0, sizeof(cw));
    int bitpos = 0;
    auto put_bits = [&](int val, int nbits) {
        for (int b = nbits - 1; b >= 0; b--) {
            if ((val >> b) & 1) cw[bitpos >> 3] |= (uint8_t)(0x80 >> (bitpos & 7));
            bitpos++;
        }
    };
    put_bits(4, 4);
    put_bits(len, 8);
    for (int i = 0; i < len; i++) put_bits((unsigned char)text[i], 8);
    int capbits = data_cw * 8;
    if (bitpos < capbits) { int t = capbits - bitpos; if (t > 4) t = 4; put_bits(0, t); }
    int used = (4 + 8 + len * 8 + 4 + 7) / 8;
    if (used > data_cw) used = data_cw;
    for (int i = used; i < data_cw; i++) cw[i] = (uint8_t)(((i - used) % 2 == 0) ? 0xEC : 0x11);
    uint8_t ec[32];
    qr_rs_ec(cw, data_cw, ec_cw, ec);
    memcpy(cw + data_cw, ec, (size_t)ec_cw);

    static uint8_t m[33 * 33], fn[33 * 33];
    memset(m, 0, sizeof(m));
    memset(fn, 0, sizeof(fn));
    auto set_fn = [&](int r, int c, int v) {
        if ((unsigned)r < (unsigned)size && (unsigned)c < (unsigned)size) {
            int ix = r * size + c;
            m[ix] = (uint8_t)(v ? 1 : 0);
            fn[ix] = 1;
        }
    };
    const int fc[3][2] = {{3, 3}, {size - 4, 3}, {3, size - 4}};
    for (int k = 0; k < 3; k++) {
        for (int dr = -4; dr <= 4; dr++) for (int dc = -4; dc <= 4; dc++) {
            int d = abs(dr) > abs(dc) ? abs(dr) : abs(dc);
            set_fn(fc[k][0] + dr, fc[k][1] + dc, d != 2 && d != 4);
        }
    }
    if (ver >= 2) {
        for (int dr = -2; dr <= 2; dr++) for (int dc = -2; dc <= 2; dc++) {
            int d = abs(dr) > abs(dc) ? abs(dr) : abs(dc);
            set_fn(size - 7 + dr, size - 7 + dc, d != 1);
        }
    }
    for (int i = 8; i <= size - 9; i++) {
        set_fn(6, i, (i % 2) == 0);
        set_fn(i, 6, (i % 2) == 0);
    }
    auto set_fmt = [&](int bits) {
        for (int i = 0; i <= 5; i++) set_fn(i, 8, (bits >> i) & 1);
        set_fn(7, 8, (bits >> 6) & 1);
        set_fn(8, 8, (bits >> 7) & 1);
        set_fn(8, 7, (bits >> 8) & 1);
        for (int i = 9; i < 15; i++) set_fn(8, 14 - i, (bits >> i) & 1);
        for (int i = 0; i < 8; i++) set_fn(8, size - 1 - i, (bits >> i) & 1);
        for (int i = 8; i < 15; i++) set_fn(size - 15 + i, 8, (bits >> i) & 1);
        set_fn(size - 8, 8, 1);
    };
    set_fmt(0);

    int bitidx = 0, total_bits = total_cw * 8;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < size; vert++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                int upward = ((right + 1) & 2) == 0;
                int y = upward ? (size - 1 - vert) : vert;
                if (!fn[y * size + x]) {
                    int bit = (bitidx < total_bits) ? ((cw[bitidx >> 3] >> (7 - (bitidx & 7))) & 1) : 0;
                    m[y * size + x] = (uint8_t)(bit ^ (((x + y) % 2) == 0 ? 1 : 0));
                    bitidx++;
                }
            }
        }
    }
    int data = (1 << 3), rem = data;
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    set_fmt(((data << 10) | rem) ^ 0x5412);
    memcpy(out, m, (size_t)(size * size));
    return size;
}
