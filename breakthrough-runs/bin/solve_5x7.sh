#!/bin/bash
# Full strong solve of 5x7 Breakthrough with the fast options.
set -uo pipefail
run=$(/data1/bt-work/bin/mkrun.sh /data1/bt-work/fast s_5x7)
date
DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=300 \
  /data1/bt-work/bin/run_solve.sh "$run" breakthrough_5x7 ${1:-92} s
date
/data1/bt-work/bin/peak.py "$run/scratch" breakthrough_5x7
grep -a "^built" "$run/bwd_breakthrough_5x7_s.log" | awk '{s+=$(NF-1); if($(NF-1)>m) m=$(NF-1)} END{printf "backward: %d DFAs built, total states %.3e, largest %d\n", NR, s, m}'
