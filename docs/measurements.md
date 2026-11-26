# Measurements

Everything here was measured on the target machine. The machine was first
built as RV32I and run by the distro curl (2026-11-24/25). On 2026-11-26 the
owner approved the M extension and a static curl; both sets of numbers are
kept below so the effect of each change is visible.

## Host (Phase 0)

| | |
|---|---|
| Distro | Ubuntu 26.04.1 LTS |
| Kernel | 7.0.0-43-generic (KVM guest) |
| CPU | 24 × Intel Xeon E5-2650 v4 @ 2.20 GHz (1 thread per core) |
| RAM | 60 GiB, no swap |
| System curl | 8.18.0 (Ubuntu package 8.18.0-1ubuntu2.8), OpenSSL 3.5.5, 33 shared libraries |
| Machine's curl | upstream 8.18.0, static, `file://` only (`scripts/build-curl.sh`), 1.6 MB, sha256 `b91b01baa9856e6afd271e9ad18e4a1f69882c9a8e09a0d5fce1cfef67e0a1f5` |
| Toolchain | clang 21.1.8, lld, picolibc 1.8.10 (rv32im/ilp32), libgcc 14.2.0 (rv32im/ilp32) |

## Cost of one curl process

From `scripts/probe-curl.sh` (400 sequential runs each, machine otherwise
idle, 2026-11-26; `docs/curl-primitives.md`). Earlier runs gave 10.9–13.4 ms
for the distro curl and 1.7 ms for the machine's curl:

| What | distro curl, ms | machine's curl, ms |
|---|---|---|
| fork+exec of `/bin/true` from bash | 1.39 | 1.39 |
| `curl -q -K cfg` with one file:// transfer | 9.57 | 1.53 |
| same with 100 chained `--expand-variable @file` lookups | 10.71 | 2.38 |

One lookup costs about 9–11 µs with either binary. The distro binary's
start-up is mostly loading its 33 shared libraries (143 `mmap`s, 3,733
relocations) and initialising OpenSSL. The static binary starts barely
slower than `/bin/true`, so a step is now mostly fork+exec plus the lookups.

Both binaries pass all 28 probes.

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
page cache and slab above it are reclaimable. The live machine (2.40M files)
uses 85 MiB of RAM for its zram device.

## DOOM on the reference emulator (Phase 1)

