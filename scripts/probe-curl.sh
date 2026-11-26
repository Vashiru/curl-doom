#!/usr/bin/env bash
# Phase 0: probe the curl features the machine depends on, on this host.
# Writes docs/curl-primitives.md (or the path given as $1).
#
# Every probe prints PASS/FAIL plus what curl actually did, so the doc is a
# record of observed behaviour, not of what the man page claims.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-$HERE/docs/curl-primitives.md}"
CURL="${CURL:-curl}"
W="$(mktemp -d "${TMPDIR:-/tmp}/curlprobe.XXXXXX")"
trap 'rm -rf -- "$W"' EXIT
cd "$W"

pass=0; fail=0
rows=()
# row NAME RESULT DETAIL
row() {
  rows+=("| $1 | $2 | $3 |")
  case $2 in PASS) pass=$((pass+1));; FAIL) fail=$((fail+1));; esac
  printf '%-58s %s\n' "$1" "$2" >&2
}
# check NAME EXPECTED ACTUAL
check() {
  local d
  d="expected \`$2\`, got \`$3\`"
  if [[ "$2" == "$3" ]]; then row "$1" PASS "$d"; else row "$1" FAIL "$d"; fi
}
c() { "$CURL" -q -sS "$@"; }
cfg() { c -K "$1" 2>"$W/err" >"$W/stdout"; }

mkdir -p lut/x cpu out sub
printf 'deadbeef' > cpu/r05
printf '2-3' > lut/x/de
printf 'zz' > lut/x/ad
printf 'hello' > t.txt
printf '0123456789abcdef' > rom.bin

# --- variables -------------------------------------------------------------
cat > v1.cfg <<EOF
variable "a@cpu/r05"
expand-write-out "{{a}}"
url "file://$W/t.txt"
output /dev/null
EOF
cfg v1.cfg; check "--variable name@file" "deadbeef" "$(cat stdout)"

cat > v2.cfg <<EOF
variable "d=lut/x"
expand-variable "a@{{d}}/de"
expand-write-out "{{a}}"
url "file://$W/t.txt"
output /dev/null
EOF
cfg v2.cfg; check "--expand-variable with @file path built from a variable" "2-3" "$(cat stdout)"

cat > v3.cfg <<EOF
variable "hi[0-1]@cpu/r05"
expand-variable "sel@lut/x/{{hi}}"
expand-variable "b[{{sel}}]@cpu/r05"
expand-variable "c@lut/x/{{b}}"
expand-write-out "{{hi}},{{sel}},{{b}},{{c}}"
url "file://$W/t.txt"
output /dev/null
EOF
cfg v3.cfg; check "byte range [a-b]@file, range itself expanded, chained 4 deep" "de,2-3,ad,zz" "$(cat stdout)"

cat > v4.cfg <<EOF
variable "e[100-101]@cpu/r05"
variable "f[6-99]@cpu/r05"
expand-write-out "[{{e}}][{{f}}]"
url "file://$W/t.txt"
output /dev/null
EOF
cfg v4.cfg; check "range past EOF is empty, range overlapping EOF is clipped" "[][ef]" "$(cat stdout)"

cat > v5.cfg <<EOF
variable "a=1"
variable "a=2"
expand-write-out "{{a}}"
url "file://$W/t.txt"
output /dev/null
EOF
cfg v5.cfg; check "redefining a variable overwrites it" "2" "$(cat stdout)"

cat > v6.cfg <<EOF
expand-write-out "[{{nosuchvar}}]"
url "file://$W/t.txt"
output /dev/null
EOF
cfg v6.cfg; check "undefined variable expands to empty (silently!)" "[]" "$(cat stdout)"

: > empty
cat > v7.cfg <<EOF
variable "a@empty"
expand-write-out "[{{a}}]"
url "file://$W/t.txt"
output /dev/null
EOF
cfg v7.cfg; check "empty file gives empty variable" "[]" "$(cat stdout)"

cat > v8.cfg <<EOF
variable "a@cpu/r05"
expand-variable "b3[0-1]={{a}}"
expand-variable "sel@lut/x/de"
expand-variable "pick[{{sel}}]=00{{b3}}9"
expand-variable "tail[3-]={{a}}"
expand-variable "pad[002-005]={{a}}"
expand-variable "none[100-100]={{a}}"
expand-write-out "{{b3}},{{pick}},{{tail}},{{pad}},[{{none}}]"
url "file://$W/t.txt"
output /dev/null
EOF
cfg v8.cfg; check "byte range on =content (slicing a variable), expanded range, open end, zero-padded numbers" "de,de,dbeef,adbe,[]" "$(cat stdout)"

mkdir -p cwdtest/tpl && printf 'from-cwd' > cwdtest/tpl/x.cfg
printf 'url "file:///proc/self/cwd/tpl/x.cfg"\noutput "got"\n' > cwdtest/c.cfg
(cd cwdtest && "$CURL" -q -sS -K c.cfg)
check "file:///proc/self/cwd/... URL resolves against curl's working directory" "from-cwd" "$(cat cwdtest/got)"

