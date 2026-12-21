/* Reed-Solomon RS(255,223) over GF(2^8), first consecutive root alpha^0.
 *
 * Codeword index i holds the coefficient of x^(254-i) (highest degree first).
 * Encode: systematic, c(x) = m(x) x^32 + (m(x) x^32 mod g(x)),
 *         g(x) = prod_{i=0}^{31} (x - alpha^i).
 * Decode: syndromes S_i = r(alpha^i)
 *         -> Berlekamp-Massey: shortest LFSR Lambda(x) generating S
 *         -> Chien search: roots of Lambda give error positions
 *         -> Forney: e_k = X_k * Omega(X_k^-1) / Lambda'(X_k^-1),
 *            Omega = S(x) Lambda(x) mod x^32
 */
#include "phoenix.h"
#include <string.h>

static uint8_t GEN[RS_NSYM + 1];   /* highest degree first, monic */
static int     ready;

void rs_init(void)
{
    if (ready) return;
    gf_init();
    uint8_t g[RS_NSYM + 1] = {1};
    int len = 1;
    for (int i = 0; i < RS_NSYM; i++) {          /* g *= (x + alpha^i) */
        uint8_t r = gf_pow_alpha(i), ng[RS_NSYM + 1] = {0};
        for (int j = 0; j < len; j++) {
            ng[j]     ^= g[j];
            ng[j + 1] ^= gf_mul(g[j], r);
        }
        len++;
        memcpy(g, ng, (size_t)len);
    }
    memcpy(GEN, g, sizeof GEN);
    ready = 1;
}

void rs_encode(const uint8_t data[RS_K], uint8_t cw[RS_N])
{
    uint8_t buf[RS_N];
    memcpy(buf, data, RS_K);
    memset(buf + RS_K, 0, RS_NSYM);
    for (int i = 0; i < RS_K; i++) {             /* synthetic division by g */
        uint8_t c = buf[i];
        if (c)
            for (int j = 1; j <= RS_NSYM; j++) buf[i + j] ^= gf_mul(GEN[j], c);
    }
    memcpy(cw, data, RS_K);
    memcpy(cw + RS_K, buf + RS_K, RS_NSYM);
}

/* p highest-degree first */
static uint8_t eval_hf(const uint8_t *p, int n, uint8_t x)
{
    uint8_t y = p[0];
    for (int i = 1; i < n; i++) y = gf_mul(y, x) ^ p[i];
    return y;
}

/* p lowest-degree first */
static uint8_t eval_lf(const uint8_t *p, int n, uint8_t x)
{
    uint8_t y = 0;
    for (int i = n - 1; i >= 0; i--) y = gf_mul(y, x) ^ p[i];
    return y;
}

int rs_decode(uint8_t cw[RS_N])
{
    uint8_t S[RS_NSYM], any = 0;
    for (int i = 0; i < RS_NSYM; i++) {
        S[i] = eval_hf(cw, RS_N, gf_pow_alpha(i));
        any |= S[i];
    }
    if (!any) return 0;

    /* Berlekamp-Massey; C, B lowest-degree first */
    uint8_t C[RS_NSYM + 1] = {1}, B[RS_NSYM + 1] = {1}, T[RS_NSYM + 1];
    int L = 0, m = 1;
    uint8_t b = 1;
    for (int n = 0; n < RS_NSYM; n++) {
        uint8_t d = S[n];
        for (int i = 1; i <= L; i++) d ^= gf_mul(C[i], S[n - i]);
        if (!d) { m++; continue; }
        uint8_t coef = gf_div(d, b);
        int grow = 2 * L <= n;
        if (grow) memcpy(T, C, sizeof C);
        for (int i = 0; i + m <= RS_NSYM; i++) C[i + m] ^= gf_mul(coef, B[i]);
        if (grow) {
            L = n + 1 - L;
            memcpy(B, T, sizeof B);
            b = d;
            m = 1;
        } else {
            m++;
        }
    }
    if (2 * L > RS_NSYM) return -1;

    /* Chien search: index idx is x^p, p = 254-idx; error iff Lambda(alpha^-p) = 0 */
    int pos[RS_NSYM], nerr = 0;
    for (int idx = 0; idx < RS_N; idx++) {
        int p = RS_N - 1 - idx;
        if (eval_lf(C, L + 1, gf_pow_alpha(-p)) == 0) {
            if (nerr == L) return -1;            /* more roots than degree: impossible */
            pos[nerr++] = idx;
        }
    }
    if (nerr != L) return -1;                    /* Lambda does not split: > t errors */

    uint8_t O[RS_NSYM] = {0};                    /* Omega = S * Lambda mod x^NSYM */
    for (int i = 0; i < RS_NSYM; i++)
        for (int j = 0; j <= L && j <= i; j++) O[i] ^= gf_mul(S[i - j], C[j]);

    uint8_t fix[RS_N];
    memcpy(fix, cw, RS_N);
    for (int k = 0; k < nerr; k++) {
        int p = RS_N - 1 - pos[k];
        uint8_t X = gf_pow_alpha(p), Xi = gf_pow_alpha(-p), Xi2 = gf_mul(Xi, Xi);
        uint8_t num = gf_mul(X, eval_lf(O, RS_NSYM, Xi));
        uint8_t den = 0, acc = 1;                /* formal derivative: odd terms only */
        for (int i = 1; i <= L; i += 2) {
            den ^= gf_mul(C[i], acc);
            acc = gf_mul(acc, Xi2);
        }
        if (!den) return -1;
        fix[pos[k]] ^= gf_div(num, den);
    }
    for (int i = 0; i < RS_NSYM; i++)            /* must now be a codeword */
        if (eval_hf(fix, RS_N, gf_pow_alpha(i))) return -1;
    memcpy(cw, fix, RS_N);
    return nerr;
}
