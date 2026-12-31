#!/bin/bash
# usage: park_runs.sh BOARD:FIRST_EMPTY_PLY ...
# Moves the per-ply sets of finished solves (runs/s_BOARD) to
# /hdd/bt-cold/BOARD with tend.py: every ply is checked by sampling
# first, each copy is verified, and a symbolic link is left behind, so
# the run directory stays usable. Log: /data1/bt-work/park.log
set -uo pipefail
B=/data1/bt-work
exec >> "$B/park.log" 2>&1
for item in "$@"; do
  board=${item%%:*}; empty=${item##*:}
  echo "[$(date '+%m-%d %H:%M:%S')] START $board: $(df -h --output=avail /data1 | tail -1) free"
  "$B/bin/tend.py" "$B/runs/s_$board" "breakthrough_$board" "$empty" "/hdd/bt-cold/$board" \
      --free-target-gib 100000 --no-wait --threads 16 > "$B/runs/s_$board.park.log" 2>&1
  rc=$?
  echo "[$(date '+%m-%d %H:%M:%S')] END $board: tend.py status $rc, $(grep -c ' moved to ' "$B/runs/s_$board.park.log") sets moved, $(df -h --output=avail /data1 | tail -1) free"
  tail -1 "$B/runs/s_$board.park.log"
  if [ $rc != 0 ]; then echo "STOPPED after $board"; exit 1; fi
done
echo "[$(date '+%m-%d %H:%M:%S')] all parked: $*"
