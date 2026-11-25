/* curlm.h: the machine's fixed memory map.
 *
 * Shared by the guest (platform layer), the reference emulator, the loader,
 * the table/template generator and the frame tools. Change it in one place.
 *
 * Regions (every word in them exists as a file in the real machine):
 *   IO   0x10000000  small block of fixed words, palette, framebuffer  (rw)
 *   WAD  0x40000000  doom1.wad, read-only
 *   RAM  0x80000000  program (text, rodata, data, bss), heap, stack    (rw)
 *
 * Special instructions (the only "system calls"):
 *   ecall   frame ready: frame number is in IO_FRAME, pixels at FB, palette at PAL
 *   ebreak  halt: exit code in IO_STATUS
 */
#ifndef CURLM_H
#define CURLM_H

#define CURLM_IO_BASE      0x10000000u
#define CURLM_IO_FRAME     0x00u  /* frames shown so far; frame n is shown while this reads n */
#define CURLM_IO_CONSOLE   0x04u  /* guest writes one character per store (debug console) */
#define CURLM_IO_ZONE_USED 0x08u  /* bytes in non-free zone blocks */
#define CURLM_IO_ZONE_PEAK 0x0cu  /* high-water mark of ZONE_USED */
#define CURLM_IO_SLEPT_MS  0x10u  /* virtual ms added by DG_SleepMs */
#define CURLM_IO_SLEEPS    0x14u  /* number of DG_SleepMs calls */
#define CURLM_IO_WAD_SIZE  0x18u  /* set by the loader: doom1.wad length in bytes */
#define CURLM_IO_STATUS    0x1cu  /* exit code written just before ebreak */
#define CURLM_IO_STACK_LOW 0x20u  /* lowest sp seen at frame boundaries (debug) */
#define CURLM_IO_HEAP_USED 0x24u  /* bytes handed out by sbrk (malloc's heap) */

#define CURLM_PAL_BASE     0x10000400u  /* 256 x RGB, 768 bytes, gamma applied */
#define CURLM_PAL_BYTES    768u
#define CURLM_FB_BASE      0x10001000u  /* 320x200 8-bit indexed */
#define CURLM_FB_BYTES     64000u
#define CURLM_IO_BYTES     0x11000u     /* whole IO region, through the end of FB */

#define CURLM_WAD_BASE     0x40000000u
#define CURLM_RAM_BASE     0x80000000u

#endif
