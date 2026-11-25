/* machine.h: build the initial machine from an ELF (and optionally the WAD).
 * Used by the reference emulator, the lockstep tester and the state writer,
 * so all of them start from byte-identical memory. */
#ifndef MACHINE_H
#define MACHINE_H

#include <elf.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rv32.h"

struct sym {
    uint32_t addr;
    const char *name;
};

struct image {
    uint8_t *elf;
    size_t elf_len;
    uint32_t entry, ram_end;
    struct sym *syms;
    int nsyms;
    uint32_t wad_size;
};

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(n ? n : 1);
    if (fread(p, 1, n, f) != (size_t)n) {
        perror(path);
        exit(1);
    }
    fclose(f);
    *len = n;
    return p;
}

static int symcmp(const void *a, const void *b)
{
    const struct sym *x = a, *y = b;
    return x->addr < y->addr ? -1 : x->addr > y->addr;
}

static uint32_t image_sym(struct image *im, const char *name)
{
    for (int i = 0; i < im->nsyms; i++)
        if (!strcmp(im->syms[i].name, name))
            return im->syms[i].addr;
    return 0;
}

/* Name of the function containing pc (last symbol at or below it). */
static const char *image_func(struct image *im, uint32_t pc)
{
    int lo = 0, hi = im->nsyms - 1, best = -1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (im->syms[m].addr <= pc) {
            best = m;
            lo = m + 1;
        } else
            hi = m - 1;
    }
    return best < 0 ? "?" : im->syms[best].name;
}

static void image_load_elf(struct image *im, const char *path)
{
    memset(im, 0, sizeof *im);
    im->elf = slurp(path, &im->elf_len);
    Elf32_Ehdr *eh = (Elf32_Ehdr *)im->elf;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS32 || eh->e_machine != EM_RISCV) {
        fprintf(stderr, "%s: not an RV32 ELF\n", path);
        exit(1);
    }
    im->entry = eh->e_entry;
    Elf32_Shdr *sh = (Elf32_Shdr *)(im->elf + eh->e_shoff);
    for (int i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type != SHT_SYMTAB)
            continue;
        Elf32_Sym *st = (Elf32_Sym *)(im->elf + sh[i].sh_offset);
        const char *strs = (const char *)(im->elf + sh[sh[i].sh_link].sh_offset);
        int n = sh[i].sh_size / sizeof(Elf32_Sym);
        im->syms = calloc(n, sizeof *im->syms);
        for (int k = 0; k < n; k++) {
            int type = ELF32_ST_TYPE(st[k].st_info);
            const char *nm = strs + st[k].st_name;
            if (!*nm || type == STT_SECTION || type == STT_FILE)
                continue;
            if (!strcmp(nm, "__ram_end"))
                im->ram_end = st[k].st_value;
            if (type != STT_FUNC && type != STT_NOTYPE)
                continue;
            if (nm[0] == '.' || (nm[0] == '$'))
                continue;
            im->syms[im->nsyms].addr = st[k].st_value;
            im->syms[im->nsyms].name = nm;
            im->nsyms++;
        }
        qsort(im->syms, im->nsyms, sizeof *im->syms, symcmp);
    }
    if (!im->ram_end) {
        fprintf(stderr, "%s: no __ram_end symbol\n", path);
        exit(1);
    }
}

/* Regions: IO, WAD (if given), RAM. Loader also sets IO_WAD_SIZE. */
static void machine_init(struct rv32 *c, struct image *im, const char *wad_path)
{
    memset(c, 0, sizeof *c);
    rv_add_region(c, CURLM_IO_BASE, CURLM_IO_BYTES, 1);
    if (wad_path) {
        size_t n;
        uint8_t *w = slurp(wad_path, &n);
        rv_add_region(c, CURLM_WAD_BASE, (uint32_t)n, 0);
        memcpy(c->reg[c->nreg - 1].mem, w, n);
        free(w);
        im->wad_size = (uint32_t)n;
        rv_store32(c, CURLM_IO_BASE + CURLM_IO_WAD_SIZE, (uint32_t)n);
    }
    rv_add_region(c, CURLM_RAM_BASE, im->ram_end - CURLM_RAM_BASE, 1);
    Elf32_Ehdr *eh = (Elf32_Ehdr *)im->elf;
    Elf32_Phdr *ph = (Elf32_Phdr *)(im->elf + eh->e_phoff);
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD || !ph[i].p_filesz)
            continue;
        uint8_t *dst = rv_ptr(c, ph[i].p_paddr, ph[i].p_filesz);
        if (!dst) {
            fprintf(stderr, "segment %08x+%x outside RAM\n", ph[i].p_paddr, ph[i].p_filesz);
            exit(1);
        }
        memcpy(dst, im->elf + ph[i].p_offset, ph[i].p_filesz);
    }
    c->pc = im->entry;
}

/* The frame file format: the framebuffer then the palette, as words of
 * 8 lowercase hex digits (most significant first), no separators. This is
 * exactly the concatenation of the word files the curl machine copies. */
static void write_frame_hex(struct rv32 *c, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(1);
    }
    for (uint32_t a = CURLM_FB_BASE; a < CURLM_FB_BASE + CURLM_FB_BYTES; a += 4)
        fprintf(f, "%08x", rv_load32(c, a));
    for (uint32_t a = CURLM_PAL_BASE; a < CURLM_PAL_BASE + CURLM_PAL_BYTES; a += 4)
        fprintf(f, "%08x", rv_load32(c, a));
    fclose(f);
}

#endif
