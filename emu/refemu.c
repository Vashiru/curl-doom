/* refemu: the reference RV32I emulator for the curl machine.
 *
 *   refemu [--wad doom1.wad] [--frames N] [--out DIR] [--stats FILE]
 *          [--console] [--test] prog.elf
 *
 * --test     riscv-tests mode: ebreak ends the run, pass iff gp == 1.
 * --out DIR  write every frame as DIR/<8 hex digits>.hex (machine format).
 * --stats    per-frame instruction counts and a profile of hot functions.
 * --console  copy the guest's console to stderr.
 */
#include "machine.h"

#include <errno.h>
#include <sys/stat.h>
#include <time.h>

static const char *MULDIV[] = {
    "__mulsi3", "__muldi3", "__divsi3", "__udivsi3", "__modsi3", "__umodsi3",
    "__divdi3", "__udivdi3", "__moddi3", "__umoddi3", NULL,
};

int main(int argc, char **argv)
{
    const char *wad = NULL, *out = NULL, *stats = NULL, *elf = NULL;
    long max_frames = -1;
    int test = 0, console = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--wad") && i + 1 < argc) wad = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) max_frames = atol(argv[++i]);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--stats") && i + 1 < argc) stats = argv[++i];
        else if (!strcmp(argv[i], "--test")) test = 1;
        else if (!strcmp(argv[i], "--console")) console = 1;
        else if (argv[i][0] != '-' && !elf) elf = argv[i];
        else {
            fprintf(stderr, "usage: refemu [--wad W] [--frames N] [--out DIR] [--stats F] [--console] [--test] prog.elf\n");
            return 2;
        }
    }
    if (!elf) {
        fprintf(stderr, "refemu: no program\n");
        return 2;
    }
    struct image im;
    static struct rv32 c;
    image_load_elf(&im, elf);
    machine_init(&c, &im, wad);
    if (out && mkdir(out, 0755) && errno != EEXIST) {
        perror(out);
        return 1;
    }

    /* Profile: one counter per text word. */
    uint32_t text_lo = CURLM_RAM_BASE, text_hi = image_sym(&im, "__ram_end");
    uint64_t *prof = stats ? calloc((text_hi - text_lo) / 4, sizeof *prof) : NULL;
    uint32_t md_lo[16], md_hi[16];
    int nmd = 0;
    for (int k = 0; MULDIV[k]; k++) {
        uint32_t a = image_sym(&im, MULDIV[k]);
        if (!a)
            continue;
        /* end = next symbol after it */
        uint32_t end = 0xffffffffu;
        for (int s = 0; s < im.nsyms; s++)
            if (im.syms[s].addr > a && im.syms[s].addr < end)
                end = im.syms[s].addr;
        md_lo[nmd] = a;
        md_hi[nmd++] = end;
    }
    FILE *sf = stats ? fopen(stats, "w") : NULL;
    if (sf)
        fprintf(sf, "# frame icount muldiv_icount zone_used zone_peak sleeps stack_low heap_used m_icount div_icount\n");

    uint32_t con_addr = CURLM_IO_BASE + CURLM_IO_CONSOLE;
    uint32_t sp_min = 0xffffffffu;
    uint64_t frame_start = 0, md_total = 0, md_frame = 0, boot_icount = 0, m_start = 0, d_start = 0;
    long frames = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int rc = 0;
    for (;;) {
        uint32_t pc = c.pc;
        int r = rv_step(&c);
        if (c.x[2] < sp_min)
            sp_min = c.x[2];
        if (prof && pc - text_lo < text_hi - text_lo) {
            prof[(pc - text_lo) / 4]++;
            for (int k = 0; k < nmd; k++)
                if (pc >= md_lo[k] && pc < md_hi[k]) {
                    md_frame++;
                    break;
                }
        }
        if (c.st_n && c.st_addr == con_addr && console)
            fputc(rv_load32(&c, con_addr) & 0xff, stderr);
        if (r == RV_OK)
            continue;
        if (r == RV_FAULT) {
            fprintf(stderr, "refemu: FAULT after %llu instructions: %s (in %s)\n",
                    (unsigned long long)c.icount, c.fault, image_func(&im, pc));
            rc = 3;
            break;
        }
        if (r == RV_EBREAK) {
            if (test) {
                rc = c.x[3] == 1 ? 0 : 1;
                if (rc)
                    fprintf(stderr, "refemu: test FAILED (gp=%u, test %u)\n", c.x[3], c.x[3] >> 1);
            } else {
                rc = (int)rv_load32(&c, CURLM_IO_BASE + CURLM_IO_STATUS);
                fprintf(stderr, "refemu: halted with status %d after %llu instructions\n", rc,
                        (unsigned long long)c.icount);
            }
            break;
        }
        /* RV_ECALL: frame ready */
        uint32_t n = rv_load32(&c, CURLM_IO_BASE + CURLM_IO_FRAME);
        if (frames == 0)
            boot_icount = c.icount;
        if (out) {
            char path[4096];
            snprintf(path, sizeof path, "%s/%08x.hex", out, n);
            write_frame_hex(&c, path);
        }
        if (sf)
            fprintf(sf, "%u %llu %llu %u %u %u %08x %u %llu %llu\n", n, (unsigned long long)(c.icount - frame_start),
                    (unsigned long long)md_frame, rv_load32(&c, CURLM_IO_BASE + CURLM_IO_ZONE_USED),
                    rv_load32(&c, CURLM_IO_BASE + CURLM_IO_ZONE_PEAK),
                    rv_load32(&c, CURLM_IO_BASE + CURLM_IO_SLEEPS),
                    rv_load32(&c, CURLM_IO_BASE + CURLM_IO_STACK_LOW),
                    rv_load32(&c, CURLM_IO_BASE + CURLM_IO_HEAP_USED),
                    (unsigned long long)(c.mcount - m_start), (unsigned long long)(c.dcount - d_start));
        m_start = c.mcount;
        d_start = c.dcount;
        md_total += md_frame;
        md_frame = 0;
        frame_start = c.icount;
        frames++;
        if (max_frames >= 0 && frames >= max_frames)
            break;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    fprintf(stderr, "refemu: %llu instructions, %ld frames, %.2f s (%.0f MIPS)\n",
            (unsigned long long)c.icount, frames, secs, c.icount / secs / 1e6);
    if (sf) {
        md_total += md_frame;
        fprintf(sf, "# total_icount %llu\n# frames %ld\n# icount_before_first_frame %llu\n# muldiv_icount %llu\n# m_icount %llu\n# div_icount %llu\n# stack_top %08x\n# sp_min %08x\n# stack_used %u\n",
                (unsigned long long)c.icount, frames, (unsigned long long)boot_icount,
                (unsigned long long)md_total, (unsigned long long)c.mcount, (unsigned long long)c.dcount, image_sym(&im, "__stack_top"), sp_min,
                image_sym(&im, "__stack_top") - sp_min);
        /* aggregate the profile by function */
        struct { const char *name; uint64_t n; } agg[4096];
        int na = 0;
        for (uint32_t i = 0; i < (text_hi - text_lo) / 4; i++) {
            if (!prof[i])
                continue;
            const char *fn = image_func(&im, text_lo + 4 * i);
            int k;
            for (k = 0; k < na && agg[k].name != fn; k++)
                ;
            if (k == na) {
                if (na == 4096)
                    continue;
                agg[na].name = fn;
                agg[na++].n = 0;
            }
            agg[k].n += prof[i];
        }
        for (int i = 0; i < na; i++)
            for (int j = i + 1; j < na; j++)
                if (agg[j].n > agg[i].n) {
                    __typeof__(agg[0]) t = agg[i];
                    agg[i] = agg[j];
                    agg[j] = t;
                }
        fprintf(sf, "# profile (function, instructions, share)\n");
        for (int i = 0; i < na && i < 40; i++)
            fprintf(sf, "# %-28s %14llu %6.2f%%\n", agg[i].name, (unsigned long long)agg[i].n,
                    100.0 * agg[i].n / c.icount);
        fclose(sf);
    }
    return rc;
}
