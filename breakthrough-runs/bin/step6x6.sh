#!/bin/bash
# usage: step6x6.sh PLY [VAR=VALUE...]
# Recomputes the positions won at ply PLY of 6x6 Breakthrough from the
# finished tablebase bundle (see backward_step.cpp) in runs/h_6x6 and
# compares the SHA-256 of the result with the one in the original run's log.
set -uo pipefail
ply=$1; shift
S=/tmp/claude-1000/s/584918887500/scratchpad
cd /data1/bt-work/runs/h_6x6
s0=84c44ea2b1e42b59fe3a66a237fc059236bd67848975c5ce44fbe5a028f339de
s1=e9039ef393fff429c9345eb497a133f3a4d06863b95b452febff638e6d2b9eb0
if [ $((ply % 2)) = 0 ]; then nh=$s1; else nh=$s0; fi
pl=$(printf "%03d" "$ply")
date
{ /usr/bin/time -v env DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=200 DFA_GAMES_PARALLEL_MAX_BYTES=68719476736 "$@" ./backward_step breakthrough_6x6 "$ply" "$nh"; } > "step_$ply.log" 2>&1
date
grep -a "^STEP\|Elapsed\|Maximum resident\|Exit status" "step_$ply.log"
grep -a "^built" "step_$ply.log" | awk '{s+=$(NF-1); if($(NF-1)>m) m=$(NF-1)} END{printf "DFAs built %d, total states %.3e, largest %d\n", NR, s, m}'
W=$(basename "$(readlink "scratch/breakthrough_6x6/backward_step,ply=$pl,winning")")
got=$(./dfa_hash 36 "$W" 2>/dev/null | awk -v w="$W" '$1==w && NF==3 {print $2}')
want=$(awk -v p="$ply" '$1==p {print $5}' "$S/ref_6x6_plies.txt")
echo "ply $ply winning sha256: $got"
echo "original run's log:     $want"
if [ -n "$got" ] && [ "$got" = "$want" ]; then echo "PASS ply $ply: identical to the original run"; else echo "FAIL ply $ply"; fi