Build: doomgeneric (commit e257a09), `-O2`, zone 1 MiB, heap 384 KiB, stack
32 KiB, `screenblocks` 10, detail high (DOOM's defaults), `-singletics`.
Runs: `refemu` for 300 frames (`out/ref300m.stats`, RV32I: `out/ref300b.stats`)
and 8,000 frames, the whole demo cycle (`out/long-m.stats`, RV32I:
`out/long2.stats`).

| instructions | RV32I | RV32IM |
|---|---|---|
| Boot, up to the first frame | 15,061,192 | 10,730,826 |
| Title screen frame (frames 1–170) | 341,253 on average | 339,519 |
| Frame 171 (DEMO1 level load + first wipe step) | 7,381,763 | 5,803,376 |
| Melt wipe (frames 172–211, all 40) | 4,087,833 in total | 2,915,078 |
| Gameplay frame (frames 212–7999), average | 2,230,969 | 1,236,980 |
| Gameplay frame, median / p90 / p99 / max | 2,265,831 / 2,924,551 / 3,498,016 / 7,640,123 | 1,256,400 / 1,498,270 / 1,674,266 / 6,129,805 |
| Boot + 300 frames | 257,137,352 | 174,834,973 |

The RV32IM build renders frames 0–299 byte-identical to the RV32I build.

RV32I: software multiply/divide (libgcc `__mulsi3`, `__muldi3`, `__udivsi3`,
`__divdi3`, …) was **31% of boot + 300 frames and 43.6% of the 8,000-frame
run**; `__muldi3` (DOOM's `FixedMul`) alone was 21.8%.

RV32IM: a gameplay frame has 7,648 M instructions on average, 1,256 of them
divides (`div`, `divu`, `rem`, `remu`). The only software division left is
`__divdi3` (64-bit division, for `FixedDiv`) at 0.56%, which libgcc
implements with shifts and subtractions even for RV32IM.
The profile is the renderer: `R_DrawColumn` 41.2%, `R_DrawSpan` 23.0%,
`R_RenderSegLoop` 7.9%.

Memory, over the 8,000-frame run (the same for both builds):

| | peak | configured | margin |
|---|---|---|---|
| Zone (bytes in non-free blocks) | 703,172 | 1,048,576 | +49% |
| malloc heap (sbrk) | 291,772 | 393,216 | +35% |
| Stack (lowest sp) | 1,344 (RV32I), 1,056 (RV32IM) | 32,768 | ×24 |

A build with the 1 MiB zone renders frames 0–299 byte-identical to the 6 MiB
build, and plays the whole 8,000-frame demo cycle without an error.
Virtual clock: `DG_SleepMs(1)` was called 71 times by frame 300: 30 times
during boot and once per frame in frames 171–211 (the melt wipe's
`I_Sleep(1)`). Each adds 1 ms of virtual time; in gameplay no sleeps occur,
so the clock advances exactly one tic per frame.

## Step simulator (Phase 2)

| | RV32I | RV32IM |
|---|---|---|
| Microcode files (tables + templates) | 629,157 + 43 | 764,341 + 51 |
| Bundle sha256 | `e927b5cb…f33473` | `c80e8bf5d0a8a2452fd34977606e96d440288dbc52a1e60820f93232ee749d19` |
| Boot + 300 frames, steps | 257,137,353 | 174,834,974 |
| Lookups per step (DOOM, boot + 300 frames) | 21.9 | 21.8 |
| Lockstep with the reference core | OK, 300/300 frames identical | OK, 300/300 frames identical (and identical to RV32I's) |
| Lockstep speed | ~175,000 steps/s (1,469 s) | ~170,600 steps/s (1,025 s) |

- **curl rounds per instruction: 1.** One curl process executes one
  instruction (fetch, decode, execute, next-pc, decode of the next
  instruction's kind) with 10–354 file lookups; a machine start adds one
  `boot` step.
- Lookups per M instruction: `mul` 38, `mulhu` 63, `mulhsu` 68, `mulh` 73,
  `divu`/`remu` 336, `rem` 350, `div` 354 (an `add` is 20).
- Lockstep compares the registers and pc after every instruction, every
  written word, all frames byte for byte, and the full memory at the end.
- rv32ui (40) and rv32um (8) pass in lockstep. `tests/mtest` (every M
  instruction on 724 operand pairs: 18 edge values against each other, 400
  random pairs including small divisors) passes in lockstep.
- Speed: the target was 1,000,000 steps/s; not reached. The time goes to
  cache and TLB misses walking a ~2.4 million-entry in-memory file tree;
  see `sim/curlsim.c` for what was done (trie with direct indexing of hex
  names, inline small files, huge pages).

**Projected time per frame**, at the 1.82 ms per step measured on DOOM
gameplay with the machine's curl: gameplay frame (1.24M instructions)
**about 37 minutes**, p99 frame 51 minutes, frame 171 (the first curl frame
at the default handoff) **2.9 hours**, the 40 melt frames 1.5 hours in
total. (RV32I with the distro curl at 13.4 ms per step: 8.3 hours, 13 hours,
27 hours and 15 hours.)

## Real curl (Phase 3)

| Test | Result | ms per curl step |
|---|---|---|
| rv32ui + rv32um, 48 programs, 14,514 steps with the demo (`tests/run-curl.sh`), machine's curl | 48/48 final states identical to the simulator | 2.62 on rv32ui (distro curl, RV32I: 14.70) |
| demo program (`tests/demo`), 714 steps (1,330 on RV32I), 2 frames | state and both frames identical | – (two frame copies dominate) |
| `tests/mtest`, 39,127 steps, 5,792 M instructions, machine's curl | final state identical to the simulator | 4.18 (M-heavy) |
| DOOM gameplay: 20,000 steps from the state at step 150,000,000 (frame 278) with the machine's curl, then 5,000 with the distro curl | final state identical to the simulator's at step 150,025,000 | **1.82** machine's curl, **9.25** distro curl |
| Template fuzzing (`tools/fuzz.py`), every template incl. fault cases | RV32I: 1,953/1,953 with the distro curl and with the machine's curl. RV32IM: 2,353/2,353 (50 per M instruction) with the machine's curl | – |
| Snapshot spot checks (`curlsim --spot`), 200 moments in boot + 300 frames, 50 steps each | RV32I, distro curl: 200/200. RV32IM, machine's curl: 200/200 (`out/spot200m.log`) | – |

Several of these ran while simulator jobs used other cores, so the live
run's own rate (shown on the page and by `./curlmachine status`) is the
figure to trust.

## Live run (Phase 6)

Started 2026-11-26 09:37 from the frame-171 handoff (step 68,449,071,
state sha256 `93438943…`), static curl, RV32IM.

| | |
|---|---|
| Checkpoint/restore during the run | checkpoint at step 23,744 (57 MB, 56 s); its state hash matched the simulator's at that step; `restore --force` took 3 m 21 s and the run continued from step 23,744 |
| Frame 171, the first frame computed by curl | 5,803,376 steps, finished 13:35:34; sha256 `4c6880e9…a57c` **matches the simulator** |
| Live rate | 390–445 steps/s (about 2.3–2.6 ms per step) on a level load with cold WAD reads |
