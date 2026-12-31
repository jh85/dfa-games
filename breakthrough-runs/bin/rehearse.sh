#!/bin/bash
# rehearse.sh BOARD FIRST_EMPTY_PLY REFERENCE_RUN
# Solves BOARD again in runs/t_BOARD with tend.py moving every cold ply
# to /hdd/bt-cold-test/BOARD while the solver runs, then compares the
# names of all results with those of REFERENCE_RUN (the names are content
# hashes) and reports files that the solver kept open after they moved.
set -uo pipefail
board=$1; empty=$2; ref=$3
B=/data1/bt-work
game=breakthrough_$board
run=$B/runs/t_$board
cold=/hdd/bt-cold-test/$board
rm -rf "$run" "$run.val" "$run.swap" "$cold"
$B/bin/mkrun.sh $B/fast "t_$board" > /dev/null
$B/bin/tend.py "$run" "$game" "$empty" "$cold" --free-target-gib 100000 --interval 5 --threads 16 --min-offload-mib 16 > "$run.tend.log" 2>&1 &
tend=$!
( # which moved files does the solver still hold?
  while kill -0 $tend 2>/dev/null; do
    for pid in $(pgrep -x build_forward_b); do
      grep "\.swap/.*(deleted)" /proc/$pid/maps 2>/dev/null | awk -v t="$(date +%T)" '{print t, $(NF-1)}' | sort -u
    done
    sleep 20
  done ) > "$run.held.log" 2>&1 &
DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=300 DFA_GAMES_MEM_VERBOSE=1 \
  $B/bin/run_solve.sh "$run" "$game" "$empty" s
wait $tend; echo "tend.py status $?"
tail -4 "$run.tend.log"
echo "plies moved: $(grep -c ' moved to ' "$run.tend.log"), checked: $(grep -c ' checked in ' "$run.tend.log")"
echo "links in dfas_by_hash: $(find "$run/scratch/dfas_by_hash" -maxdepth 1 -type l | wc -l); cold directories: $(ls "$cold" | wc -l)"
echo "moved files seen open in the solver: $(awk '{print $2}' "$run.held.log" | sort -u | wc -l) (samples: $(wc -l < "$run.held.log"))"
names() { (cd "$1/scratch/$game" && for n in *; do echo "$n $(basename "$(readlink "$n")")"; done | sort); }
if diff <(names "$B/runs/$ref") <(names "$run") > "$run.names.diff"; then
  echo "PASS: all $(names "$run" | wc -l) results have the names of $ref"
else
  echo "FAIL: results differ from $ref, see $run.names.diff"
fi
