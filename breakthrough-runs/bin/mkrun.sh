#!/bin/bash
# usage: mkrun.sh TREE NAME
# Makes /data1/bt-work/runs/NAME: a directory with its own empty scratch/
# that runs the binaries built in TREE (copied, so that rebuilding TREE
# does not change a run in progress).
set -euo pipefail
tree=$1; name=$2
run=/data1/bt-work/runs/$name
mkdir -p "$run"
for f in build_forward build_forward_backward build_wdl_tablebase query_wdl_tablebase bench_binary setup-scratch.sh; do
  if [ -e "$tree/$f" ]; then cp -f "$tree/$f" "$run/$f"; fi
done
(cd "$run" && mkdir -p scratch && ./setup-scratch.sh)
echo "$run"
