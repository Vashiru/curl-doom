# Design

This is how curl 8.18 computes DOOM. One curl process executes one RV32IM
instruction (the base integer set plus multiply/divide). All the decisions
inside an instruction are file lookups whose paths are built from machine
state.

The machine's curl is upstream curl 8.18.0, the version Ubuntu ships, built
from the signature-checked release tarball as a static binary with only
`file://` (`scripts/build-curl.sh`, output `build/curl/curl`). The system's
`/usr/bin/curl` is not touched, and it runs the same machine identically
(same probes, tests and fuzz cases), about 5× slower, because most of its
start-up is loading 33 shared libraries. See "The machine's curl" below.

## The step

The driver runs `curl -q -K next.cfg` in a loop, in the machine root. A
step template (`tpl/k/<kind>.cfg`, one per instruction kind) does all of
this in one process:

1. **Fetch.** Read `cpu/pc` (8 hex digits), slice it into four bytes, read
   the instruction word `mem/P3/P2/P1/P0`, slice it into eight hex digits
   `h0`…`h7` (most significant first).
2. **Decode fields.** Register numbers and immediates come from small
   tables keyed by pairs of those digits (`lut/reg/{{h3}}{{h4}}` is rs1).
3. **Execute.** Byte-wise table lookups: `lut/adc/{{carry}}/{{a}}/{{b}}`
   holds carry and sum (`"1fe"`), sliced into the two fields; the carry
   feeds the next byte's lookup. Shifts are a nibble-granular byte slice of
   the operand (the range comes from a table) followed by 4-bit funnel
   lookups. Compares are four byte compares folded by one table.
4. **Next pc.** pc+4 from `lut/inc4` and `lut/inc`; branches compute both
   candidates and pick one by slicing `FALLTHROUGH‖TARGET` with a range that
   a table returned (`"0-7"` or `"8-15"`).
5. **Next kind.** Read the next instruction word and walk a 4-step decoder
   automaton over its bytes: `lut/dfa/{{state}}/{{byte}}`. The final state
   is the next template's name (`add`, `lw`, `illegal`, …).
6. **Commit.** One transfer copies `tpl/k/<next kind>.cfg` to `next.cfg`
   (this is how curl chooses the next step), then one `--write-out` writes
   the results: `%output{cpu/r/05}0000002a%output{cpu/pc}80001238`.

curl reads its whole config, evaluating every variable, before the transfer
starts, and the write-out runs after it. Because every variable is a copy,
a template may read a word and write the same word back (byte stores do).

An `add` makes 20 lookups, a branch 27, a `mul` 38, a `div` 354; the
average over DOOM (boot + 300 frames) is 21.8.

### Multiply and divide (M extension)

- **mul, mulhu**: the 16-bit products of byte pairs come from `lut/mul/A/B`.
  Row i, a_i × rs2 (40 bits), is the four products summed with one
  `adc` carry chain (low byte of one product plus high byte of the
  previous). The rows are then added at byte offsets 1, 2 and 3. `mul`
  computes only the bytes below 4 (22 table lookups), `mulhu` all 8 (47).
- **mulh, mulhsu**: `mulhu`, then subtract rs2 if rs1 is negative (and rs1
  if rs2 is negative, for `mulh`). Which word to subtract, the operand or
  zero, is picked by a range from `lut/sgr` (sign of the top digit).
- **divu, remu**: restoring division, unrolled to 32 rounds. Each round
  shifts the next dividend bit into the remainder (`lut/bit`, `lut/sl1`),
  subtracts the divisor (`lut/sbc`), and `lut/dv`, keyed by the bit shifted
  out, the final borrow and the quotient byte so far, returns the new quotient
  byte and the range that keeps either the shifted remainder or the
  difference. That is 10 lookups a round. Division by zero comes out as the
  spec requires (quotient all ones, remainder the dividend) with no special
  case.
