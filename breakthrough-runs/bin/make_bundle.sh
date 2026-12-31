#!/bin/bash
# make_bundle.sh BOARD FIRST_EMPTY_PLY
# Packages the WDL tablebase of a finished solve in runs/s_BOARD (after
# build_wdl_tablebase) as /data1/bt-work/bundles/breakthrough-BOARD-wdl, in
# the layout of the 6x6 bundle: manifest.txt, dfas_by_hash/<4 DFAs>,
# tools/query.py. The DFA files are hard links to the run's scratch, so
# the bundle takes no extra space and survives the scratch being deleted.
# Prints the exact position counts for the README.
set -euo pipefail
board=$1; empty=$2
run=/data1/bt-work/runs/s_$board
manifest=$(printf "%s/scratch/breakthrough_%s/wdl-tablebase-v1,first_empty_ply=%03d,backward_ply_max=000.manifest" "$run" "$board" "$empty")
bundle=/data1/bt-work/bundles/breakthrough-$board-wdl
mkdir -p "$bundle/dfas_by_hash" "$bundle/tools"
cp -f "$manifest" "$bundle/manifest.txt"
cp -f /data1/dfa-games-6x6-clean/dist/tools/query.py "$bundle/tools/query.py"
for key in side0_reachable side0_winning side1_reachable side1_winning; do
  hash=$(grep "^${key}_hash=" "$manifest" | cut -d= -f2)
  if [ ! -d "$bundle/dfas_by_hash/$hash" ]; then
    cp -al "$(readlink -f "$run/scratch/dfas_by_hash/$hash")" "$bundle/dfas_by_hash/$hash"
  fi
  echo "$key $hash $(/data1/bt-work/tools/dfa_count "$bundle/dfas_by_hash/$hash" | cut -d' ' -f2) positions, $(du -sh "$bundle/dfas_by_hash/$hash" | cut -f1)"
done
echo "$bundle"
