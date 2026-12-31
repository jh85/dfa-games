#!/bin/bash
# usage: tbstep.sh BOARD CELLS BUNDLE_DIR SIDE [VAR=VALUE...]
# One backward step on the whole tablebase in BUNDLE_DIR (see
# backward_step.cpp, --tablebase): builds the positions SIDE wins from
# the other side's sets, in runs/tb_BOARD, and compares the SHA-256 of
# the result with the manifest. Exercises every operation of the solve
# on DFAs the size of the whole tablebase.
set -uo pipefail
board=$1; cells=$2; bundle=$3; side=$4; shift 4
B=/data1/bt-work
game=breakthrough_$board
run=$B/runs/tb_$board
other=$((1 - side))
get() { grep "^$1=" "$bundle/manifest.txt" | cut -d= -f2; }
r=$(get side${side}_reachable_hash); ro=$(get side${other}_reachable_hash)
wo=$(get side${other}_winning_hash); want=$(get side${side}_winning_hash)
mkdir -p "$run"
for f in backward_step dfa_hash setup-scratch.sh; do cp -f "$B/fast/$f" "$run/$f"; done
(cd "$run" && mkdir -p scratch && ./setup-scratch.sh)
if [ -d "$run/scratch/$game" ]; then rm -f "$run/scratch/$game"/tablebase_step,*; fi
for h in $r $ro $wo; do
  [ -e "$run/scratch/dfas_by_hash/$h" ] || ln -s "$(realpath "$bundle")/dfas_by_hash/$h" "$run/scratch/dfas_by_hash/$h"
done
# keep the operands (links) and delete what earlier steps left behind
find "$run/scratch/dfas_by_hash" -mindepth 1 -maxdepth 1 -type d -exec rm -rf {} +
for d in "$run"/scratch/*_cache "$run/scratch/move_nodes" "$run/scratch/temp" "$run/scratch/binarydfa"; do find "$d" -mindepth 1 -delete; done
cd "$run"
log=step_side$side.log
date
{ /usr/bin/time -v env DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=300 DFA_GAMES_PARALLEL_MAX_BYTES=68719476736 DFA_GAMES_MEM_VERBOSE=1 "$@" ./backward_step "$game" --tablebase "$side" "$r" "$ro" "$wo"; } > "$log" 2>&1
date
grep -a "^STEP\|Elapsed\|Maximum resident\|Exit status" "$log"
grep -a "^built" "$log" | awk '{s+=$(NF-1); if($(NF-1)>m) m=$(NF-1)} END{printf "DFAs built %d, total states %.3e, largest %d\n", NR, s, m}'
grep -a -o "RssAnon=[0-9.]*GiB" "$log" | sed 's/RssAnon=//;s/GiB//' | sort -g | tail -1 | sed 's/^/peak RssAnon GiB: /'
grep -a "^build_quadratic_mem pairs" "$log" | awk '{for(i=1;i<=NF;i++){split($i,a,"="); if(a[1]=="maxpairs"&&a[2]+0>m)m=a[2]+0; if(a[1]=="wide")w+=a[2]; if(a[1]=="spilled")sp+=a[2]}} END{printf "kernel: largest layer %d pairs, wide layers %d, spilled layers %d\n", m, w, sp}'
W=$(basename "$(readlink "scratch/$game/tablebase_step,ply=00$side,winning")")
got=$(./dfa_hash "$cells" "$W" 2>/dev/null | awk -v w="$W" '$1==w && NF==3 {print $2}')
echo "side $side winning sha256: $got"
echo "manifest:              $want"
if [ -n "$got" ] && [ "$got" = "$want" ]; then echo "PASS side $side: the step reproduces the tablebase"; else echo "FAIL side $side"; fi