- **div, rem**: divide the magnitudes (each negated through `sbc` from 0
  and picked by `lut/sgr`), then negate the remainder if the dividend was
  negative, and the quotient if `lut/dq` says so: signs differ and the
  divisor is not zero (OR of its bytes). Overflow (-2³¹ / -1) gives -2³¹,
  remainder 0, again without a special case.

### Why one process is enough

`--expand-variable` reads files while the config is parsed, and each line
can use the variables defined above it, so a config is a straight-line
program of dependent lookups. Byte ranges on variables (`x[2-3]=…`,
`x[{{r}}]@file`, curl 8.12+) give substrings without any string function:
fixed ranges are just reformatting, and every range that encodes a decision
comes out of a table. That removes the need for a process per dependent
lookup.

## Rules, as implemented

- **The driver is a clock.** `scripts/driver.sh` is a bash loop:
  check `ctl/stop`, `control/stop`, `control/pause`, run curl, count. It
  writes only `status/driver` (its own counter). It stops if curl exits
  non-zero, which means the machine faulted (a missing lookup file); it
  records the exit code in `status/fault`.
- **curl chooses the next step**: step 5 above.
- **Branching only through lookups**: every choice (instruction kind, carry,
  comparison result, which branch target, which byte of a word, which
  register file to write) is a file whose path was built from state. The
  templates use no variable functions at all.
- **Observers are read-only**: `web/server.py` and `tools/status.py` only
  open files for reading; the checkpoint copies the frozen block device.
- **Handoff disclosed**: `run/manifest.json` records the frame, step and
  state hash; the page labels every frame by its source.

## Memory map (`guest/curlm.h`)

| Region | Base | Size | Access |
|---|---|---|---|
| IO block | 0x10000000 | 0x11000 | rw. Frame counter, console, zone/heap counters, status |
| palette | 0x10000400 | 768 B | rw. 256 × RGB, gamma applied |
| framebuffer | 0x10001000 | 64,000 B | rw. 320×200, 8-bit indexed |
| WAD | 0x40000000 | 4,196,020 B | read-only. doom1.wad, mapped by the WAD file class |
| RAM | 0x80000000 | 2,187,216 B | rw. text, rodata, data, bss (zone), heap, stack |

Special instructions: `ecall` = frame ready (frame number in IO word 0),
`ebreak` = halt (status in IO word 0x1c). Nothing else talks to the outside.

## Files

| Path | Content |
|---|---|
| `mem/AA/BB/CC/DD` | the word at address 0xAABBCCDD (DD a multiple of 4), 8 lowercase hex digits, most significant first. Every word of every region exists; a missing file is a fault |
| `cpu/pc` | pc, 8 hex digits |
| `cpu/r/00` … `cpu/r/1f` | registers; `cpu/r/00` is always `00000000` |
| `cpu/sink` | where writes to x0 go (never read) |
| `next.cfg` | copy of the template for the instruction at pc |
| `frames/NNNNNNNN.hex` | frame NNNNNNNN (hex): the 16,000 framebuffer words then the 192 palette words, concatenated |
| `ctl/halted`, `ctl/stop` | written by the machine when it executes `ebreak` |
| `control/pause`, `control/stop` | written by the operator (`./curlmachine`); not machine state |
| `status/driver`, `status/fault` | the driver's counter and fault record; not machine state |
| `lut/…`, `tpl/…` | the microcode (read-only) |

Byte k (little-endian) of a word is at characters `(3-k)*2 … (3-k)*2+1`
of its file, so byte 0 is the last two digits.

The **machine state** is everything except `lut/`, `tpl/`, `frames/`,
`control/`, `status/` and `run/`. It is hashed by sorting the paths and
hashing `path NUL length NUL content` for each (`tools/statehash.py`,
`curlsim`).

## The curl subset

A template may contain only these lines (and `#` comments):

