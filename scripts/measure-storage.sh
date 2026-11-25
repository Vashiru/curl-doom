#!/usr/bin/env bash
# Phase 0: measure the real RAM cost per tiny file on
#   ext4 (inline_data) on zram, ext4 (inline_data) on brd, and tmpfs.
# Creates N files (default 100000) shaped like the machine's files
# (8-hex-digit words, 256 files per leaf directory), then reads /proc/meminfo
# and zram's mm_stat. Needs sudo (creates and destroys block devices).
# Appends a section to docs/measurements.md if --record is given.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
N="${N:-100000}"
RECORD=0; [[ "${1:-}" == --record ]] && RECORD=1
MNT="$(mktemp -d "${TMPDIR:-/tmp}/storprobe.XXXXXX")"
ME="$(id -u):$(id -g)"

meminfo() { awk -v k="$1" '$1==k":"{print $2}' /proc/meminfo; }   # kB
drop() { sync; echo 3 | sudo tee /proc/sys/vm/drop_caches >/dev/null; }
mkfiles() {  # dir n
  python3 -I - "$1" "$2" <<'EOF'
import os, sys
root, n = sys.argv[1], int(sys.argv[2])
for i in range(n):
    d = os.path.join(root, "%02x" % (i >> 16 & 0xff), "%02x" % (i >> 8 & 0xff))
    if i & 0xff == 0:
        os.makedirs(d, exist_ok=True)
    fd = os.open(os.path.join(d, "%02x" % (i & 0xff)), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
    os.write(fd, b"%08x" % (i * 2654435761 & 0xffffffff))
    os.close(fd)
EOF
}
readall() { find "$1" -type f -print0 | xargs -0 cat > /dev/null; }

# mean µs per chained curl lookup: 300 lookups of random files per process
lookup_us() {  # dir [cold]
  local d=$1 cfg; cfg=$(mktemp "${TMPDIR:-/tmp}/lk.XXXXXX")
  python3 -I - "$d" "$N" > "$cfg" <<'EOF2'
import random, sys
d, n = sys.argv[1], int(sys.argv[2]); random.seed(1)
for k in range(300):
    i = random.randrange(n)
    print('variable "v%d@%s/%02x/%02x/%02x"' % (k, d, i >> 16 & 255, i >> 8 & 255, i & 255))
print('url "file:///dev/null"'); print('output /dev/null')
EOF2
  local base; base=$(mktemp "${TMPDIR:-/tmp}/lk.XXXXXX"); printf 'url "file:///dev/null"\noutput /dev/null\n' > "$base"
  local t0 t1 tot=0 tb=0 reps=20 r
  [[ -n "${2:-}" ]] && reps=5
  for ((r=0;r<reps;r++)); do
    [[ -n "${2:-}" ]] && drop
    t0=$(date +%s%N); curl -q -s -K "$base"; t1=$(date +%s%N); tb=$((tb + t1 - t0))
    [[ -n "${2:-}" ]] && drop
    t0=$(date +%s%N); curl -q -s -K "$cfg"; t1=$(date +%s%N); tot=$((tot + t1 - t0))
  done
  rm -f -- "$cfg" "$base"
  awk -v b="$tb" -v c="$tot" -v r="$reps" 'BEGIN{printf "%.1f", (c-b)/r/300/1000}'
}

results=()
snap() {  # prints: MemFree Shmem Slab Cache(Cached+Buffers-Shmem) in kB
  echo "$(meminfo MemFree) $(meminfo Shmem) $(meminfo Slab) $(( $(meminfo Cached) + $(meminfo Buffers) - $(meminfo Shmem) ))"
}
per() { echo $(( ($2 - $1) * 1024 / N )); }   # kB delta -> bytes per file
measure() {  # name
  local name=$1
  drop
  local a b c; read -r -a a <<<"$(snap)"
  local t0; t0=$(date +%s%N)
  mkfiles "$MNT/m" "$N"
  local t1; t1=$(date +%s%N)
  readall "$MNT/m"
  read -r -a b <<<"$(snap)"
  drop
  read -r -a c <<<"$(snap)"
  local dev="" extra=""
  if [[ -n "${ZDEV:-}" ]]; then
    read -r orig compr used _ < /sys/block/$ZDEV/mm_stat
    dev=$(( used / N ))
    extra="zram orig $((orig>>20)) MiB -> mem_used $((used>>20)) MiB"
  elif [[ -n "${BDEV:-}" ]]; then
    # brd holds every page ever written; ext4 tells us how many blocks are in use,
    # and mkfs zeroed the whole inode table, so count that too.
    local ub ic is it
    ub=$(df -B1 --output=used "$MNT" | tail -1)
    ic=$(sudo dumpe2fs -h /dev/$BDEV 2>/dev/null | awk -F: '/^Inode count/{print $2+0}')
    is=$(sudo dumpe2fs -h /dev/$BDEV 2>/dev/null | awk -F: '/^Inode size/{print $2+0}')
    it=$(( ic * is ))
    dev=$(( (ub + it) / N ))
    extra="blocks in use $((ub>>20)) MiB + inode table $((it>>20)) MiB ($ic inodes, sized for 2x the files)"
  else
    dev=$(( ($(per ${a[1]} ${c[1]}) ) + ($(per ${a[2]} ${c[2]})) ))
    extra="tmpfs pages+inodes cannot be dropped"
  fi
  local hotus
  readall "$MNT/m"; hotus=$(lookup_us "$MNT/m")
  extra="$extra; curl lookup (warm cache) ${hotus} us"
  local secs; secs=$(awk -v x="$t0" -v y="$t1" 'BEGIN{printf "%.1f", (y-x)/1e9}')
  local row="| $name | $dev | $(per ${a[1]} ${b[1]}) | $(per ${a[2]} ${b[2]}) | $(per ${a[3]} ${b[3]}) | $(per ${a[2]} ${c[2]}) | $secs | $extra |"
  results+=("$row"); echo "$row" >&2
}

# --- tmpfs
sudo mount -t tmpfs -o size=4g,nr_inodes=$((N*2)) tmpfs "$MNT"; sudo chown "$ME" "$MNT"
measure "tmpfs"
sudo umount "$MNT"

MKFS=(mkfs.ext4 -q -F -O inline_data -I 256 -N $((N*2)) -m 0 -E lazy_itable_init=0,lazy_journal_init=0)

# --- brd
sudo modprobe brd rd_nr=1 rd_size=$((2*1024*1024))   # 2 GiB, KiB units
sudo "${MKFS[@]}" /dev/ram0
sudo mount /dev/ram0 "$MNT"; sudo chown "$ME" "$MNT"
BDEV=ram0 measure "ext4 inline_data on brd"
sudo umount "$MNT"; sudo rmmod brd

# --- zram
sudo modprobe zram
ZDEV=$(sudo zramctl --find --size 2G --algorithm zstd)
[[ -n "$ZDEV" ]] || { echo "no free zram device" >&2; exit 1; }
ZDEV=$(basename "$ZDEV")
sudo "${MKFS[@]}" /dev/$ZDEV
sudo mount /dev/$ZDEV "$MNT"; sudo chown "$ME" "$MNT"
measure "ext4 inline_data on zram (zstd)"
sudo umount "$MNT"; udevadm settle || true
for t in 1 2 3 4 5 6 7 8 9 10; do sudo zramctl --reset /dev/$ZDEV 2>/dev/null && break; sleep 1; done
unset ZDEV
rmdir "$MNT"

if [[ $RECORD == 1 ]]; then
  {
    echo
    echo "## Storage cost per file (Phase 0, \`scripts/measure-storage.sh\`)"
    echo
    echo "$N files of 8 bytes, 256 per leaf directory, measured $(date -u +%Y-%m-%d)."
    echo "- *device*: bytes per file the storage itself holds (zram: \`mm_stat\` mem_used; brd: ext4 blocks"
    echo "  in use, since brd keeps every written page; tmpfs: Shmem + Slab that survive \`drop_caches\`)."
    echo "- *Shmem / Slab / page cache*: growth per file with every file freshly written and read once."
    echo "  Slab (inodes, dentries) and page cache are reclaimable on ext4 but not on tmpfs."
    echo "- *Slab after drop*: what stays in slab after \`drop_caches\`."
    echo
    echo "| Storage | device B/file | Shmem B/file | Slab B/file | page cache B/file | Slab after drop | create s | notes |"
    echo "|---|---|---|---|---|---|---|---|"
    printf '%s\n' "${results[@]}"
  } >> "$HERE/docs/measurements.md"
fi