# --- missing files ---------------------------------------------------------
printf 'variable "q@nope"\nurl "file://%s/t.txt"\noutput out/miss1\n' "$W" > m1.cfg
set +e; cfg m1.cfg; rc=$?; set -e
check "missing @file: exit code" "26" "$rc"
check "missing @file: no transfer happened" "absent" "$([[ -e out/miss1 ]] && echo present || echo absent)"
printf 'url "file://%s/nope"\noutput out/miss2\n' "$W" > m2.cfg
set +e; cfg m2.cfg; rc=$?; set -e
check "missing file:// URL: exit code" "37" "$rc"
printf 'variable "a=1"\nurl "file://%s/nope"\noutput /dev/null\nwrite-out "%%output{out/miss3}x"\n' "$W" > m3.cfg
set +e; cfg m3.cfg; rc=$?; set -e
check "write-out still runs when the transfer fails" "x" "$(cat out/miss3 2>/dev/null)"

# --- evaluation order ------------------------------------------------------
printf 'old' > order.txt
printf 'new' > order.new
cat > o1.cfg <<EOF
url "file://$W/order.new"
output order.txt
next
variable "seen@order.txt"
expand-write-out "{{seen}}"
url "file://$W/t.txt"
output /dev/null
EOF
cfg o1.cfg; check "variables are resolved before any transfer (even after --next)" "old" "$(tail -c 3 stdout)"

# --- URL / output expansion, ranges, multiple URLs --------------------------
cat > u1.cfg <<EOF
variable "n=t"
expand-url "file://$W/{{n}}.txt"
expand-output "out/{{n}}.copy"
EOF
cfg u1.cfg; check "--expand-url and --expand-output" "hello" "$(cat out/t.copy)"

c -r 2-5 "file://$W/rom.bin" -o out/r1; check "-r byte range on file://" "2345" "$(cat out/r1)"
c -r 2-5 "file://$W/rom.bin" > out/r2; check "-r byte range on file:// to stdout" "2345" "$(cat out/r2)"

c "file://$W/t.txt" "file://$W/rom.bin" > out/multi; check "multiple URLs to stdout, in order" "hello0123456789abcdef" "$(cat out/multi)"
c "file://$W/t.txt" -o out/m1 "file://$W/rom.bin" -o out/m1
check "multiple URLs to the same -o: last one wins (truncate)" "0123456789abcdef" "$(cat out/m1)"

c -Z "file://$W/t.txt" -o out/z1 "file://$W/rom.bin" -o out/z2
check "-Z parallel transfers" "hello|0123456789abcdef" "$(cat out/z1)|$(cat out/z2)"

# --- writes ----------------------------------------------------------------
printf 'AAAAAAAA' > out/up
printf 'bb' > up.src
c -T up.src "file://$W/out/up"; check "-T upload to file:// (replaces file)" "bb" "$(cat out/up)"
printf 'AAAAAAAA' > out/up2
set +e; c -C 2 -T up.src "file://$W/out/up2" 2>/dev/null; rc=$?; set -e
check "-T -C 2: patch in place inside a file (expected not to)" "AAAAAAAA" "$(cat out/up2)"
row "  (detail) -T -C 2 result" INFO "exit $rc, file is now \`$(cat out/up2)\`"

printf 'longlonglong' > out/w1
cat > w1.cfg <<EOF
variable "v=0123"
expand-write-out "%output{out/w1}{{v}}%output{out/w2}second%output{>>out/w2}+app"
url "file://$W/t.txt"
output /dev/null
EOF
cfg w1.cfg
check "write-out %output{} truncates and writes" "0123" "$(cat out/w1)"
check "several %output{} in one write-out, and >> append" "second+app" "$(cat out/w2)"

cat > w3.cfg <<EOF
write-out "%output{out/w3}a%output{out/no/such/dir/x}b"
url "file://$W/t.txt"
output /dev/null
EOF
cfg w3.cfg
check "%output{} to unopenable path silently keeps previous target" "ab" "$(cat out/w3)"

# --- nested config ---------------------------------------------------------
printf 'variable "z=1"\nexpand-config "{{z}}x.cfg"\n' > n.cfg
printf 'url "file://%s/t.txt"\noutput out/nested\n' "$W" > 1x.cfg
cfg n.cfg; check "nested --expand-config (path from variable)" "hello" "$(cat out/nested)"

