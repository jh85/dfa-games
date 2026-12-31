#!/bin/bash
# finish_tb.sh BOARD FIRST_EMPTY_PLY CELLS [CACHE_LIMIT_GIB]
# The steps of full_solve.sh after the solve, for a board that was
# solved with solve_tended.sh (every ply already checked by tend.py):
# builds the WDL tablebase in runs/s_BOARD, validates it by sampling
# (5,000,000 positions per side), checks the SHA-256 names of its four
# DFAs, and makes bundles/breakthrough-BOARD-wdl. Stops at the first
# step that fails. Appends to /data1/bt-work/chain.log.
#
# The cache limit (default 1000) is far above full_solve.sh's 100 so
# that the unions built on the way stay on disk: after a failure,
#   KEEP_CACHE=1 finish_tb.sh ...
# loads them again instead of building them (set the DFA_GAMES_MEM_*
# options that the failed union needs in the environment).
set -uo pipefail
board=$1; empty=$2; cells=$3; limit=${4:-1000}
B=/data1/bt-work
run=$B/runs/s_$board
game=breakthrough_$board
exec >> "$B/chain.log" 2>&1
say() { echo "[$(date '+%m-%d %H:%M:%S')] $*"; }
stage() { local t0=$(date +%s); say "START $1"; shift; "$@"; local rc=$?; say "END (status $rc, $(( $(date +%s) - t0 )) s)"; return $rc; }

if ! grep -a -q "^PLY 0 STATS" "$run/bwd_${game}_s.log"; then say "FAILED: $board is not solved"; exit 1; fi
manifest=$(printf "%s/scratch/%s/wdl-tablebase-v1,first_empty_ply=%03d,backward_ply_max=000.manifest" "$run" "$game" "$empty")

if [ -s "$manifest" ]; then
  say "$board tablebase manifest exists: not building it again"
else
  DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_CACHE_LIMIT_GIB=$limit DFA_GAMES_MEM_VERBOSE=1 \
    stage "$board tablebase" "$B/bin/resume.sh" "s_$board" "tb_$game" ./build_wdl_tablebase "$game" "$empty" 0
fi
if [ ! -s "$manifest" ]; then say "FAILED: no $board tablebase manifest"; exit 1; fi
cat "$manifest"
stage "$board tablebase validation" "$B/bin/resume.sh" "s_$board" "tbval_$game" ./validate_sample --tablebase "$game" "$manifest" 5000000
grep -a "errors\|^VALIDATION" "$run/tbval_$game.log" | tail -4 | cut -c1-200
if ! grep -a -q "VALIDATION PASSED" "$run/tbval_$game.log"; then say "FAILED: $board tablebase validation"; exit 1; fi
hashes=$(grep -a "_hash=" "$manifest" | cut -d= -f2 | tr '\n' ' ')
say "START $board hash check"
(cd "$run" && ./dfa_hash "$cells" $hashes) | awk 'NF==3 {print ($1 == $2 ? "hash ok " : "HASH MISMATCH ") $1, $3 " states"}' | tee "$run/hash_check.txt"
if [ "$(grep -c '^hash ok ' "$run/hash_check.txt")" != 4 ]; then say "FAILED: $board hash check"; exit 1; fi
stage "$board bundle" "$B/bin/make_bundle.sh" "$board" "$empty" || { say "FAILED: $board bundle"; exit 1; }
grep -a "positions after" "$run"/fwd_${game}_s.log* | sed 's/.*://' | sort -g -r | head -1 | sed 's/^/busiest ply: /'
df -h /data1 | tail -1
say "DONE $board tablebase and bundle"
