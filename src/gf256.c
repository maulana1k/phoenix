/* GF(2^8) with primitive polynomial 0x11d; alpha = x (= 2) generates the
 * multiplicative group, so every nonzero element is alpha^k for one k in [0,255).
 * Multiplication becomes addition of discrete logs mod 255. */
#include "phoenix.h"
#include <assert.h>

static uint8_t EXP[512];   /* doubled so EXP[LOG a + LOG b] needs no "mod 255" */
static int     LOG[256];
static int     ready;

void gf_init(void)
{
    if (ready) return;
    unsigned x = 1;
    for (int i = 0; i < 255; i++) {
        EXP[i] = (uint8_t)x;
        LOG[x] = i;
        x <<= 1;
        if (x & 0x100) x ^= 0x11d;
    }
    for (int i = 255; i < 512; i++) EXP[i] = EXP[i - 255];
    LOG[0] = -1;
    ready = 1;
}

uint8_t gf_mul(uint8_t a, uint8_t b)
{
    if (!a || !b) return 0;
    return EXP[LOG[a] + LOG[b]];
}

uint8_t gf_inv(uint8_t a)
{
    assert(a != 0);
    return EXP[255 - LOG[a]];
}

uint8_t gf_div(uint8_t a, uint8_t b)
{
    assert(b != 0);
    if (!a) return 0;
    return EXP[LOG[a] + 255 - LOG[b]];
}

uint8_t gf_pow_alpha(int e)
{
    e %= 255;
    if (e < 0) e += 255;
    return EXP[e];
}

int gf_log(uint8_t a) { return LOG[a]; }
