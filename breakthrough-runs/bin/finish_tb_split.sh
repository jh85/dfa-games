#!/bin/bash
# finish_tb_split.sh BOARD FIRST_EMPTY_PLY CELLS [CACHE_LIMIT_GIB]
# finish_tb.sh for a board whose winning DFAs do not fit in one DFA
# (layers of more than 2^32 states): builds the WDL tablebase in the
# compressed-dfa-wdl-v2 format with build_wdl_tablebase_split (winning
# positions of each side in parts, by the top row of the board),
# validates it by sampling (5,000,000 positions per side), checks the
# SHA-256 names of its DFAs, and makes the bundle. Stops at the first
# step that fails. Appends to /data1/bt-work/chain.log.
#
# Every step that is already done is skipped, so after a failure or a
# power cut the same command continues (after a power cut check the
# saved results first: tools/verify_named.py BOARD; the build does not
# fsync). Per side: "split" saves every ply's winning set cut into the
# parts (pieces), then each part is the union of its pieces, and its
# pieces are deleted once it is saved.
#
# environment: PART_ORDER (default "x1 x2plus x0": the order the parts
# of a side are built in, largest first so that its pieces go first),
# BUNDLE_NAME (default breakthrough-BOARD-wdl), TB_SAMPLES (5000000),
# DFA_GAMES_TB_PARTS (see build_wdl_tablebase_split.cpp).
set -uo pipefail
board=$1; empty=$2; cells=$3; limit=${4:-50}
B=/data1/bt-work
run=$B/runs/s_$board
game=breakthrough_$board
samples=${TB_SAMPLES:-5000000}
exec >> "$B/chain.log" 2>&1
say() { echo "[$(date '+%m-%d %H:%M:%S')] $*"; }
stage() { local t0=$(date +%s); say "START $1"; shift; "$@"; local rc=$?; say "END (status $rc, $(( $(date +%s) - t0 )) s)"; return $rc; }
tb() { local tag=$1; shift; DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_CACHE_LIMIT_GIB=$limit DFA_GAMES_MEM_VERBOSE=1 \
         "$B/bin/resume.sh" "s_$board" "$tag" ./build_wdl_tablebase_split "$game" "$empty" 0 "$@"; }

if ! grep -a -q "^PLY 0 STATS" "$run/bwd_${game}_s.log"; then say "FAILED: $board is not solved"; exit 1; fi
names=$run/scratch/$game
prefix=$(printf "wdl-tablebase-v2,first_empty_ply=%03d,backward_ply_max=000" "$empty")
manifest="$names/$prefix.manifest"

if [ -s "$manifest" ]; then
  say "$board split tablebase manifest exists: not building it again"
else
  parts=$(cd "$run" && "$B/fast/build_wdl_tablebase_split" "$game" "$empty" 0 parts 2> /dev/null | grep -E '^[A-Za-z0-9]+ [x-]+(,[x-]+)*$' | cut -d' ' -f1 | tr '\n' ' ')
  if [ -z "$parts" ]; then say "FAILED: could not list the parts"; exit 1; fi
  order=""
  for p in ${PART_ORDER:-x1 x2plus x0}; do case " $parts " in *" $p "*) order="$order $p";; esac; done
  for p in $parts; do case " $order " in *" $p "*) ;; *) order="$order $p";; esac; done
  say "$board split tablebase: parts$order"
  for side in 0 1; do
    todo=""
    for p in $order; do [ -e "$names/$prefix,side=$side,part=$p,winning" ] || todo="$todo $p"; done
    if [ -z "$todo" ]; then say "$board side $side: every part is built"; continue; fi
    stage "$board split side $side" tb "tbs_split_s$side" split "$side"
    if ! grep -a -q "^SPLIT DONE side $side" "$run/tbs_split_s$side.log"; then say "FAILED: $board split side $side"; tail -3 "$run/tbs_split_s$side.log" | cut -c1-300; exit 1; fi
    grep -a "^SPLIT ply" "$run/tbs_split_s$side.log" | awk '{n++; w+=$4; s+=$NF} END{if(n) printf "   %d plies split: %.4e states in, %.4e states in pieces (x%.3f)\n", n, w, s, s/w}'
    df -h /data1 | tail -1
    for p in $todo; do
      stage "$board union side $side part $p" tb "tbs_union_s${side}_$p" union "$side" "$p"
      if [ ! -e "$names/$prefix,side=$side,part=$p,winning" ]; then say "FAILED: $board union side $side part $p"; tail -3 "$run/tbs_union_s${side}_$p.log" | cut -c1-300; exit 1; fi
      grep -a "^PART side" "$run/tbs_union_s${side}_$p.log" | cut -c1-200
      # the part is saved without fsync: have it on the disk before
      # the pieces it was made from go
      sync
      rm -f "$names/$prefix,side=$side,part=$p,ply="*",winning"
      "$B/bin/gc_scratch.py" "$run" --delete | head -2 | tail -1
      df -h /data1 | tail -1
    done
  done
  stage "$board split tablebase manifest" tb "tbs_manifest" manifest
fi
if [ ! -s "$manifest" ]; then say "FAILED: no $board split tablebase manifest"; exit 1; fi
cat "$manifest"
stage "$board split tablebase validation" "$B/bin/resume.sh" "s_$board" "tbval2_$game" ./validate_sample --tablebase "$game" "$manifest" "$samples"
grep -a "errors\|^VALIDATION" "$run/tbval2_$game.log" | tail -4 | cut -c1-200
if ! grep -a -q "VALIDATION PASSED" "$run/tbval2_$game.log"; then say "FAILED: $board split tablebase validation"; exit 1; fi
hashes=$(grep -a "_hash=" "$manifest" | cut -d= -f2 | tr '\n' ' ')
count=$(echo $hashes | wc -w)
say "START $board hash check ($count DFAs)"
(cd "$run" && ./dfa_hash "$cells" $hashes) | awk 'NF==3 {print ($1 == $2 ? "hash ok " : "HASH MISMATCH ") $1, $3 " states"}' | tee "$run/hash_check_split.txt"
say "END hash check"
if [ "$(grep -c '^hash ok ' "$run/hash_check_split.txt")" != "$count" ]; then say "FAILED: $board hash check"; exit 1; fi
stage "$board bundle" "$B/bin/make_bundle_split.sh" "$board" "$empty" ${BUNDLE_NAME:-} || { say "FAILED: $board bundle"; exit 1; }
df -h /data1 | tail -1
say "DONE $board split tablebase and bundle"
