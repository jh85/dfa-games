#!/bin/bash
# offload_cold.sh — move oldest immutable dfas_by_hash entries to cold storage.
# Entries are content-addressed and immutable once written; each move is
# verified (file manifest + SHA-256, both sides) before the local copy is
# deleted and replaced with a symlink. Oldest-first; skips entries younger
# than MIN_AGE_SEC (write-race safety when the solver is running).
#
# usage:
#   offload_cold.sh topup <avail_target_kib>   # move until /data1 avail >= target
#   offload_cold.sh once  <bytes_to_move>      # move approximately this many bytes

set -u

SRC=/data1/dfa-games/src/scratch/dfas_by_hash
DEST=${OFFLOAD_DEST:-/mnt/dfa-cold/dfas_by_hash}   # 2026-09-25: override to e.g. /mnt2/dfa-cold/dfas_by_hash
LOG=/data1/dfa-games/src/offload.log
MIN_AGE_SEC=3600
MODE=${1:-topup}
ARG=${2:-314572800}   # default: topup to 300 GiB avail
BWLIMIT_KB=${OFFLOAD_BW_KB:-61440}   # rsync throttle, KiB/s (default 60 MiB/s)

exec 9>/data1/dfa-games/src/.offload.lock
if ! flock -n 9; then
  echo "$(date -Is) another offload run holds the lock; exiting" >> "$LOG"
  exit 0
fi

mkdir -p "$DEST"

# never offload entries referenced by the solution checkpoints or the
# per-ply move machinery (hot cache); keep them local on /data1
KEEP=/data1/dfa-games/src/.offload_keep
{
  find /data1/dfa-games/src/scratch/breakthrough_6x6 /data1/dfa-games/src/scratch/breakthrough_6x5 /data1/dfa-games/src/scratch/breakthrough_5x6 /data1/dfa-games/src/scratch/move_nodes -type l 2>/dev/null \
    | while read -r l; do readlink "$l"; done | grep -aoE '[0-9a-f]{64}'
} | sort -u > "$KEEP.keep_new"
mv "$KEEP.keep_new" "$KEEP"

avail_kib() { df -k --output=avail /data1 | tail -1 | tr -d ' '; }

moved_bytes=0

for dir in $(find "$SRC" -mindepth 1 -maxdepth 1 -type d -mmin +$((MIN_AGE_SEC / 60)) -printf '%T@ %p\n' | sort -n | awk '{print $2}'); do
  hash=$(basename "$dir")
  target="$DEST/$hash"
  link="$SRC/$hash"

  [ -e "$link" ] || continue          # vanished mid-pass
  [ -L "$link" ] && continue          # already offloaded
  grep -qx "$hash" "$KEEP" && continue # solution checkpoint or hot move cache: keep local

  if [ "$MODE" = "topup" ]; then
    if [ "$(avail_kib)" -ge "$ARG" ]; then
      echo "$(date -Is) topup target reached: avail=$(avail_kib)k" >> "$LOG"
      break
    fi
  else
    if [ "$moved_bytes" -ge "$ARG" ]; then
      echo "$(date -Is) once target reached: moved=$moved_bytes" >> "$LOG"
      break
    fi
  fi

  bytes=$(du -sb "$dir" 2>/dev/null | cut -f1)
  echo "$(date -Is) moving $hash ($bytes bytes) avail=$(avail_kib)k" >> "$LOG"

  if ! rsync -a --bwlimit="$BWLIMIT_KB" "$dir/" "$target.tmp.$$/" 2>> "$LOG"; then
    echo "$(date -Is) COPY FAIL $hash; dest removed, source kept" >> "$LOG"
    rm -rf "$target.tmp.$$"
    continue
  fi
  mv "$target.tmp.$$" "$target"

  if (cd "$dir" && find . -type f -printf '%P %s\n' | sort) | cmp -s - <(cd "$target" && find . -type f -printf '%P %s\n' | sort) \
     && diff -q <(cd "$dir" && find . -type f -print0 | sort -z | xargs -0 sha256sum) \
                <(cd "$target" && find . -type f -print0 | sort -z | xargs -0 sha256sum) > /dev/null; then
    rm -rf "$dir"
    ln -s "$target" "$link"
    moved_bytes=$((moved_bytes + bytes))
    echo "$(date -Is) OK $hash moved_total=$moved_bytes avail=$(avail_kib)k" >> "$LOG"
  else
    echo "$(date -Is) VERIFY FAIL $hash; dest removed, source kept" >> "$LOG"
    rm -rf "$target"
  fi
done

echo "$(date -Is) offload pass done mode=$MODE arg=$ARG bwlimit=${BWLIMIT_KB}k moved=$moved_bytes avail=$(avail_kib)k" >> "$LOG"
