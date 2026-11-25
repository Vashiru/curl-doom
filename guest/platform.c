/* platform.c: doomgeneric platform layer for the curl machine.
 *
 * Everything the game needs from an OS, kept small and predictable:
 *   - no system calls; the only special instructions are ecall (frame ready)
 *     and ebreak (halt), see curlm.h
 *   - a virtual clock: one game tic per frame shown, plus whatever
 *     DG_SleepMs asks for (counted in IO_SLEPT_MS so it is visible)
 *   - no input: the title loop plays the demos
 *   - doom1.wad is memory at CURLM_WAD_BASE; "files" are only that
 *   - stdout/stderr go to the IO_CONSOLE word, one store per character
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "curlm.h"
#include "doomgeneric.h"

#define IO(off) (*(volatile uint32_t *)(CURLM_IO_BASE + (off)))

__attribute__((noreturn)) static void halt(int code)
{
    IO(CURLM_IO_STATUS) = (uint32_t)code;
    for (;;)
        __asm__ volatile("ebreak" ::: "memory");
}

/* ---- console ----------------------------------------------------------- */

static int con_putc(char c, FILE *f)
{
    (void)f;
    IO(CURLM_IO_CONSOLE) = (unsigned char)c;
    return (unsigned char)c;
}

static FILE con = FDEV_SETUP_STREAM(con_putc, NULL, NULL, _FDEV_SETUP_WRITE);
FILE *const stdin = &con;
FILE *const stdout = &con;
FILE *const stderr = &con;

/* ---- the few libc hooks picolibc wants --------------------------------- */

int curlm_is_wad(const char *path)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    return strcmp(base, "doom1.wad") == 0;
}

/* fopen() goes through open(). Only doom1.wad "exists"; it is never read
 * through this path (the WAD file class maps it), so read() returns EOF. */
int open(const char *path, int flags, ...)
{
    (void)flags;
    if (curlm_is_wad(path))
        return 3;
    errno = ENOENT;
    return -1;
}
int close(int fd) { (void)fd; return 0; }
ssize_t read(int fd, void *buf, size_t n) { (void)fd; (void)buf; (void)n; return 0; }
ssize_t write(int fd, const void *buf, size_t n) { (void)fd; (void)buf; errno = EBADF; return n ? -1 : 0; }
off_t lseek(int fd, off_t off, int whence) { (void)fd; (void)off; (void)whence; return 0; }
int unlink(const char *path) { (void)path; errno = ENOENT; return -1; }
int mkdir(const char *path, mode_t mode) { (void)path; (void)mode; errno = EROFS; return -1; }
int rename(const char *a, const char *b) { (void)a; (void)b; errno = EROFS; return -1; }
int remove(const char *path) { (void)path; errno = ENOENT; return -1; }
int fstat(int fd, struct stat *st) { (void)fd; memset(st, 0, sizeof *st); return 0; }
int stat(const char *path, struct stat *st) { (void)path; (void)st; errno = ENOENT; return -1; }
char *getenv(const char *name) { (void)name; return NULL; }
int system(const char *cmd) { (void)cmd; return -1; }

__attribute__((noreturn)) void _exit(int code) { halt(code); }

/* malloc's heap: a fixed region from the linker script. */
extern char __heap_start[], __heap_end[];
static char *brk_ptr = __heap_start;
void *sbrk(ptrdiff_t incr)
{
    char *old = brk_ptr;
    if (incr < 0 || __heap_end - brk_ptr < incr) {
        errno = ENOMEM;
        return (void *)-1;
    }
    brk_ptr += incr;
    IO(CURLM_IO_HEAP_USED) = (uint32_t)(brk_ptr - __heap_start);
    return old;
}

/* ---- zone accounting (hooked into z_zone.c by the patch) --------------- */

void curlm_zone_note(int delta)
{
    uint32_t used = IO(CURLM_IO_ZONE_USED) + (uint32_t)delta;
    IO(CURLM_IO_ZONE_USED) = used;
    if (used > IO(CURLM_IO_ZONE_PEAK))
        IO(CURLM_IO_ZONE_PEAK) = used;
}

/* ---- doomgeneric interface ---------------------------------------------- */

void DG_Init(void) {}

void DG_DrawFrame(void)
{
    uint32_t sp;
    __asm__ volatile("mv %0, sp" : "=r"(sp));
    if (IO(CURLM_IO_STACK_LOW) == 0 || sp < IO(CURLM_IO_STACK_LOW))
        IO(CURLM_IO_STACK_LOW) = sp;
    /* Frame IO_FRAME is complete in FB/PAL. */
    __asm__ volatile("ecall" ::: "memory");
    IO(CURLM_IO_FRAME) = IO(CURLM_IO_FRAME) + 1;
}

/* One tic (1/35 s) per frame shown, rounded up so that
 * I_GetTime() = ms * 35 / 1000 equals the frame count exactly. */
uint32_t DG_GetTicksMs(void)
{
    return (IO(CURLM_IO_FRAME) * 1000u + 34u) / 35u + IO(CURLM_IO_SLEPT_MS);
}

void DG_SleepMs(uint32_t ms)
{
    IO(CURLM_IO_SLEPT_MS) = IO(CURLM_IO_SLEPT_MS) + ms;
    IO(CURLM_IO_SLEEPS) = IO(CURLM_IO_SLEEPS) + 1;
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    (void)pressed;
    (void)key;
    return 0;
}

void DG_SetWindowTitle(const char *title) { (void)title; }

int main(void)
{
    static char *argv[] = {
        "doom", "-iwad", "doom1.wad", "-singletics", "-nosound", "-nomusic", "-nosfx", NULL,
    };
    doomgeneric_Create(7, argv);
    for (;;)
        doomgeneric_Tick();
}
