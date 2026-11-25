#!/usr/bin/env bash
# RAM storage for the curl machine: ext4 with inline_data on a zram device
# (chosen in Phase 0, see docs/measurements.md). Needs sudo.
#
#   ramdisk.sh create MOUNTPOINT [FILES]   make, format and mount; chown to $USER
#   ramdisk.sh destroy MOUNTPOINT          unmount and free the device
#   ramdisk.sh device MOUNTPOINT           print the block device behind it
#   ramdisk.sh usage MOUNTPOINT            inodes / bytes used, zram memory
#
# FILES is the number of files the machine needs (default: 2.4M, which is
# the generated tables plus DOOM's memory words); the inode count is FILES
# plus 30% (frames, checkpoints of the run itself, margin). The device size
# only bounds the uncompressed contents; zram allocates on write.
set -euo pipefail

cmd=${1:-}; mnt=${2:-}
[[ -n "$cmd" && -n "$mnt" ]] || { sed -n '2,13p' "$0"; exit 2; }

device_of() { findmnt -n -o SOURCE --target "$1" 2>/dev/null || true; }

case "$cmd" in
create)
  files=${3:-2400000}
  inodes=$(( files * 13 / 10 + 100000 ))
  # 256-byte inodes, plus ~4 KiB per directory of 64-256 entries, plus frames
  size_mib=$(( inodes * 256 / 1048576 + files / 64 * 4 / 1024 + 2048 ))
  if mountpoint -q "$mnt"; then echo "ramdisk: $mnt is already mounted" >&2; exit 1; fi
  sudo modprobe zram
  dev=$(sudo zramctl --find --size "${size_mib}M" --algorithm zstd)
  [[ -n "$dev" ]] || { echo "ramdisk: no free zram device" >&2; exit 1; }
  sudo mkfs.ext4 -q -F -O inline_data,^has_journal -I 256 -N "$inodes" -m 0 \
       -E lazy_itable_init=0,lazy_journal_init=0 -L curlmachine "$dev"
  sudo mkdir -p "$mnt"
  sudo mount -o noatime,nodiratime "$dev" "$mnt"
  sudo chown "$(id -u):$(id -g)" "$mnt"
  # keep it out of locate's index
  if [[ -f /etc/updatedb.conf ]] && ! grep -q "$mnt" /etc/updatedb.conf; then
    sudo sed -i "s|^PRUNEPATHS=\"|PRUNEPATHS=\"$mnt |" /etc/updatedb.conf || true
  fi
  echo "ramdisk: $dev (${size_mib} MiB, $inodes inodes) mounted on $mnt"
  ;;
destroy)
  dev=$(device_of "$mnt")
  if mountpoint -q "$mnt"; then sudo umount "$mnt"; fi
  if [[ "$dev" == /dev/zram* ]]; then
    udevadm settle || true
    for _ in 1 2 3 4 5 6 7 8 9 10; do sudo zramctl --reset "$dev" 2>/dev/null && break; sleep 1; done
  fi
  echo "ramdisk: $mnt released"
  ;;
device)
  device_of "$mnt"
  ;;
usage)
  dev=$(device_of "$mnt")
  df -i "$mnt" | tail -1 | awk '{printf "inodes used %s of %s\n", $3, $2}'
  df -B1 "$mnt" | tail -1 | awk '{printf "bytes used %s of %s\n", $3, $2}'
  if [[ "$dev" == /dev/zram* ]]; then
    read -r orig compr used _ < "/sys/block/$(basename "$dev")/mm_stat"
    echo "zram: data $((orig >> 20)) MiB, compressed $((compr >> 20)) MiB, RAM used $((used >> 20)) MiB"
  fi
  ;;
*)
  echo "ramdisk: unknown command $cmd" >&2; exit 2 ;;
esac
