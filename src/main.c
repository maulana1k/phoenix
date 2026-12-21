#define _POSIX_C_SOURCE 200809L
#include "phoenix.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------- xorshift64* PRNG (used by `corrupt` and the self-test) ---------- */
static uint64_t rs_state = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void)
{
    rs_state ^= rs_state >> 12;
    rs_state ^= rs_state << 25;
    rs_state ^= rs_state >> 27;
    return rs_state * 0x2545F4914F6CDD1Dull;
}
static uint8_t rnd_nonzero(void) { uint8_t b; do b = (uint8_t)rnd(); while (!b); return b; }

/* ---------- file I/O ---------- */
/* "-" means stdin / stdout, so phoenix works in pipelines. */
static int is_std(const char *path) { return path[0] == '-' && path[1] == 0; }

static int read_file(const char *path, uint8_t **buf, size_t *n)
{
    FILE *f = is_std(path) ? stdin : fopen(path, "rb");
    if (!f) { perror(path); return -1; }
    size_t cap = 1 << 16, len = 0;
    uint8_t *b = malloc(cap);
    for (;;) {
        if (!b) { fclose(f); fprintf(stderr, "%s: out of memory\n", path); return -1; }
        len += fread(b + len, 1, cap - len, f);
        if (len < cap) break;
        uint8_t *nb = realloc(b, cap *= 2);
        if (!nb) free(b);
        b = nb;
    }
    int err = ferror(f);
    if (f != stdin) fclose(f);
    if (err) { free(b); perror(path); return -1; }
    *buf = b;
    *n = len;
    return 0;
}

/* Write to <path>.tmp, fsync, rename: the target is never left half-written. */
static int write_file(const char *path, const uint8_t *buf, size_t n)
{
    if (is_std(path)) {
        if (fwrite(buf, 1, n, stdout) == n && fflush(stdout) == 0) return 0;
        perror("stdout");
        return -1;
    }
    size_t pl = strlen(path);
    char *tmp = malloc(pl + 5);
    if (!tmp) return -1;
    memcpy(tmp, path, pl);
    memcpy(tmp + pl, ".tmp", 5);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(buf, 1, n, f) == n && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (f && fclose(f) != 0) ok = 0;
    if (ok && rename(tmp, path) != 0) ok = 0;
    if (!ok) { perror(path); remove(tmp); }
    free(tmp);
    return ok ? 0 : -1;
}

static void print_stats(const phx_stats *st)
{
    fprintf(stderr, "codewords %zu, bytes repaired %zu, unrepairable codewords %zu",
            st->codewords, st->corrected, st->failed);
    if (st->truncated) fprintf(stderr, ", truncated by %zu bytes", st->truncated);
    if (st->header_vote) fprintf(stderr, ", header recovered by vote");
    fputc('\n', stderr);
}

/* ---------- commands ---------- */
static int cmd_pack(const char *src, const char *dst)
{
    uint8_t *in, *out;
    size_t n, on;
    if (read_file(src, &in, &n)) return 1;
    int rc = phx_pack(in, n, &out, &on);
    free(in);
    if (rc) { fprintf(stderr, "pack: %s\n", phx_strerror(rc)); return 1; }
    rc = write_file(dst, out, on);
    if (!rc) fprintf(stderr, "%zu -> %zu bytes (%.1f%%, includes %.1f%% RS parity)\n",
                     n, on, n ? 100.0 * (double)on / (double)n : 0.0, 100.0 * RS_NSYM / RS_N);
    free(out);
    return rc ? 1 : 0;
}

static int cmd_unpack(const char *src, const char *dst)
{
    uint8_t *in, *out = NULL;
    size_t n, on = 0;
    phx_stats st;
    if (read_file(src, &in, &n)) return 1;
    int rc = phx_unpack(in, n, &out, &on, &st);
    free(in);
    print_stats(&st);
    if (rc) { fprintf(stderr, "unpack: %s\n", phx_strerror(rc)); return 1; }
    rc = dst ? write_file(dst, out, on) : 0;
    if (!dst) fprintf(stderr, "OK: %zu bytes, checksum verified\n", on);
    free(out);
    return rc ? 1 : 0;
}