# --- the step shape: config writes the next config -------------------------
mkdir -p tpl/a tpl/b
printf 'b' > state
printf 'variable "s@state"\nexpand-url "file://%s/tpl/{{s}}/step.cfg"\noutput next.cfg\n' "$W" > tpl/a/step.cfg
printf 'variable "s@state"\nexpand-url "file://%s/tpl/{{s}}/step.cfg"\noutput next.cfg\nwrite-out "%%output{state}a"\n' "$W" > tpl/b/step.cfg
cp tpl/a/step.cfg next.cfg
c -K next.cfg
check "a step can overwrite its own config file (next.cfg)" "$(cat tpl/b/step.cfg)" "$(cat next.cfg)"
c -K next.cfg
check "the state written by step 2 steers step 3" "$(cat tpl/a/step.cfg)|a" "$(c -K next.cfg; cat next.cfg)|$(cat state)"

# --- timing ----------------------------------------------------------------
printf 'url "file://%s/t.txt"\noutput /dev/null\n' "$W" > triv.cfg
{ echo 'variable "v0[0-1]@cpu/r05"'
  for i in $(seq 1 100); do echo "expand-variable \"v$i@lut/x/de\""; done
  echo "url \"file://$W/t.txt\""; echo "output /dev/null"; } > big.cfg
N=400
t0=$(date +%s%N); for ((i=0;i<N;i++)); do /bin/true; done; t1=$(date +%s%N)
for ((i=0;i<N;i++)); do "$CURL" -q -s -K triv.cfg; done; t2=$(date +%s%N)
for ((i=0;i<N;i++)); do "$CURL" -q -s -K big.cfg; done; t3=$(date +%s%N)
ms() { awk -v a="$1" -v b="$2" -v n="$N" 'BEGIN{printf "%.2f", (b-a)/n/1e6}'; }
t_true=$(ms "$t0" "$t1"); t_triv=$(ms "$t1" "$t2"); t_big=$(ms "$t2" "$t3")
# CURL_COMPARE=other-curl: time that binary too (the probes run only on $CURL)
cmp_rows=""
if [[ -n "${CURL_COMPARE:-}" ]]; then
  t4=$(date +%s%N); for ((i=0;i<N;i++)); do "$CURL_COMPARE" -q -s -K triv.cfg; done; t5=$(date +%s%N)
  for ((i=0;i<N;i++)); do "$CURL_COMPARE" -q -s -K big.cfg; done; t6=$(date +%s%N)
  cv="$("$CURL_COMPARE" --version | head -1 | cut -c1-60)"
  cmp_rows="| for comparison, \`$CURL_COMPARE\` (\`$cv…\`), one transfer | $(ms "$t4" "$t5") |
| \`$CURL_COMPARE\`, plus 100 lookups | $(ms "$t5" "$t6") |"
fi
per_lookup=$(awk -v a="$t_triv" -v b="$t_big" 'BEGIN{printf "%.1f", (b-a)*1000/100}')

ver="$("$CURL" --version | head -1)"
rel="$("$CURL" --version | sed -n 2p)"
{
cat <<EOF
# curl primitives (Phase 0)

Generated by \`scripts/probe-curl.sh\` on $(date -u +%Y-%m-%dT%H:%MZ).
Do not edit by hand; re-run the script.

- curl: \`${CURL#"$HERE"/}\`: \`$ver\`
- $rel
- host: $(. /etc/os-release; echo "$PRETTY_NAME"), kernel $(uname -r), $(nproc) CPUs

Result: **$pass passed, $fail failed**.

| Probe | Result | Observed |
|---|---|---|
EOF
printf '%s\n' "${rows[@]}"
cat <<EOF

## Process cost

Mean wall time over $N sequential runs:

| What | ms per process |
|---|---|
| \`/bin/true\` (fork+exec floor on this host) | $t_true |
| \`curl -q -K\` with one file:// transfer | $t_triv |
| same, plus 100 chained \`--expand-variable @file\` lookups | $t_big |
$cmp_rows

So one parse-time lookup costs about **$per_lookup µs**; the process start dominates.

## What the design takes from this

- All computation happens **while curl parses its config**: \`--expand-variable "x[{{range}}]@{{path}}"\`
  chains file lookups whose paths and byte ranges come from earlier lookups. Every
  lookup in a config can depend on the one before it, inside a single process.
- Results are written by **one \`--expand-write-out\`** with several \`%output{file}\`
  targets, run after the single transfer, which copies the next step's template to
  \`next.cfg\`. So one curl process = one machine step.
- A missing lookup file fails the whole step (exit 26) **before** any write. Undefined
  \`{{vars}}\` and unopenable \`%output{}\` targets fail silently in curl, so templates guard
  every write target by reading it first, and the simulator treats both as hard errors.
- A byte range also slices **=content**, so a template slices values it already holds
  (register bytes, instruction nibbles, multi-field table entries) without opening a file,
  and picks between two candidates packed in one string (branch: fallthrough or target).
- Templates are location-independent: the transfer URL is \`file:///proc/self/cwd/tpl/...\`
  and every other path is relative to curl's working directory (the machine root).
- The byte-range syntax on variables needs **curl ≥ 8.12**, not just 8.3.
EOF
} > "$OUT"
echo "wrote $OUT ($pass pass, $fail fail)" >&2
[[ $fail -eq 0 ]]