| Line | Meaning |
|---|---|
| `silent`, `show-error`, `globoff` | no parameter |
| `variable "NAME[RANGE](@PATH\|=TEXT)"` | set a variable; RANGE is `START-END` or `START-` |
| `expand-variable "…"` | the same, after `{{NAME}}` expansion of the whole argument |
| `url` / `expand-url "file:///proc/self/cwd/PATH"` | exactly one |
| `output` / `expand-output "PATH"` | exactly one |
| `write-out` / `expand-write-out "(%output{PATH}TEXT)*"` | at most one |

Constraints (the simulator rejects anything else):

- Every parameter is double-quoted, with no backslash escapes.
- `{{NAME}}` refers only to a variable defined on an earlier line of the
  same config. curl would silently expand an unknown name to nothing; the
  subset forbids it. No variable functions (`:trim` etc.), no `\{{`.
- Each variable is defined once. Its name is literal and is followed by a
  literal `[`, `@` or `=`.
- Paths are relative to the machine root, use only `[A-Za-z0-9_./-]`, no
  `..`, no `//`, no leading or trailing `/`.
- Write-out: text only after a `%output{}`, no `>>` append, no other `%`
  sequences, no backslashes. Every `%output{}` target's directory exists.
  curl silently writes to the previous target if it cannot open one, so the
  templates only write to files they have read earlier in the same step (or
  `frames/`, `ctl/`).
- The transfer source is never empty (curl would not create the output).

## Tables

All generated by `gen/gen.py`; 764,341 files. Byte keys are two hex digits,
nibble keys one.

| Table | Key | Value |
|---|---|---|
| `adc/C/A/B`, `sbc/C/A/B` | carry/borrow, bytes | `c` + result byte |
| `and`, `or`, `xor` `/A/B` | bytes | byte |
| `ucmp/A/B`, `scmp/A/B` | bytes (scmp signed) | `l`, `e` or `g` |
| `cmb/USE/C3C2C1C0` | four comparisons | `slt`: result word; `beq/bne/blt/bge`: `0-7` or `8-15` |
| `inc4/P1/P0` | low pc bytes (P0 aligned) | carry + 2 bytes |
| `inc/C/X` | carry, byte | carry + byte |
| `reg/XY`, `reg2/XY` | instruction digits | register number `00`–`1f` |
| `sx/X` | top digit | `ffffffff` or `00000000` (sign) |
| `sn0`, `sn1`, `bn0`, `bn2`, `jn0`, `jn2` | instruction digits | one digit of an S/B/J immediate |
| `shl/B`, `shr/B`, `shli/XY`, `shri/XY` | shift amount source | `r` + nibble range |
| `fl/R/XY`, `fr/R/XY` | bit shift 0–3, two digits | shifted digit |
| `wr/RD` | register number | `%output{cpu/r/RD}` (x0: `%output{cpu/sink}`) |
| `clr0/X` | byte | byte with bit 0 cleared (jalr) |
| `lw`, `lh`, `lb`, `sw`, `sh`, `sb` `/E3/E0` | top and low address byte | exists only for mapped (and, for stores, writable) regions and aligned addresses; gives the aligned low byte and the ranges to read or keep |
| `dfa/STATE/BYTE` | decoder state, instruction byte | next state; after 4 steps, the template name |
| `mul/A/B` | bytes | 16-bit product, 4 digits |
| `sl1/A/B` | bytes | bit 7 of A, then (A << 1 \| B >> 7) as a byte |
| `bit/K/X` | bit number, byte | `80` if bit K of X is set, else `00` (fed to `sl1`) |
| `dv/O/B/Q` | bit shifted out, borrow, quotient byte so far | new quotient byte, then `0-7` or `8-15` |
| `sgr/X` | top digit | sign digit, then `0-7` or `8-15` |
| `dq/SA/SB/Z` | signs, OR of the divisor's bytes | `8-15` if the quotient is negated |

Sub-word stores read the old word as `pre` and `suf` ranges (the bytes
before and after the stored one; an empty side uses the range `100-100`,
which is past the end) and write `pre‖new‖suf`. Sub-word loads read the
range of the byte or halfword, then sign-extend through `sx`.

