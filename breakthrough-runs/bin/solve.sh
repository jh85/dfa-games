#!/bin/bash
# usage: solve.sh BOARD FIRST_EMPTY_PLY [CACHE_LIMIT_GIB]
# Full strong solve of Breakthrough on BOARD (WIDTHxHEIGHT) with the fast
# options, in /data1/bt-work/runs/s_BOARD. FIRST_EMPTY_PLY is the first ply
# with no positions: WIDTH * (4 * HEIGHT - 10) + 2 for HEIGHT >= 5 (the run
# stops after the forward pass if the number is wrong).
set -uo pipefail
board=$1; empty=$2; limit=${3:-300}
run=$(/data1/bt-work/bin/mkrun.sh /data1/bt-work/fast "s_$board")
# a rerun continues from the plies that are saved under their names.
# intermediate DFAs and temporary files of the earlier process are
# deleted first: the new process does not know them, so its cache limit
# would not cover them.
/data1/bt-work/bin/gc_scratch.py "$run" --delete | tail -1
for f in "$run"/fwd_*_s.log "$run"/bwd_*_s.log; do
  if [ -e "$f" ]; then mv -f "$f" "$f.before_rerun"; fi
done
date
DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=$limit \
  /data1/bt-work/bin/run_solve.sh "$run" "breakthrough_$board" "$empty" s
date
/data1/bt-work/bin/peak.py "$run/scratch" "breakthrough_$board"
grep -a "^built" "$run/bwd_breakthrough_${board}_s.log" | awk '{s+=$(NF-1); if($(NF-1)>m) m=$(NF-1)} END{printf "backward: %d DFAs built, total states %.3e, largest %d\n", NR, s, m}'
