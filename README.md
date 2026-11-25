<img src="assets/icon.svg" width="64" height="64" alt="">

# DOOM, computed by curl

A RISC-V (RV32I) computer whose CPU is `curl`. Every instruction DOOM executes
is one `curl -K next.cfg` process reading and writing small files on a RAM
disk. Nothing else computes: no server, no interpreter, no shell arithmetic
touches the machine's state. A web page shows the frames as they come out,
at roughly **8–9 hours per frame**.

This is not [curl-doom](https://codeberg.org/xsawyerx/curl-doom), which runs
DOOM on a server and uses curl as a pipe. Here curl is the CPU.

## How it works

- The guest is [doomgeneric](https://github.com/ozkl/doomgeneric), compiled
  with clang for `rv32i` (no hardware multiply), picolibc and libgcc, with
  a tiny platform layer: no system calls, `ecall` = "frame ready", `ebreak`
  = "halt", the WAD is read-only memory, and a virtual clock advances one tic
  per frame. Input is none, so the title loop plays the shareware demos.
- Machine state is files: one per 32-bit word (`mem/80/01/2a/fc`), one per
  register, one for the pc, all 8 hex digits.
- The microcode is 629,157 lookup tables (`lut/adc/0/7f/01` holds `"080"`,
  carry 0 and sum `0x80`) and 43 step templates, one per instruction kind.
- A step template is a straight-line curl config. While curl parses it,
  `--expand-variable` reads files whose paths and byte ranges come from
  earlier lookups. That covers fetch, decode, the ALU byte by byte, the next
  pc, and the decode of the next instruction. Then one transfer copies the
  next instruction's template to `next.cfg`, and one `--write-out` writes
  the results.
- **One curl process per instruction**, 10–27 file lookups each (21.9 on
  average for DOOM).

Details: [docs/design.md](docs/design.md). curl features as probed on this
host: [docs/curl-primitives.md](docs/curl-primitives.md). All numbers:
[docs/measurements.md](docs/measurements.md).

## The rules of the real run

1. **The driver is a clock.** `scripts/driver.sh` runs `curl -K next.cfg` in
   a loop. It does not read machine state or branch on it. It checks the
   control files `control/pause`, `control/stop` and the machine's own
   `ctl/stop` (set by `ebreak`), counts its own iterations for the status
   display, and stops if curl exits non-zero (a machine fault).
2. **curl chooses the next step.** Every step writes `next.cfg` by copying
   `file:///proc/self/cwd/tpl/k/{{kind}}.cfg`, where `kind` came from table
   lookups on the next instruction's bytes.
3. **All branching happens through lookups.** Instruction kind, carries,
   comparisons, branch targets, byte selection and the register being
   written are all files whose paths were built from state. The templates use
   no curl variable functions.
4. **Observers are read-only.** The web server and status tool only read
   files. The checkpoint copies the frozen block device.
5. **The handoff is disclosed.** By default the step simulator computes the
   boot and frames 0–170 (the title screen). The machine state is handed to
   curl at frame 171, the first frame of DEMO1 playback. The page labels
   every frame by where it came from, and `run/manifest.json` records the
   handoff frame, step number and state hash.

## Running it

Needs Linux, the distro curl ≥ 8.12 (byte ranges on variables), clang/lld,
`picolibc-riscv64-unknown-elf`, `gcc-riscv64-unknown-elf` (for libgcc),
Python 3, zstd, passwordless sudo for the RAM disk, and `doom1.wad` (shareware
v1.9, md5 `f0cefca49926d00903cf57551d901abe`) in `wad/`.

```
./scripts/fetch-deps.sh          # doomgeneric and riscv-tests at pinned commits
make && make check               # build; rv32ui on the emulator and simulator
./curlmachine init               # RAM disk, microcode, simulator to the handoff
./curlmachine start              # driver + web server as systemd user services
./curlmachine status             # one line
./curlmachine pause | resume | stop
./curlmachine checkpoint         # also runs every 6 h; keeps the last 2
./curlmachine restore            # after a reboot; enable-boot does it automatically
```

`init --handoff-frame 0` makes curl boot DOOM too: 15 million steps (about 2.3
days) before the first title frame, then 5 more weeks of title screen.

The page listens on `127.0.0.1:8350`. From another machine:
`ssh -L 8350:127.0.0.1:8350 you@host`, then open http://localhost:8350/.
To serve beyond localhost, set `BIND=` in `run/config` (not done by default).

## Measured speed

On this host (24-core Xeon E5-2650 v4 VM, Ubuntu 26.04, curl 8.18.0):

| | |
|---|---|
| one curl process (step) | 13.4 ms; 11.7–15.6 ms measured on real runs |
| DOOM gameplay frame | 2.30M instructions on average → **~8.6 h per frame** |
| first curl frame (171, demo level load) | 7.38M steps, ~27 h |
| simulator | ~175,000 steps/s in lockstep (boot + 300 frames in 25 min) |

Software multiply and divide are 43.6% of DOOM's gameplay instructions. The
M extension (multiply/divide as lookups) would cut the frame time by roughly
40%. It is deliberately not added yet (see docs/measurements.md).

## Tests

| | |
|---|---|
| `make -C tests run` | rv32ui (40 tests) on the reference emulator |
| `make -C tests run-sim` | rv32ui in the simulator, lockstep with the reference |
| `tests/run-curl.sh DIR ELF…` | programs on real curl, final state compared with the simulator |
| `tools/fuzz.py DIR` | every template on random states, real curl vs simulator |
| `curlsim --lockstep` | any program in lockstep (`--frames 300` for DOOM) |
| `curlsim --spot ROOT` | snapshot spot checks: real curl takes over at random moments |

## Layout

```
guest/      platform layer, linker script, doomgeneric patch, memory map (curlm.h)
emu/        reference RV32I emulator (rv32.h core, machine.h loader, refemu)
gen/        table and template generator (the microcode)
sim/        step simulator (curl-subset interpreter, lockstep, spot checks)
scripts/    probes, RAM disk, driver, dependency fetch
tools/      frame → PNG, state hash, status, fuzzing
web/        read-only server and page
tests/      rv32ui environment, demo program, real-curl runner
curlmachine the entry point
```
