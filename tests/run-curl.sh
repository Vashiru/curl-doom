#!/usr/bin/env bash
# Run programs on the REAL curl machine and compare with the simulator.
#
#   tests/run-curl.sh WORKDIR ELF [ELF...]
#
# WORKDIR must hold the unpacked microcode in WORKDIR/shared/{lut,tpl}
# (gen.py --tree) and should be on the RAM disk. For each program:
#   1. curlsim writes the initial machine state into WORKDIR/run/<name>/
#   2. the real driver (scripts/driver.sh: curl -K next.cfg in a loop) runs
#      it until the program halts
#   3. the final state hash is compared with the simulator's final state
# Prints one line per program and a summary with ms per curl step.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work=$1; shift
SIM="$HERE/build/sim/curlsim"
BUNDLE="${BUNDLE:-$HERE/build/gen/microcode.bundle}"
WAD_ARGS=()
[[ -n "${WAD:-}" ]] && WAD_ARGS=(--wad "$WAD")

pass=0; fail=0; tot_steps=0; tot_ns=0
for elf in "$@"; do
  name=$(basename "$elf" .elf)
  root="$work/run/$name"
  if [[ -e "$root" ]]; then echo "run-curl: $root exists; use a fresh WORKDIR" >&2; exit 1; fi
  mkdir -p "$root"
  ln -s ../../shared/lut "$root/lut"
  ln -s ../../shared/tpl "$root/tpl"
  "$SIM" --bundle "$BUNDLE" --elf "$elf" "${WAD_ARGS[@]}" --max-steps 0 --dump-state "$root" --quiet 2>/dev/null
  want=$("$SIM" --bundle "$BUNDLE" --elf "$elf" "${WAD_ARGS[@]}" --quiet 2>&1 | sed -n 's/.*state sha256 \([0-9a-f]*\).*/\1/p')
  t0=$(date +%s%N)
  "$HERE/scripts/driver.sh" "$root"
  t1=$(date +%s%N)
  read -r steps _ < "$root/status/driver"
  got=$(python3 -I "$HERE/tools/statehash.py" "$root")
  ms=$(awk -v a="$t0" -v b="$t1" -v n="$steps" 'BEGIN{printf "%.2f", (b-a)/n/1e6}')
  if [[ -e "$root/status/fault" ]]; then
    echo "FAULT $name: $(cat "$root/status/fault")"; fail=$((fail+1))
  elif [[ "$got" == "$want" ]]; then
    echo "ok    $name  $steps steps  $ms ms/step"; pass=$((pass+1))
  else
    echo "DIFF  $name  real $got  sim $want"; fail=$((fail+1))
  fi
  tot_steps=$((tot_steps + steps)); tot_ns=$((tot_ns + t1 - t0))
done
echo "real curl vs simulator: $pass passed, $fail failed; $tot_steps steps, $(awk -v a="$tot_ns" -v n="$tot_steps" 'BEGIN{printf "%.2f", a/n/1e6}') ms per step"
[[ $fail -eq 0 ]]
