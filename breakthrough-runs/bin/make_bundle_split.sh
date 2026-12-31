#!/bin/bash
# make_bundle_split.sh BOARD FIRST_EMPTY_PLY [BUNDLE_NAME]
# Like make_bundle.sh, for a tablebase in the compressed-dfa-wdl-v2
# format (build_wdl_tablebase_split: the winning positions of each side
# in several DFAs): packages it as
# /data1/bt-work/bundles/breakthrough-BOARD-wdl (or BUNDLE_NAME) with
# manifest.txt, dfas_by_hash/<every DFA of the manifest> and
# tools/query.py. The DFA files are hard links to the run's scratch.
# Prints the exact position counts for the README.
set -euo pipefail
board=$1; empty=$2; name=${3:-breakthrough-$board-wdl}
run=/data1/bt-work/runs/s_$board
manifest=$(printf "%s/scratch/breakthrough_%s/wdl-tablebase-v2,first_empty_ply=%03d,backward_ply_max=000.manifest" "$run" "$board" "$empty")
bundle=/data1/bt-work/bundles/$name
mkdir -p "$bundle/dfas_by_hash" "$bundle/tools"
cp -f "$manifest" "$bundle/manifest.txt"
cp -f /data1/bt-work/tools/query_v2.py "$bundle/tools/query.py"
grep "_hash=" "$manifest" | while IFS== read -r key hash; do
  if [ ! -d "$bundle/dfas_by_hash/$hash" ]; then
    cp -al "$(readlink -f "$run/scratch/dfas_by_hash/$hash")" "$bundle/dfas_by_hash/$hash"
  fi
  echo "${key%_hash} $hash $(/data1/bt-work/tools/dfa_count "$bundle/dfas_by_hash/$hash" | cut -d' ' -f2) positions, $(du -sh "$bundle/dfas_by_hash/$hash" | cut -f1)"
done
echo "$bundle"
