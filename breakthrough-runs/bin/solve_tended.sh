#!/bin/bash
# usage: solve_tended.sh BOARD FIRST_EMPTY_PLY COLD_DIR [FREE_TARGET_GIB]
# Solves BOARD in runs/s_BOARD (solve.sh) with tend.py looking after the
# run: every finished ply is checked by sampling, cold plies are moved
# to COLD_DIR when /data1 has less than FREE_TARGET_GIB free (default
# 600), and the solver is paused if the disk is about to fill up.
# Running it again after a crash continues from the last finished ply.
# Appends to /data1/bt-work/chain.log.
set -uo pipefail
board=$1; empty=$2; cold=$3; target=${4:-600}
B=/data1/bt-work
run=$B/runs/s_$board
game=breakthrough_$board
exec >> "$B/chain.log" 2>&1
say() { echo "[$(date '+%m-%d %H:%M:%S')] $*"; }
if pgrep -f "tend.py $run " > /dev/null; then say "tend.py is already running for $run"; exit 1; fi
mkdir -p "$run"
(cd "$run" && mkdir -p scratch/dfas_by_hash)
say "START $board tended solve (cold storage $cold, offload below $target GiB free)"
t0=$(date +%s)
setsid nohup "$B/bin/tend.py" "$run" "$game" "$empty" "$cold" --free-target-gib "$target" >> "$run.tend.log" 2>&1 < /dev/null &
tend=$!
DFA_GAMES_MEM_VERBOSE=1 "$B/bin/solve.sh" "$board" "$empty" 300
rc=$?
say "solver ended (status $rc, $(( $(date +%s) - t0 )) s)"
wait $tend; trc=$?
say "tend.py ended (status $trc)"
tail -3 "$run.tend.log"
grep -c " checked in " "$run.tend.log" | sed 's/^/plies checked: /'
grep -c " moved to " "$run.tend.log" | sed 's/^/sets moved to cold storage: /'
if grep -a -q "^PLY 0 STATS" "$run/bwd_${game}_s.log" && [ "$trc" = 0 ]; then
  grep -a "^PLY 0 STATS" "$run/bwd_${game}_s.log"
  say "DONE $board: solved and every ply checked"
else
  say "FAILED $board (solver status $rc, tend.py status $trc)"; exit 1
fi