static int cmd_repair(const char *src, const char *dst)
{
    uint8_t *in, *out;
    size_t n, on;
    phx_stats st;
    if (read_file(src, &in, &n)) return 1;
    int rc = phx_repair(in, n, &out, &on, &st);
    free(in);
    print_stats(&st);
    if (rc) { fprintf(stderr, "repair: %s (nothing written)\n", phx_strerror(rc)); return 1; }
    rc = write_file(dst, out, on);
    free(out);
    return rc ? 1 : 0;
}

static int cmd_corrupt(const char *path, const char *count, const char *mode, const char *seed)
{
    uint8_t *b;
    size_t n, k = strtoull(count, NULL, 10);
    if (seed) rs_state = strtoull(seed, NULL, 10) | 1;
    if (read_file(path, &b, &n)) return 1;
    if (!n) { free(b); return 0; }
    if (k > n) k = n;
    if (!strcmp(mode, "burst")) {
        size_t at = (size_t)(rnd() % (n - k + 1));
        for (size_t i = 0; i < k; i++) b[at + i] ^= rnd_nonzero();
        fprintf(stderr, "flipped %zu consecutive bytes at offset %zu\n", k, at);
    } else if (!strcmp(mode, "scatter")) {
        for (size_t i = 0; i < k; i++) b[rnd() % n] ^= rnd_nonzero();
        fprintf(stderr, "flipped %zu random bytes\n", k);
    } else {
        fprintf(stderr, "mode must be burst or scatter\n");
        free(b);
        return 2;
    }
    int rc = write_file(path, b, n);
    free(b);
    return rc ? 1 : 0;
}

/* ---------- self-test ---------- */
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
                           fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static void test_field(void)
{
    gf_init();
    int seen[256] = {0};
    for (int e = 0; e < 255; e++) seen[gf_pow_alpha(e)]++;
    for (int a = 1; a < 256; a++) CHECK(seen[a] == 1, "alpha is not primitive at %d", a);
    for (int a = 1; a < 256; a++) CHECK(gf_mul((uint8_t)a, gf_inv((uint8_t)a)) == 1, "inverse %d", a);
    for (int t = 0; t < 100000; t++) {
        uint8_t a = (uint8_t)rnd(), b = (uint8_t)rnd(), c = (uint8_t)rnd();
        CHECK(gf_mul(a, b ^ c) == (gf_mul(a, b) ^ gf_mul(a, c)), "distributive");
        CHECK(gf_mul(a, gf_mul(b, c)) == gf_mul(gf_mul(a, b), c), "associative");
    }
}

static void test_rs(void)
{
    rs_init();
    uint8_t d[RS_K], cw[RS_N], orig[RS_N];
    for (int t = 0; t < 5000; t++) {
        for (int i = 0; i < RS_K; i++) d[i] = (uint8_t)rnd();
        rs_encode(d, cw);
        memcpy(orig, cw, RS_N);
        int e = (int)(rnd() % (RS_NSYM / 2 + 1)), hit[RS_N] = {0};
        for (int k = 0; k < e;) {
            int p = (int)(rnd() % RS_N);
            if (hit[p]) continue;
            hit[p] = 1;
            cw[p] ^= rnd_nonzero();
            k++;
        }
        int r = rs_decode(cw);
        CHECK(r == e && !memcmp(cw, orig, RS_N), "RS trial %d: %d errors, decoder said %d", t, e, r);
    }
}

static void test_codecs(void)
{
    size_t sizes[] = {0, 1, 3, 4, 5, 100, 70000, 300000};
    for (size_t si = 0; si < sizeof sizes / sizeof *sizes; si++)
        for (int kind = 0; kind < 4; kind++) {
            size_t n = sizes[si];
            uint8_t *a = malloc(n + 1), *lz = malloc(lz_bound(n)), *b = malloc(n + 1);
            for (size_t i = 0; i < n; i++)
                a[i] = kind == 0 ? 0 : kind == 1 ? (uint8_t)rnd()
                     : kind == 2 ? (uint8_t)"the quick brown fox "[i % 20 + (rnd() % 7 == 0)]
                     : (uint8_t)(i * i >> 7);
            size_t lzn = lz_compress(a, n, lz);
            CHECK(lzn <= lz_bound(n) && !lz_decompress(lz, lzn, b, n) && !memcmp(a, b, n),
                  "LZ roundtrip n=%zu kind=%d", n, kind);
            uint8_t *r = malloc(rans_bound(lzn));
            size_t rn = rans_compress(lz, lzn, r);
            memset(b, 0, n + 1);
            uint8_t *lz2 = malloc(lzn + 1);
            CHECK(rn <= rans_bound(lzn) && !rans_decompress(r, rn, lz2, lzn) && !memcmp(lz, lz2, lzn),
                  "rANS roundtrip n=%zu kind=%d", n, kind);
            free(a); free(lz); free(b); free(r); free(lz2);
        }
}

