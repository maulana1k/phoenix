/* LZ77 with hash chains (Knuth multiplicative hash, golden-ratio constant).
 *
 * Sequence format (LZ4-like):
 *   token: high nibble = literal count, low nibble = match length - 4 (15 = more follows)
 *   [extra literal length bytes: 255,255,..,r] [literals]
 *   [offset u16 LE, 1..65535] [extra match length bytes]
 * The final sequence carries literals only; the decoder detects it by end of input.
 */
#include "phoenix.h"
#include <stdlib.h>
#include <string.h>

#define HBITS  16
#define WIN    65535u
#define MINM   4
#define CHAIN  64
#define NONE   UINT32_MAX

size_t lz_bound(size_t n) { return n + n / 255 + 16; }

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint32_t hsh(uint32_t v) { return (v * 2654435761u) >> (32 - HBITS); }

static uint8_t *put_len(uint8_t *o, size_t len)
{
    while (len >= 255) { *o++ = 255; len -= 255; }
    *o++ = (uint8_t)len;
    return o;
}

/* ml = match length - MINM; has_match = 0 for the final sequence */
static uint8_t *emit(uint8_t *o, const uint8_t *lit, size_t ll, int has_match, size_t off, size_t ml)
{
    uint8_t *tok = o++;
    *tok = (uint8_t)((ll < 15 ? ll : 15) << 4);
    if (ll >= 15) o = put_len(o, ll - 15);
    memcpy(o, lit, ll);
    o += ll;
    if (has_match) {
        *tok |= (uint8_t)(ml < 15 ? ml : 15);
        *o++ = (uint8_t)off;
        *o++ = (uint8_t)(off >> 8);
        if (ml >= 15) o = put_len(o, ml - 15);
    }
    return o;
}

static void insert(const uint8_t *in, uint32_t i, uint32_t *head, uint32_t *prev)
{
    uint32_t h = hsh(rd32(in + i));
    prev[i] = head[h];
    head[h] = i;
}

/* Longest earlier match for position i, walking at most CHAIN hash-chain links. */
static size_t find_match(const uint8_t *in, size_t n, size_t i,
                         const uint32_t *head, const uint32_t *prev, size_t *off)
{
    size_t best = 0, maxl = n - i;
    uint32_t c = head[hsh(rd32(in + i))];
    for (int depth = CHAIN; c != NONE && i - c <= WIN && depth--; c = prev[c]) {
        if (in[c + best] != in[i + best]) continue;       /* best < maxl here */
        size_t l = 0;
        while (l < maxl && in[c + l] == in[i + l]) l++;
        if (l > best) {
            best = l;
            *off = i - c;
            if (l == maxl) break;
        }
    }
    return best;
}

size_t lz_compress(const uint8_t *in, size_t n, uint8_t *out)
{
    if (n >= NONE) return SIZE_MAX;
    uint32_t *head = malloc(sizeof(uint32_t) << HBITS);
    uint32_t *prev = malloc(sizeof(uint32_t) * (n ? n : 1));
    if (!head || !prev) { free(head); free(prev); return SIZE_MAX; }
    memset(head, 0xff, sizeof(uint32_t) << HBITS);

    uint8_t *o = out;
    size_t anchor = 0, i = 0;
    while (i + MINM <= n) {
        size_t boff = 0, best = find_match(in, n, i, head, prev, &boff);
        insert(in, (uint32_t)i, head, prev);
        if (best >= MINM) {
            o = emit(o, in + anchor, i - anchor, 1, boff, best - MINM);
            for (size_t k = 1; k < best; k++)
                if (i + k + 4 <= n) insert(in, (uint32_t)(i + k), head, prev);
            i += best;
            anchor = i;
        } else {
            i++;
        }
    }
    o = emit(o, in + anchor, n - anchor, 0, 0, 0);
    free(head);
    free(prev);
    return (size_t)(o - out);
}

static int get_len(const uint8_t **ip, const uint8_t *ie, size_t *len)
{
    uint8_t b;
    do {
        if (*ip >= ie) return -1;
        b = *(*ip)++;
        *len += b;
    } while (b == 255);
    return 0;
}

int lz_decompress(const uint8_t *in, size_t n, uint8_t *out, size_t out_n)
{
    const uint8_t *ip = in, *ie = in + n;
    uint8_t *op = out, *oe = out + out_n;
    while (ip < ie) {
        uint8_t t = *ip++;
        size_t ll = t >> 4;
        if (ll == 15 && get_len(&ip, ie, &ll)) return -1;
        if ((size_t)(ie - ip) < ll || (size_t)(oe - op) < ll) return -1;
        memcpy(op, ip, ll);
        op += ll;
        ip += ll;
        if (ip == ie) break;                       /* final, literal-only sequence */
        if (ie - ip < 2) return -1;
        size_t off = (size_t)ip[0] | (size_t)ip[1] << 8;
        ip += 2;
        size_t ml = t & 15;
        if (ml == 15 && get_len(&ip, ie, &ml)) return -1;
        ml += MINM;
        if (off == 0 || off > (size_t)(op - out) || (size_t)(oe - op) < ml) return -1;
        const uint8_t *m = op - off;               /* may overlap: copy bytewise */
        while (ml--) *op++ = *m++;
    }
    return op == oe ? 0 : -1;
}
