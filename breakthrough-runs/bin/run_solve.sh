#!/bin/bash
# usage: run_solve.sh BUILD_DIR GAME FIRST_EMPTY_PLY [TAG]
# Runs forward + exact W/L induction in BUILD_DIR with its own scratch/, logging timings.
set -euo pipefail
dir=$1; game=$2; empty=$3; tag=${4:-run}
cd "$dir"
mkdir -p scratch && ./setup-scratch.sh
export DFA_GAMES_PARALLEL_MAX_BYTES=${DFA_GAMES_PARALLEL_MAX_BYTES:-68719476736}
last=$((empty - 1))
{ /usr/bin/time -v ./build_forward "$game" "$empty"; } > "fwd_${game}_${tag}.log" 2>&1
# the backward pass starts from the last ply that has positions, so make
# sure that FIRST_EMPTY_PLY really is the first ply without any.
if ! grep -a -q "^0 positions after ${empty} ply" "fwd_${game}_${tag}.log"; then
  echo "forward pass did not find ply ${empty} empty; see $dir/fwd_${game}_${tag}.log" >&2
  exit 1
fi
if grep -a -q "^0 positions after ${last} ply" "fwd_${game}_${tag}.log"; then
  echo "ply ${last} is already empty: FIRST_EMPTY_PLY is too large" >&2
  exit 1
fi
{ /usr/bin/time -v ./build_forward_backward "$game" "$last" 0; } > "bwd_${game}_${tag}.log" 2>&1
for f in "fwd_${game}_${tag}.log" "bwd_${game}_${tag}.log"; do
  echo "== $dir/$f"
  grep -a -E "Elapsed \(wall clock\)|Maximum resident|User time|System time" "$f" | sed 's/^\s*/   /'
done
grep -a "PLY 0 STATS" "bwd_${game}_${tag}.log" || true
du -sh scratch | sed 's/^/   scratch: /'
