# Measurements

Everything here was measured on the target machine. Earlier Mac numbers are
not used anywhere.

## Host (Phase 0)

| | |
|---|---|
| Distro | Ubuntu 26.04.1 LTS |
| Kernel | 7.0.0-43-generic (KVM guest) |
| CPU | 24 × Intel Xeon E5-2650 v4 @ 2.20 GHz (1 thread per core) |
| RAM | 60 GiB, no swap |
| curl | 8.18.0 (Ubuntu package 8.18.0-1ubuntu2.8), OpenSSL 3.5.5, 33 shared libraries |
| Toolchain | clang 21.1.8, lld, picolibc 1.8.10 (rv32i/ilp32), libgcc 14.2.0 (rv32i/ilp32) |

The distro's curl is new enough (the design needs 8.12+ for byte ranges on
variables), so no curl build is pinned.

## Cost of one curl process (Phase 0)

From `scripts/probe-curl.sh` (400 sequential runs; see `docs/curl-primitives.md`):

| What | ms |
|---|---|
| fork+exec of `/bin/true` from bash | 1.59 |
| `curl -q -K cfg` with one file:// transfer | 13.39 |
| same with 100 chained `--expand-variable @file` lookups | 15.24 |

One lookup costs ~10–20 µs; process start dominates. `strace`/`LD_DEBUG`
show the start-up is mostly loading curl's 33 shared libraries (143 `mmap`s,
3,733 relocations). A static, file://-only curl would start several times
faster; that would mean switching curl, so it has not been done.

## Storage cost per file (Phase 0, `scripts/measure-storage.sh`)

1,000,000 files of 8 bytes, 256 per leaf directory, measured 2026-11-25.

- *device*: bytes per file the storage itself holds (zram: `mm_stat` mem_used; brd: ext4 blocks
  in use plus the whole inode table, since brd keeps every written page; tmpfs: Shmem + Slab
  that survive `drop_caches`).
- *Shmem / Slab / page cache*: growth per file with every file freshly written and read once.
  Slab (inodes, dentries) and page cache are reclaimable on ext4 but not on tmpfs.
- *Slab after drop*: what stays in slab after `drop_caches`.

| Storage | device B/file | Shmem B/file | Slab B/file | page cache B/file | Slab after drop | create s | notes |
|---|---|---|---|---|---|---|---|
| tmpfs | 4993 | 4096 | 1097 | 1003 | 897 | 19.4 | pages + inodes cannot be dropped; curl lookup (warm cache) 8.4 µs |
| ext4 inline_data on brd | 528 | 134 | 1361 | 5718 | 13 | 43.7 | blocks in use 15 MiB + inode table 488 MiB (2,000,864 inodes, 2× the files); lookup 12.7 µs |
| ext4 inline_data on zram (zstd) | 43 | 0 | 1540 | 6221 | 2 | 45.1 | zram 329 MiB of data → 41 MiB of RAM; lookup 12.7 µs |

Warm-cache lookup speed is the same within noise (an earlier run gave brd 8.0,
zram 23.5, tmpfs 8.5 µs). **Chosen: ext4 with inline_data on zram**: 43 B per file
of RAM that cannot be given back, against 528 B (brd) and ~5 KB (tmpfs). The
page cache and slab above it are reclaimable. The live machine (2.25M files)
uses about 60 MiB of zram.

## DOOM on the reference emulator (Phase 1)

