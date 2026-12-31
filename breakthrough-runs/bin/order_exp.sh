#!/bin/bash
# usage: order_exp.sh GAME FIRST_EMPTY_PLY NAME
# Solves GAME (any registered variant, e.g. breakthroughcw_4x6) with the fast
# options and prints the peak sizes of its results.
set -uo pipefail
game=$1; empty=$2; name=$3
run=$(/data1/bt-work/bin/mkrun.sh /data1/bt-work/fast "$name")
DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=${LIMIT:-20} \
  /data1/bt-work/bin/run_solve.sh "$run" "$game" "$empty" o 2>&1 | grep -E "Elapsed|PLY 0|scratch|forward pass|too large"
/data1/bt-work/bin/peak.py "$run/scratch" "$game"
grep -a "^built" "$run/bwd_${game}_o.log" | awk '{s+=$(NF-1); if($(NF-1)>m) m=$(NF-1)} END{printf "backward: %d DFAs built, total states %.3e, largest %d\n", NR, s, m}'
