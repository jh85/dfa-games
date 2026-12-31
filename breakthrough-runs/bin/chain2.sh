#!/bin/bash
# chain2.sh: 7x5, then 4x11. Appends to /data1/bt-work/chain.log.
set -uo pipefail
B=/data1/bt-work
log=$B/chain.log
say() { echo "[$(date '+%m-%d %H:%M:%S')] $*" >> "$log"; }
free_gb() { df --output=avail -BG /data1 | tail -1 | tr -dc 0-9; }

# keeps the disk from filling up: frees my own finished runs first (their
# bundles are hard links and stay), and as a last resort pauses the solver
# and ends the chain so that somebody looks at it.
main=$$
(
  while sleep 60; do
    f=$(free_gb)
    if [ "$f" -lt 150 ]; then
      for old in s_4x10 s_5x7 s_7x5; do
        if [ -d "$B/runs/$old/scratch" ] && ! pgrep -f "breakthrough_${old#s_} " > /dev/null; then
          say "disk low ($f GB free): deleting runs/$old/scratch (its bundle stays)"; rm -rf "$B/runs/$old/scratch"; break
        fi
      done
    fi
    if [ "$(free_gb)" -lt 40 ]; then
      say "DISK NEARLY FULL: pausing the solver (kill -CONT to continue after freeing space)"
      pkill -STOP -x build_forward_b; pkill -STOP -x build_wdl_table
      kill "$main"; exit 1
    fi
  done
) &
watchdog=$!
trap 'kill $watchdog 2>/dev/null' EXIT

"$B/bin/full_solve.sh" 7x5 72 35 || { say "CHAIN STOPPED at 7x5"; exit 1; }

if [ "$(free_gb)" -lt 1400 ]; then
  say "freeing the per-ply sets of 7x5 before 4x11 (bundle validated; $(free_gb) GB free)"
  rm -rf "$B/runs/s_7x5/scratch"
fi
"$B/bin/full_solve.sh" 4x11 138 44 || { say "CHAIN STOPPED at 4x11"; exit 1; }
say "CHAIN2 DONE"