## Templates

51: one per RV32IM instruction (37 base instructions, the 8 of the M
extension, `fence` as a no-op, `ecall`, `ebreak`), plus `boot` (start or resume: select the template for
the instruction at pc, execute nothing), `halted` (repeats itself, keeps
`ctl/stop` set) and `illegal` (reads a file that does not exist, so curl
exits 26 before doing anything).

`ecall` copies the framebuffer and palette: 16,192 word reads into
variables and one write-out to `frames/<frame counter>.hex`, then
continues like any instruction.

## Departures from the brief's starting points

| Brief | Here | Why |
|---|---|---|
| Read-only regions as one file each, read with `-r` | Every region, code and WAD included, is one file per word | `-r` ranges apply at transfer time, after all variables are evaluated, so a fetch or WAD load through `-r` needs an extra process per instruction. Per-word files are read during config parsing, keeping one process per instruction. Cost: 1.05M extra files (~45 MB of RAM on zram). Writes into the WAD are refused by the `sw/sh/sb` tables |
| Writes with `-T` uploads | `--write-out` with `%output{}` | One write-out writes the register, pc and memory word of a step after the transfer; `-T` would need a source file holding the computed value |
| Two tables for two outputs (no substring function) | One table, value sliced with byte ranges | curl 8.12 added ranges on variables, including `=content`; the distro curl has them |
| Frames fetched as 16,192 URLs into one output | Read into variables, written by one write-out | multiple URLs to one `-o` truncate each time (probe) |
| `frames/<n>.hex` | `<n>` is 8 hex digits | The name is the frame counter word itself; decimal would need a conversion table |
| "Rounds per instruction" | 1 | see above |
| RV32I, M extension as an open decision | RV32IM | Software multiply/divide was 43.6% of DOOM's instructions. Approved by the owner on 2026-11-26 |
| The distro curl | A static, `file://`-only build of the same upstream version | Process start-up was most of each step's 13.4 ms. Approved by the owner on 2026-11-26. The distro curl still runs the machine (`CURL=curl` in `run/config`) |

## The machine's curl

`scripts/build-curl.sh` downloads curl 8.18.0, checks the tarball's SHA-256
and Daniel Stenberg's release signature (key
`27EDEAF22F3ABCEB50DB9A125CC908FDB71E12C2`), and builds it with every
protocol except `file://`, every external library (TLS, compression, IDN,
HTTP/2, SSH, ...) and IPv6, cookies, netrc, the manual and the threaded
resolver left out, linked statically and not position-independent. None of
the tool's config parsing, variable or write-out code is touched. The
Ubuntu package's patches (all security fixes to TLS, HTTP, FTP, SSH,
cookies, HSTS, IMAP, TFTP, SMB) change none of the code a step uses.

`./curlmachine` uses it by default and records its path, SHA-256 and origin
in `run/manifest.json`; the page shows them. Probes, rv32ui and rv32um on
real curl, and template fuzzing were run with both binaries and agree.

## Simulator (`sim/curlsim.c`)

Loads the bundle, checks its SHA-256 against `build/gen/microcode.bundle.sha256`
(or `--hash`), compiles each template once and runs steps with curl's
semantics for the subset: `parseconfig` line rules and `unslashquote`,
`varexpand`, `setvariable` (range parsing, clipping, NUL check),
`file2memory_range`, transfer then write-out, `%output{}` truncation. It
fails loudly on anything outside the subset, on a missing file, and on any
case where curl would silently do something different (unknown variable,
unopenable write-out target, text before the first `%output{}`).

With `--lockstep` the reference core (`emu/rv32.h`) runs alongside; after
every step the 32 registers, the pc, the stored word and every word the
step wrote are compared, every frame is compared byte for byte, and the
whole memory is compared at the end. `--spot` keeps a real machine root in
step and hands it to real curl at random moments (Phase 3). `--batch` runs
one step on many small states (template fuzzing).
