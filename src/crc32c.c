/* CRC-32C: remainder of polynomial division over GF(2) by 0x1EDC6F41 (reflected 0x82F63B78). */
#include "phoenix.h"

static uint32_t T[256];
static int      ready;

static void build(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        T[i] = c;
    }
    ready = 1;
}

uint32_t crc32c(uint32_t crc, const void *buf, size_t len)
{
    if (!ready) build();
    const uint8_t *p = buf;
    crc = ~crc;
    while (len--) crc = T[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}
