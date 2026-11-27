<img src="assets/icon.svg" width="64" height="64" alt="">

# DOOM, computed by curl

A RISC-V (RV32IM) computer whose CPU is `curl`. Every instruction DOOM
executes, multiplies and divides included, is one `curl -K next.cfg` process
reading and writing small files on a RAM disk. Nothing else computes: no
server, no interpreter, no shell arithmetic touches the machine's state. A
web page shows the frames as they come out, at roughly **40 minutes per frame**.

This is not [curl-doom](https://codeberg.org/xsawyerx/curl-doom), which runs
DOOM on a server and uses curl as a pipe. Here curl is the CPU.

## Made with AI

I didn't write this code myself. The idea and the brief are mine, and so are
the calls along the way, such as adding the M extension and building a static
curl. The code, the tests, the docs and the measurements were written by
Claude (Anthropic's Claude Opus, through Claude Code), working from that brief
and checking its work against the reference emulator and simulator described
below. Every commit it wrote says so in a `Co-Authored-By` line. Claude also
drew the icon; OpenAI's Codex drew an alternative that wasn't used.

## How it works

- The guest is [doomgeneric](https://github.com/ozkl/doomgeneric), compiled
  with clang for `rv32im`, picolibc and libgcc, with
  a tiny platform layer: no system calls, `ecall` = "frame ready", `ebreak`
  = "halt", the WAD is read-only memory, and a virtual clock advances one tic
  per frame. Input is none, so the title loop plays the shareware demos.
- Machine state is files: one per 32-bit word (`mem/80/01/2a/fc`), one per
  register, one for the pc, all 8 hex digits.
- The microcode is 764,341 lookup tables (`lut/adc/0/7f/01` holds `"080"`,
  carry 0 and sum `0x80`) and 51 step templates, one per instruction kind.
  A multiply is byte products from `lut/mul` summed through `lut/adc`; a
  divide is 32 unrolled rounds of shift, subtract and table-chosen select.
- A step template is a straight-line curl config. While curl parses it,
  `--expand-variable` reads files whose paths and byte ranges come from
  earlier lookups. That covers fetch, decode, the ALU byte by byte, the next
  pc, and the decode of the next instruction. Then one transfer copies the
  next instruction's template to `next.cfg`, and one `--write-out` writes
  the results.
- **One curl process per instruction**, 10–354 file lookups each
  (21.8 on average for DOOM).
- The curl is upstream curl 8.18.0 (the version Ubuntu ships), built by
  `scripts/build-curl.sh` from the signature-checked release as a static
  binary with only `file://`. It starts in a fraction of the time the distro
  binary needs to load its 33 shared libraries. The distro curl runs the
  same machine (`CURL=curl` in `run/config`), about 5× slower.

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

Needs Linux, gcc and make (for the machine's curl, which `init` builds),
gpg, clang/lld, `picolibc-riscv64-unknown-elf`, `gcc-riscv64-unknown-elf`
(for libgcc), Python 3, zstd, passwordless sudo for the RAM disk, and
`doom1.wad` (shareware v1.9, md5 `f0cefca49926d00903cf57551d901abe`) in
`wad/`. Any curl ≥ 8.12 (byte ranges on variables) can run the machine.

```
./scripts/fetch-deps.sh          # doomgeneric and riscv-tests at pinned commits
make && make check               # build; rv32ui on the emulator and simulator
./curlmachine init               # RAM disk, microcode, simulator to the handoff
./curlmachine start              # driver + web server as systemd user services
./curlmachine status             # one line
./curlmachine pause | resume | stop
./curlmachine checkpoint         # also runs every 6 h; keeps the last 2
./curlmachine restore            # after a reboot; enable-boot does it automatically
./curlmachine expect 2000        # expected hashes through frame 2000 (init makes 40)
```

`expect` runs the simulator in its own memory, never on the RAM disk, so it
can run beside the live run (about 2.75 hours to frame 2000 on one core).
It saves the simulator's state after the last frame in `run/expect.state`
(about 40 MB), and the next `expect` resumes from there, so it only
simulates the new frames. The first run, or `expect N --from-boot`, starts
from boot instead and replaces nothing unless it reproduces every frame
already in `run/expected.json` exactly. Either way the guest and microcode
must be the ones the run was made with. Open pages pick up the new hashes
within a minute.

A checkpoint pauses the driver between two steps, freezes the file system
and copies the zram device (about a minute; 57 MB compressed at the
handoff). `restore` rebuilds the RAM disk from the newest checkpoint and
checks the machine state against the hash recorded with it (about 3.5
minutes); the run then continues from the checkpoint's step. The driver
service holds a sleep inhibitor when the host allows a user service to take
one; where polkit refuses that (as on this VM, whose idle action is
`ignore`), `start` says so and runs without it.

`init --handoff-frame 0` makes curl boot DOOM too: 10.7 million steps (about
5.5 hours) before the first title frame, then 170 title-screen frames (about
29 hours).

The page listens on `127.0.0.1:8350`. From another machine:
`ssh -L 8350:127.0.0.1:8350 you@host`, then open http://localhost:8350/.
To serve beyond localhost, set `BIND=` in `run/config` (not done by default).

## Measured speed

On this host (24-core Xeon E5-2650 v4 VM, Ubuntu 26.04, curl 8.18.0):

| | |
|---|---|
| one curl process (step), DOOM gameplay | 1.82 ms with the machine's static curl; 9.25 ms with the distro curl |
| DOOM gameplay frame | 1.24M instructions on average (p99 1.67M) → **~37 min per frame** |
| first curl frame (171, demo level load) | 5.80M steps, ~2.9 h |
| simulator | ~170,000 steps/s in lockstep (boot + 300 frames in 17 min) |

Before the M extension and the static curl, a gameplay frame took 2.23M
instructions at 13.4 ms each, about 8.3 hours. Details in
[docs/measurements.md](docs/measurements.md).

## Tests

| | |
|---|---|
| `make -C tests run` | rv32ui and rv32um (48 tests) on the reference emulator |
| `make -C tests run-sim` | the same in the simulator, lockstep with the reference |
| `curlsim --lockstep --elf build/tests/mtest.elf` | every M instruction on 724 operand pairs, lockstep |
| `tests/run-curl.sh DIR ELF…` | programs on real curl, final state compared with the simulator |
| `tools/fuzz.py DIR` | every template on random states, real curl vs simulator |
| `curlsim --lockstep` | any program in lockstep (`--frames 300` for DOOM) |
| `curlsim --spot ROOT` | snapshot spot checks: real curl takes over at random moments |

## Layout

```
guest/      platform layer, linker script, doomgeneric patch, memory map (curlm.h)
emu/        reference RV32IM emulator (rv32.h core, machine.h loader, refemu)
gen/        table and template generator (the microcode)
sim/        step simulator (curl-subset interpreter, lockstep, spot checks)
scripts/    probes, RAM disk, driver, dependency fetch
tools/      frame → PNG, state hash, status, fuzzing
web/        read-only server and page
tests/      rv32ui environment, demo program, real-curl runner
curlmachine the entry point
```

## License

GPL-2.0 (GNU General Public License, version 2), see [LICENSE](LICENSE).
The guest is built from [doomgeneric](https://github.com/ozkl/doomgeneric)
(GPL-2.0), which `scripts/fetch-deps.sh` fetches and
`guest/doomgeneric.patch` modifies. `doom1.wad` is id Software's shareware
IWAD; it is not part of this repository and is not covered by this license.
