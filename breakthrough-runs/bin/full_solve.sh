#!/bin/bash
# full_solve.sh BOARD FIRST_EMPTY_PLY CELLS
# Solves BOARD in runs/s_BOARD, validates the solve by sampling, builds
# and validates the WDL tablebase, and packages the bundle. Stops at
# the first step that fails. Appends to /data1/bt-work/chain.log.
set -uo pipefail
board=$1; empty=$2; cells=$3
B=/data1/bt-work
run=$B/runs/s_$board
game=breakthrough_$board
last=$((empty - 1))
exec >> "$B/chain.log" 2>&1
say() { echo "[$(date '+%m-%d %H:%M:%S')] $*"; }
stage() { local t0=$(date +%s); say "START $1"; shift; "$@"; local rc=$?; say "END (status $rc, $(( $(date +%s) - t0 )) s)"; return $rc; }

stage "$board solve" "$B/bin/solve.sh" "$board" "$empty" 300
if ! grep -a -q "^PLY 0 STATS" "$run/bwd_${game}_s.log"; then say "FAILED: $board backward pass did not reach ply 0"; exit 1; fi

stage "$board sampling validation" "$B/bin/resume.sh" "s_$board" "val_$game" ./validate_sample "$game" "$last" 200000 0
grep -a "^TOTAL\|^VALIDATION" "$run/val_$game.log" | cut -c1-200
if ! grep -a -q "VALIDATION PASSED" "$run/val_$game.log"; then say "FAILED: $board sampling validation"; exit 1; fi

DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_CACHE_LIMIT_GIB=100 \
  stage "$board tablebase" "$B/bin/resume.sh" "s_$board" "tb_$game" ./build_wdl_tablebase "$game" "$empty" 0
manifest=$(printf "%s/scratch/%s/wdl-tablebase-v1,first_empty_ply=%03d,backward_ply_max=000.manifest" "$run" "$game" "$empty")
if [ ! -s "$manifest" ]; then say "FAILED: no $board tablebase manifest"; exit 1; fi
cat "$manifest"
stage "$board tablebase validation" "$B/bin/resume.sh" "s_$board" "tbval_$game" ./validate_sample --tablebase "$game" "$manifest" 5000000
grep -a "errors\|^VALIDATION" "$run/tbval_$game.log" | tail -4 | cut -c1-200
if ! grep -a -q "VALIDATION PASSED" "$run/tbval_$game.log"; then say "FAILED: $board tablebase validation"; exit 1; fi
hashes=$(grep -a "_hash=" "$manifest" | cut -d= -f2 | tr '\n' ' ')
(cd "$run" && ./dfa_hash "$cells" $hashes) | awk 'NF==3 {print ($1 == $2 ? "hash ok " : "HASH MISMATCH ") $1, $3 " states"}'
stage "$board bundle" "$B/bin/make_bundle.sh" "$board" "$empty"
grep -a "positions after" "$run"/fwd_${game}_s.log* | sed 's/.*://' | sort -g -r | head -1 | sed 's/^/busiest ply: /'
df -h /data1 | tail -1
say "DONE $board"
