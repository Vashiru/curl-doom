"""Memory map constants, read from guest/curlm.h (the single source)."""
import os
import re

_H = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "guest", "curlm.h")
_C = {m.group(1): int(m.group(2), 16)
      for m in re.finditer(r"#define CURLM_(\w+)\s+0x([0-9a-fA-F]+)u", open(_H).read())}
_C.update({m.group(1): int(m.group(2))
           for m in re.finditer(r"#define CURLM_(\w+)\s+(\d+)u", open(_H).read())})

IO_BASE, IO_BYTES = _C["IO_BASE"], _C["IO_BYTES"]
IO_FRAME = _C["IO_FRAME"]
FB_BASE, FB_BYTES = _C["FB_BASE"], _C["FB_BYTES"]
PAL_BASE, PAL_BYTES = _C["PAL_BASE"], _C["PAL_BYTES"]
WAD_BASE, RAM_BASE = _C["WAD_BASE"], _C["RAM_BASE"]


def mempath(addr):
    """File path of the memory word containing addr (must be aligned)."""
    assert addr % 4 == 0
    return "mem/%02x/%02x/%02x/%02x" % (addr >> 24, (addr >> 16) & 255, (addr >> 8) & 255, addr & 255)