static void test_archive(void)
{
    size_t n = 200000;
    uint8_t *a = malloc(n);
    for (size_t i = 0; i < n; i++) a[i] = (uint8_t)("phoenix rises from the ashes; "[i % 30] ^ (rnd() % 13 == 0));
    uint8_t *ar, *out;
    size_t an, on;
    CHECK(phx_pack(a, n, &ar, &an) == PHX_OK, "pack");
    phx_stats st;

    /* 1. a 512-byte burst in every group plus a wrecked header copy */
    for (size_t g = 48; g + 8160 <= an; g += 8160) {
        size_t at = g + (size_t)(rnd() % (8160 - 512));
        for (size_t i = 0; i < 512; i++) ar[at + i] ^= rnd_nonzero();
    }
    for (int i = 0; i < 16; i++) ar[16 + i] ^= 0xff;
    int rc = phx_unpack(ar, an, &out, &on, &st);
    CHECK(rc == PHX_OK && on == n && !memcmp(out, a, n), "burst recovery: %s", phx_strerror(rc));
    if (!rc) free(out);

    /* 2. repair produces a pristine archive */
    uint8_t *fixed;
    size_t fn;
    CHECK(phx_repair(ar, an, &fixed, &fn, &st) == PHX_OK, "repair");
    phx_stats st2;
    CHECK(phx_unpack(fixed, fn, &out, &on, &st2) == PHX_OK && st2.corrected == 0, "repaired archive clean");
    free(out);
    free(fixed);

    /* 3. far beyond capacity must be reported, never silently returned */
    for (size_t i = 48; i < an; i += 3) ar[i] ^= 0x5a;
    rc = phx_unpack(ar, an, &out, &on, &st);
    CHECK(rc != PHX_OK, "heavy damage detected");
    free(ar);
    free(a);
}

static int cmd_selftest(void)
{
    uint32_t c = crc32c(0, "123456789", 9);
    CHECK(c == 0xE3069283u, "CRC-32C check value, got %08x", c);
    test_field();
    test_rs();
    test_codecs();
    test_archive();
    fprintf(stderr, fails ? "selftest: %d FAILURES\n" : "selftest: all passed\n", fails);
    return fails ? 1 : 0;
}

static void usage(void)
{
    fputs("phoenix " PHX_VERSION " - self-healing compressing archiver\n"
          "  phoenix c <in> <out.phx>          compress + protect\n"
          "  phoenix d <in.phx> <out>          repair in memory + decompress + verify\n"
          "  phoenix verify <in.phx>           check integrity, report damage\n"
          "  phoenix repair <in.phx> <out.phx> rewrite a damaged archive as pristine\n"
          "  phoenix corrupt <file> <n> burst|scatter [seed]   damage a file (testing)\n"
          "  phoenix selftest                  run built-in tests\n"
          "Use - for stdin or stdout, e.g.  tar c dir | phoenix c - dir.phx\n", stderr);
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "c")) return cmd_pack(argv[2], argv[3]);
    if (argc == 4 && !strcmp(argv[1], "d")) return cmd_unpack(argv[2], argv[3]);
    if (argc == 3 && !strcmp(argv[1], "verify")) return cmd_unpack(argv[2], NULL);
    if (argc == 4 && !strcmp(argv[1], "repair")) return cmd_repair(argv[2], argv[3]);
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "corrupt"))
        return cmd_corrupt(argv[2], argv[3], argv[4], argc == 6 ? argv[5] : NULL);
    if (argc == 2 && !strcmp(argv[1], "selftest")) return cmd_selftest();
    if (argc == 2 && (!strcmp(argv[1], "version") || !strcmp(argv[1], "--version"))) {
        puts("phoenix " PHX_VERSION);
        return 0;
    }
    usage();
    return argc == 2 && (!strcmp(argv[1], "help") || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) ? 0 : 2;
}
