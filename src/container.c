/* Archive format.
 *
 * File:    header x3 (16 bytes each) | groups
 *   header:  "PHX1" | payload_len u64 LE | crc32c(first 12 bytes) u32 LE
 *            Recovered by bitwise majority vote (triple modular redundancy):
 *            maj(a,b,c) = ab | ac | bc, so any single damaged copy per bit is outvoted.
 *   group:   PHX_DEPTH RS codewords stored byte-interleaved (byte i of codeword j at
 *            i*DEPTH + j). A burst of B bytes touches each codeword at most ceil(B/DEPTH)
 *            times, so bursts up to 16*DEPTH bytes are always corrected.
 *
 * Payload: "PHXP" | method u8 | orig_len u64 | crc32c(orig) u32 | lz_len u64 | body_len u64 | body
 *   method 0: body = raw bytes;  method 1: body = rANS(LZ77(raw))
 */
#include "phoenix.h"
#include <stdlib.h>
#include <string.h>

#define HDR       16
#define HDRS      (3 * HDR)
#define PAY_HDR   33
#define GROUP     ((size_t)PHX_DEPTH * RS_N)
#define MAX_LEN   ((uint64_t)1 << 40)

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= (uint32_t)p[i] << (8 * i); return v; }
static uint64_t get64(const uint8_t *p) { uint64_t v = 0; for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (8 * i); return v; }

const char *phx_strerror(int rc)
{
    switch (rc) {
    case PHX_OK:             return "ok";
    case PHX_ENOMEM:         return "out of memory";
    case PHX_ETOOBIG:        return "input too large (limit 4 GiB)";
    case PHX_EHEADER:        return "no valid header copy (not a phoenix archive?)";
    case PHX_EFORMAT:        return "payload format invalid";
    case PHX_EUNCORRECTABLE: return "damage exceeds correction capacity";
    case PHX_ECORRUPT:       return "compressed stream corrupt";
    case PHX_ECRC:           return "checksum mismatch after decoding";
    default:                 return "unknown error";
    }
}

static size_t groups_for(size_t plen)
{
    size_t ncw = (plen + RS_K - 1) / RS_K;
    return (ncw + PHX_DEPTH - 1) / PHX_DEPTH;
}

static int encode_layer(const uint8_t *pay, size_t plen, uint8_t **out, size_t *out_n)
{
    rs_init();
    size_t ng = groups_for(plen), total = HDRS + ng * GROUP;
    uint8_t *o = malloc(total);
    if (!o) return PHX_ENOMEM;

    uint8_t h[HDR];
    memcpy(h, "PHX1", 4);
    put64(h + 4, plen);
    put32(h + 12, crc32c(0, h, 12));
    for (int k = 0; k < 3; k++) memcpy(o + k * HDR, h, HDR);

    uint8_t cw[PHX_DEPTH][RS_N], data[RS_K];
    for (size_t g = 0; g < ng; g++) {
        for (size_t j = 0; j < PHX_DEPTH; j++) {
            size_t off = (g * PHX_DEPTH + j) * RS_K;
            size_t take = off < plen ? (plen - off < RS_K ? plen - off : RS_K) : 0;
            memset(data, 0, RS_K);
            if (take) memcpy(data, pay + off, take);
            rs_encode(data, cw[j]);
        }
        uint8_t *dst = o + HDRS + g * GROUP;
        for (size_t i = 0; i < RS_N; i++)
            for (size_t j = 0; j < PHX_DEPTH; j++) dst[i * PHX_DEPTH + j] = cw[j][i];
    }
    *out = o;
    *out_n = total;
    return PHX_OK;
}

static int header_ok(const uint8_t *h)
{
    return memcmp(h, "PHX1", 4) == 0 && get32(h + 12) == crc32c(0, h, 12);
}

