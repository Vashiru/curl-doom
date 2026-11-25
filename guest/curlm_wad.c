/* curlm_wad.c: the WAD "file" is read-only memory at CURLM_WAD_BASE.
 *
 * Replaces w_file_stdc.c and keeps its symbol name, so w_file.c needs no
 * change. The file is "mapped", so W_CacheLumpNum hands out pointers into
 * the WAD region instead of copying lumps into the zone. */
#include <stdint.h>
#include <string.h>

#include "curlm.h"
#include "w_file.h"

int curlm_is_wad(const char *path);

extern wad_file_class_t stdc_wad_file;
static wad_file_t memwad;

static wad_file_t *mem_open(char *path)
{
    if (!curlm_is_wad(path))
        return NULL;
    memwad.file_class = &stdc_wad_file;
    memwad.mapped = (byte *)CURLM_WAD_BASE;
    memwad.length = *(volatile uint32_t *)(CURLM_IO_BASE + CURLM_IO_WAD_SIZE);
    return &memwad;
}

static void mem_close(wad_file_t *wad) { (void)wad; }

static size_t mem_read(wad_file_t *wad, unsigned int offset, void *buffer, size_t len)
{
    if (offset >= wad->length)
        return 0;
    if (len > wad->length - offset)
        len = wad->length - offset;
    memcpy(buffer, wad->mapped + offset, len);
    return len;
}

wad_file_class_t stdc_wad_file = { mem_open, mem_close, mem_read };
