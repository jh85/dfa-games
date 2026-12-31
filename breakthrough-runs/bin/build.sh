#!/bin/bash
# usage: build.sh TREE [TARGET...]
# Builds the solver binaries in TREE with 64 threads, showing only compiler
# diagnostics and whether the build worked.
set -uo pipefail
tree=$1; shift
targets=${*:-build_forward build_forward_backward build_wdl_tablebase query_wdl_tablebase bench_binary}
cd "$tree"
if make -j64 THREADS=64 $targets > .build.log 2>&1; then
  echo "build ok: $targets"
else
  grep -E "error:|warning:|Error |undefined reference" -A6 .build.log | head -60
  echo "BUILD FAILED (full log: $tree/.build.log)"
  exit 1
fi