static int decode_layer(const uint8_t *in, size_t n, uint8_t **pay, size_t *plen, phx_stats *st)
{
    rs_init();
    memset(st, 0, sizeof *st);
    if (n < HDRS) return PHX_EHEADER;

    uint8_t h[HDR];
    for (int k = 0; k < HDR; k++) {
        uint8_t a = in[k], b = in[HDR + k], c = in[2 * HDR + k];
        h[k] = (uint8_t)((a & b) | (a & c) | (b & c));
        if (a != b || b != c) st->header_vote = 1;
    }
    int ok = header_ok(h);
    for (int c = 0; !ok && c < 3; c++) {          /* vote failed: try each copy alone */
        memcpy(h, in + c * HDR, HDR);
        ok = header_ok(h);
    }
    if (!ok) return PHX_EHEADER;

    uint64_t L = get64(h + 4);
    if (L > MAX_LEN) return PHX_EHEADER;
    size_t ng = groups_for((size_t)L), total = HDRS + ng * GROUP;
    if (n < total) st->truncated = total - n;

    uint8_t *p = malloc(L ? (size_t)L : 1);
    if (!p) return PHX_ENOMEM;
    uint8_t cw[PHX_DEPTH][RS_N];
    for (size_t g = 0; g < ng; g++) {
        size_t base = HDRS + g * GROUP;
        for (size_t i = 0; i < RS_N; i++)
            for (size_t j = 0; j < PHX_DEPTH; j++) {
                size_t at = base + i * PHX_DEPTH + j;
                cw[j][i] = at < n ? in[at] : 0;   /* missing tail read as zeros */
            }
        for (size_t j = 0; j < PHX_DEPTH; j++) {
            size_t off = (g * PHX_DEPTH + j) * RS_K;
            if (off >= L) break;                  /* pure padding codeword */
            st->codewords++;
            int r = rs_decode(cw[j]);
            if (r < 0) st->failed++;
            else st->corrected += (size_t)r;
            size_t take = L - off < RS_K ? (size_t)(L - off) : RS_K;
            memcpy(p + off, cw[j], take);
        }
    }
    *pay = p;
    *plen = (size_t)L;
    return st->failed ? PHX_EUNCORRECTABLE : PHX_OK;
}

int phx_pack(const uint8_t *in, size_t n, uint8_t **out, size_t *out_n)
{
    if (n >= UINT32_MAX) return PHX_ETOOBIG;
    int rc = PHX_ENOMEM;
    uint8_t *lz = malloc(lz_bound(n)), *rb = NULL, *pay = NULL;
    if (!lz) goto done;
    size_t lzn = lz_compress(in, n, lz);
    if (lzn == SIZE_MAX || !(rb = malloc(rans_bound(lzn)))) goto done;
    size_t rn = rans_compress(lz, lzn, rb);
    if (rn == SIZE_MAX) goto done;

    int method = rn < n;
    const uint8_t *body = method ? rb : in;
    size_t blen = method ? rn : n;
    if (!(pay = malloc(PAY_HDR + blen))) goto done;
    memcpy(pay, "PHXP", 4);
    pay[4] = (uint8_t)method;
    put64(pay + 5, n);
    put32(pay + 13, crc32c(0, in, n));
    put64(pay + 17, method ? lzn : 0);
    put64(pay + 25, blen);
    memcpy(pay + PAY_HDR, body, blen);
    rc = encode_layer(pay, PAY_HDR + blen, out, out_n);
done:
    free(lz);
    free(rb);
    free(pay);
    return rc;
}

int phx_unpack(const uint8_t *in, size_t n, uint8_t **out, size_t *out_n, phx_stats *st)
{
    uint8_t *pay = NULL, *lz = NULL, *buf = NULL;
    size_t plen;
    int rc = decode_layer(in, n, &pay, &plen, st);
    if (rc == PHX_EHEADER || rc == PHX_ENOMEM) return rc;
    int layer_rc = rc;   /* on EUNCORRECTABLE still try: the CRC has the final word */

    rc = PHX_EFORMAT;
    if (plen < PAY_HDR || memcmp(pay, "PHXP", 4) != 0) goto done;
    int method = pay[4];
    uint64_t orig = get64(pay + 5), lzn = get64(pay + 17), blen = get64(pay + 25);
    uint32_t crc = get32(pay + 13);
    if (method > 1 || blen != plen - PAY_HDR || orig >= UINT32_MAX) goto done;
    if (method == 0 && orig != blen) goto done;
    if (method == 1 && lzn > lz_bound((size_t)orig)) goto done;

    rc = PHX_ENOMEM;
    if (!(buf = malloc(orig ? (size_t)orig : 1))) goto done;
    if (method == 0) {
        memcpy(buf, pay + PAY_HDR, (size_t)orig);
    } else {
        if (!(lz = malloc(lzn ? (size_t)lzn : 1))) goto done;
        rc = PHX_ECORRUPT;
        if (rans_decompress(pay + PAY_HDR, (size_t)blen, lz, (size_t)lzn) ||
            lz_decompress(lz, (size_t)lzn, buf, (size_t)orig)) goto done;
    }
    rc = crc32c(0, buf, (size_t)orig) == crc ? PHX_OK : (layer_rc ? layer_rc : PHX_ECRC);
    if (rc == PHX_OK) {
        *out = buf;
        *out_n = (size_t)orig;
        buf = NULL;
    }
done:
    if (rc != PHX_OK && layer_rc) rc = layer_rc;
    free(pay);
    free(lz);
    free(buf);
    return rc;
}

int phx_repair(const uint8_t *in, size_t n, uint8_t **out, size_t *out_n, phx_stats *st)
{
    uint8_t *pay;
    size_t plen;
    int rc = decode_layer(in, n, &pay, &plen, st);
    if (rc == PHX_EUNCORRECTABLE) free(pay);
    if (rc) return rc;
    rc = encode_layer(pay, plen, out, out_n);
    free(pay);
    return rc;
}
