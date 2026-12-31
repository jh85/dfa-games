#!/bin/bash
# prof_step.sh SOURCE_RUN BOARD PLY FIRST_EMPTY_MINUS_1 PREFIX...
# rebuilds one backward step of a solved board from scratch in runs/prof,
# under a prefix command (strace, gdb, time, ...). PLY is the ply whose
# winning set is built; the winning set of PLY+1 is taken from SOURCE_RUN.
set -e
src=/data1/bt-work/runs/$1/scratch; board=$2; ply=$3; last=$4; shift 4
prof=/data1/bt-work/runs/prof
p0=$(printf %03d "$ply"); p1=$(printf %03d $((ply + 1))); l=$(printf %03d "$last")
game=breakthrough_$board
rm -f "$prof/scratch/$game"/backward_step,*
(cd /data1/bt-work && bin/gc_scratch.py runs/prof --delete | tail -1)
mkdir -p "$prof/scratch/$game" "$prof/scratch/dfas_by_hash"
for p in $p0 $p1; do
  h=$(basename "$(readlink "$src/$game/forward,ply=$p")")
  [ -e "$prof/scratch/dfas_by_hash/$h" ] || ln -s "$src/dfas_by_hash/$h" "$prof/scratch/dfas_by_hash/$h"
  ln -sfn "../dfas_by_hash/$h" "$prof/scratch/$game/forward,ply=$p"
done
w=$(basename "$(readlink "$src/$game/forward_backward,forward_ply_max=$l,backward_ply_max=000,ply=$p1,winning")")
[ -e "$prof/scratch/dfas_by_hash/$w" ] || ln -s "$src/dfas_by_hash/$w" "$prof/scratch/dfas_by_hash/$w"
cp -f /data1/bt-work/fast/backward_step "$prof/backward_step"
cd "$prof"
export DFA_GAMES_HASH=${DFA_GAMES_HASH:-layered} DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1
export DFA_GAMES_CACHE_LIMIT_GIB=${DFA_GAMES_CACHE_LIMIT_GIB:-50} DFA_GAMES_PARALLEL_MAX_BYTES=68719476736
exec "$@" ./backward_step "$game" "$ply" "$w"
