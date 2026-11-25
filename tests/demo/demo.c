/* demo.c: a small guest program for full runs on real curl.
 *
 * Exercises what DOOM needs, in a few thousand instructions: byte, halfword
 * and word stores and loads, software multiply and divide (libgcc), calls,
 * the frame-ready instruction (two frames) and halt with a computed status.
 * Uses the same memory map and crt0 as the DOOM build. */
#include <stdint.h>

#include "curlm.h"

#define IO(off) (*(volatile uint32_t *)(CURLM_IO_BASE + (off)))
#define FB ((volatile uint8_t *)CURLM_FB_BASE)
#define PAL ((volatile uint8_t *)CURLM_PAL_BASE)

static void frame(void)
{
    __asm__ volatile("ecall" ::: "memory");
    IO(CURLM_IO_FRAME) = IO(CURLM_IO_FRAME) + 1;
}

static uint32_t mix(uint32_t a, uint32_t b) { return a * 2654435761u + b / 7u - (a % 5u); }

int main(void)
{
    /* a small palette: 16 colours, written as bytes */
    for (int i = 0; i < 16; i++) {
        PAL[3 * i + 0] = (uint8_t)(i * 17);
        PAL[3 * i + 1] = (uint8_t)(255 - i * 13);
        PAL[3 * i + 2] = (uint8_t)((i * i * 5) & 255);
    }
    /* frame 0: a 16x12 checker of colours in the top-left corner */
    for (int y = 0; y < 12; y++)
        for (int x = 0; x < 16; x++)
            FB[y * 320 + x] = (uint8_t)((x ^ y) & 15);
    frame();
    /* frame 1: overwrite with halfword stores and a multiply/divide pattern */
    volatile uint16_t *fb16 = (volatile uint16_t *)CURLM_FB_BASE;
    uint32_t h = 1;
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {
            h = mix(h, (uint32_t)(x * 31 + y));
            fb16[y * 160 + x] = (uint16_t)(((h >> 8) & 15) | (((h >> 20) & 15) << 8));
        }
    frame();
    /* status: signed division and a load-back checksum */
    int32_t s = 0;
    for (int i = 0; i < 12; i++)
        s += (int8_t)FB[i] - (int32_t)(h >> (i & 31)) / -3;
    return (int)((uint32_t)s % 1000u);
}
