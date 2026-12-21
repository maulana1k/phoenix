/* Order-0 rANS (Duda's range Asymmetric Numeral Systems), byte-wise renormalisation.
 *
 * State x lives in [L, 256 L), L = 2^23. Encoding symbol s with frequency f, cumulative c
 * (frequencies scaled to M = 2^12):  x' = floor(x/f) * M + (x mod f) + c.
 * Decoding inverts it: slot = x mod M picks s, x = f * floor(x/M) + slot - c.
 * Encoding runs back to front so decoding runs front to back (rANS is a stack).
 *
 * Format: 256 x u16 LE frequencies, then the rANS byte stream.
 */
#include "phoenix.h"
#include <stdlib.h>
#include <string.h>

#define PB  12
#define PM  (1u << PB)
#define RL  (1u << 23)
#define TAB 512

size_t rans_bound(size_t n) { return TAB + 2 * n + 8; }

/* Scale counts to sum exactly PM, keeping every present symbol at >= 1. */
static void normalize(const size_t cnt[256], size_t n, uint32_t f[256])
{
    uint32_t sum = 0;
    for (int s = 0; s < 256; s++) {
        f[s] = 0;
        if (cnt[s]) {
            f[s] = (uint32_t)((uint64_t)cnt[s] * PM / n);
            if (!f[s]) f[s] = 1;
        }
        sum += f[s];
    }
    while (sum != PM) {
        int best = -1;
        for (int s = 0; s < 256; s++)
            if (f[s] && (sum < PM || f[s] > 1) && (best < 0 || f[s] > f[best])) best = s;
        if (sum < PM) { f[best] += PM - sum; sum = PM; }
        else          { f[best]--; sum--; }
    }
}

size_t rans_compress(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t cnt[256] = {0};
    uint32_t f[256] = {0}, cum[257];
    for (size_t i = 0; i < n; i++) cnt[in[i]]++;
    if (n) normalize(cnt, n, f);
    cum[0] = 0;
    for (int s = 0; s < 256; s++) {
        cum[s + 1] = cum[s] + f[s];
        out[2 * s] = (uint8_t)f[s];
        out[2 * s + 1] = (uint8_t)(f[s] >> 8);
    }
    if (!n) return TAB;

    size_t cap = 2 * n + 8;
    uint8_t *buf = malloc(cap);
    if (!buf) return SIZE_MAX;
    uint8_t *end = buf + cap, *p = end;
    uint32_t x = RL;
    for (size_t i = n; i-- > 0;) {
        uint32_t fr = f[in[i]];
        uint32_t xmax = ((RL >> PB) << 8) * fr;
        while (x >= xmax) { *--p = (uint8_t)x; x >>= 8; }
        x = ((x / fr) << PB) + (x % fr) + cum[in[i]];
    }
    p -= 4;
    p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8); p[2] = (uint8_t)(x >> 16); p[3] = (uint8_t)(x >> 24);
    size_t len = (size_t)(end - p);
    memcpy(out + TAB, p, len);
    free(buf);
    return TAB + len;
}

int rans_decompress(const uint8_t *in, size_t in_n, uint8_t *out, size_t out_n)
{
    if (in_n < TAB) return -1;
    uint32_t f[256], cum[257];
    cum[0] = 0;
    for (int s = 0; s < 256; s++) {
        f[s] = (uint32_t)in[2 * s] | (uint32_t)in[2 * s + 1] << 8;
        cum[s + 1] = cum[s] + f[s];
    }
    if (!out_n) return 0;
    if (cum[256] != PM) return -1;
    uint8_t sym[PM];
    for (int s = 0; s < 256; s++)
        for (uint32_t j = cum[s]; j < cum[s + 1]; j++) sym[j] = (uint8_t)s;

    const uint8_t *p = in + TAB, *e = in + in_n;
    if (e - p < 4) return -1;
    uint32_t x = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    p += 4;
    if (x < RL) return -1;
    for (size_t i = 0; i < out_n; i++) {
        uint32_t slot = x & (PM - 1);
        uint8_t s = sym[slot];
        out[i] = s;
        x = f[s] * (x >> PB) + slot - cum[s];
        while (x < RL) {
            if (p >= e) return -1;
            x = (x << 8) | *p++;
        }
    }
    return 0;
}
