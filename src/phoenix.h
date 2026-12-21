/* phoenix: a self-healing compressing archiver.
 *
 * Pipeline (pack):   raw -> LZ77 -> rANS -> payload -> RS(255,223) x interleave -> file
 * Pipeline (unpack): file -> header majority vote -> RS decode (BM + Chien + Forney)
 *                    -> rANS decode -> LZ77 decode -> CRC32C verify -> raw
 */
#ifndef PHOENIX_H
#define PHOENIX_H

#include <stddef.h>
#include <stdint.h>

#define PHX_VERSION "1.0.0"

/* ---- gf256.c: arithmetic in GF(2^8) = GF(2)[x] / (x^8+x^4+x^3+x^2+1) ---- */
void    gf_init(void);
uint8_t gf_mul(uint8_t a, uint8_t b);
uint8_t gf_div(uint8_t a, uint8_t b);      /* b != 0 */
uint8_t gf_inv(uint8_t a);                 /* a != 0 */
uint8_t gf_pow_alpha(int e);               /* alpha^e for any integer e */
int     gf_log(uint8_t a);                 /* -1 for 0 */

/* ---- rs.c: Reed-Solomon RS(255,223), corrects t = 16 byte errors ---- */
#define RS_N    255
#define RS_NSYM 32
#define RS_K    (RS_N - RS_NSYM)
void rs_init(void);
void rs_encode(const uint8_t data[RS_K], uint8_t cw[RS_N]);
int  rs_decode(uint8_t cw[RS_N]);          /* #bytes corrected, or -1 */

/* ---- crc32c.c: CRC-32C (Castagnoli) ---- */
uint32_t crc32c(uint32_t crc, const void *buf, size_t len);

/* ---- lz.c: LZ77 with hash chains, LZ4-style sequences ---- */
size_t lz_bound(size_t n);
size_t lz_compress(const uint8_t *in, size_t n, uint8_t *out);  /* SIZE_MAX on OOM */
int    lz_decompress(const uint8_t *in, size_t n, uint8_t *out, size_t out_n);

/* ---- rans.c: order-0 range Asymmetric Numeral Systems ---- */
size_t rans_bound(size_t n);
size_t rans_compress(const uint8_t *in, size_t n, uint8_t *out); /* SIZE_MAX on OOM */
int    rans_decompress(const uint8_t *in, size_t in_n, uint8_t *out, size_t out_n);

/* ---- container.c ---- */
#define PHX_DEPTH 32   /* interleave depth: corrects any burst <= 16*32 = 512 bytes per group */

enum {
    PHX_OK = 0, PHX_ENOMEM, PHX_ETOOBIG, PHX_EHEADER, PHX_EFORMAT,
    PHX_EUNCORRECTABLE, PHX_ECORRUPT, PHX_ECRC
};

typedef struct {
    size_t codewords;   /* RS codewords scanned */
    size_t corrected;   /* bytes repaired */
    size_t failed;      /* codewords beyond repair */
    size_t truncated;   /* bytes missing from the end of the file */
    int    header_vote; /* 1 if the header needed the majority vote */
} phx_stats;

const char *phx_strerror(int rc);
int phx_pack(const uint8_t *in, size_t n, uint8_t **out, size_t *out_n);
int phx_unpack(const uint8_t *in, size_t n, uint8_t **out, size_t *out_n, phx_stats *st);
int phx_repair(const uint8_t *in, size_t n, uint8_t **out, size_t *out_n, phx_stats *st);

#endif