Build: doomgeneric (commit e257a09), RV32I, `-O2`, zone 1 MiB, heap 384 KiB,
stack 32 KiB, `screenblocks` 10, detail high (DOOM's defaults), `-singletics`.
Runs: `refemu` for 300 frames (`out/ref300b.stats`) and 8,000 frames
(`out/long2.stats`, the whole demo cycle).

| | instructions |
|---|---|
| Boot, up to the first frame | 15,061,192 |
| Title screen frame (frames 1–170) | 341,253 on average |
| Frame 171 (DEMO1 level load + first wipe step) | 7,381,763 |
| Melt wipe (frames 172–211, all 40) | 4,087,833 in total |
| Gameplay frame, average over 7,517 frames | 2,301,392 |
| Gameplay frame, median / p90 / p99 / max | 2,248,816 / 2,918,229 / 3,495,184 / 7,640,123 (level load) |
| Boot + 300 frames | 257,137,352 |

Software multiply/divide (libgcc `__mulsi3`, `__muldi3`, `__udivsi3`, `__divdi3`, …):
**31% of boot + 300 frames, 43.6% of the 8,000-frame run**. Top of the
8,000-frame profile: `R_DrawColumn` 23.3%, `__muldi3` 21.8%, `__mulsi3` 13.9%,
`R_DrawSpan` 12.8%, `__udivsi3` 6.9%. `__muldi3` is DOOM's `FixedMul`. So
software multiply is the single largest cost; the M extension (as lookups) is
the obvious lever, and is left as a decision for the owner.

Memory, over the 8,000-frame run:

| | peak | configured | margin |
|---|---|---|---|
| Zone (bytes in non-free blocks) | 703,172 | 1,048,576 | +49% |
| malloc heap (sbrk) | 291,772 | 393,216 | +35% |
| Stack (lowest sp) | 1,344 | 32,768 | ×24 |

A build with the 1 MiB zone renders frames 0–299 byte-identical to the 6 MiB
build, and plays the whole 8,000-frame demo cycle without an error.
Virtual clock: `DG_SleepMs(1)` was called 71 times by frame 300: 30 times
during boot and once per frame in frames 171–211 (the melt wipe's
`I_Sleep(1)`). Each adds 1 ms of virtual time; in gameplay no sleeps occur,
so the clock advances exactly one tic per frame.

## Step simulator (Phase 2)

Microcode: 629,157 table files + 43 templates, bundle sha256
`e927b5cb4673ddd4ed31aae4f7e98704099fbfb22f71778350091257def33473`.

- **curl rounds per instruction: 1.** One curl process executes one RV32I
  instruction (fetch, decode, execute, next-pc, decode of the next
  instruction's kind) with 10–27 file lookups; a machine start adds one
  `boot` step. Boot + 300 frames = 257,137,353 steps.
- Lookups per instruction (DOOM, boot + 300 frames): 21.9 on average
  (5.64 billion lookups / 257 million steps).
- rv32ui: 40/40 pass in lockstep. Boot + 300 frames in lockstep with the
  reference core: registers and pc compared after every instruction, every
  written word compared, full memory compared at the end, all 300 frames
  byte-identical. Wall time 1,469 s.
- Speed: **~175,000 steps/s** in lockstep, ~200,000 without (target was
  1,000,000; not reached). The time goes to cache and TLB misses walking a
  ~2.3 million-entry in-memory file tree; see `sim/curlsim.c` for what was
  done (trie with direct indexing of hex names, inline small files, huge
  pages).

**Projected time per frame** at 13.4 ms per curl process: gameplay frame
(2.30M instructions) **8.6 hours**; p99 frame 13 hours; frame 171 (the first
curl frame at the default handoff) 27 hours; the 40 melt frames 15 hours in
total. Well under the 3-day gate.

## Real curl (Phase 3)

| Test | Result | ms per curl step |
|---|---|---|
| rv32ui, 40 programs, 11,867 steps (`tests/run-curl.sh`) | 40/40 final states identical to the simulator | 14.70 (11.66 on `add` with the machine idle) |
| demo program (`tests/demo`), 1,330 steps, 2 frames | state and both frames identical | 15.56 |
| Template fuzzing (`tools/fuzz.py`), 1,953 one-step cases, every template, incl. 171 fault cases | 1,953/1,953 identical | – |
| Snapshot spot checks (`curlsim --spot`), 200 moments in boot + 300 frames, 50 steps each | see below | – |

The rv32ui and demo runs shared the machine with simulator runs on other
cores, so 13–15 ms per step is the realistic figure; the live run's own
rate is shown on the page.
