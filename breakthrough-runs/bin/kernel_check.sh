#!/bin/bash
# usage: kernel_check.sh NAME BOARD FIRST_EMPTY_PLY [VAR=VALUE...]
# Solves breakthrough_BOARD in a fresh run directory with the given
# environment and compares every named result with the reference hashes.
set -uo pipefail
name=$1; board=$2; empty=$3; shift 3
S=/tmp/claude-1000/s/584918887500/scratchpad
rm -rf "/data1/bt-work/runs/$name"
run=$(/data1/bt-work/bin/mkrun.sh /data1/bt-work/fast "$name")
env DFA_GAMES_NO_SYNC=1 DFA_GAMES_CACHE_LIMIT_GIB=5 "$@" /data1/bt-work/bin/run_solve.sh "$run" "breakthrough_$board" "$empty" k > "$run/solve.out" 2>&1
grep -a -E "Elapsed" "$run/solve.out" | tr '\n' ' '; echo
/data1/bt-work/bin/list_hashes.sh "$run/scratch" "breakthrough_$board" > "$S/${name}.txt"
/data1/bt-work/bin/cmp_hashes.sh "$S/ref_$board.txt" "$S/${name}.txt" "$name [$*]"
rm -rf "$run/scratch"
