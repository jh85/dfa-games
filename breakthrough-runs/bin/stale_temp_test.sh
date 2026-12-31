#!/bin/bash
# stale_temp_test.sh BINARY_DIR NAME
# regression test for stale temporary directories: after a 4x4 solve,
# plants scratch/temp/N directories whose layer files are hard links to
# the layers of saved results (what a killed process can leave behind),
# runs one more backward step with the binaries of BINARY_DIR, and then
# recomputes the content hash of every saved DFA.
set -uo pipefail
bindir=$1; name=$2
run=/data1/bt-work/runs/$name
rm -rf "$run"; mkdir -p "$run"
for f in build_forward build_forward_backward backward_step dfa_hash setup-scratch.sh; do cp -f "$bindir/$f" "$run/$f" 2>/dev/null || cp -f "/data1/bt-work/fast/$f" "$run/$f"; done
cd "$run"; mkdir -p scratch; ./setup-scratch.sh
export DFA_GAMES_NO_SYNC=1 DFA_GAMES_PARALLEL_MAX_BYTES=68719476736
./build_forward breakthrough_4x4 25 > fwd.log 2>&1
./build_forward_backward breakthrough_4x4 24 0 > bwd.log 2>&1
check() {
  bad=0; n=0
  for d in scratch/dfas_by_hash/*; do
    h=$(basename "$d"); n=$((n + 1))
    got=$(./dfa_hash 16 "$h" 2>/dev/null | awk -v w="$h" '$1==w && NF==3 {print $2}')
    if [ "$got" != "$h" ]; then bad=$((bad + 1)); fi
  done
  echo "$1: $n saved DFAs, $bad with content that no longer matches its hash"
}
check "after the solve"
# plant stale temporary directories full of hard links to saved layers
i=0
for l in scratch/breakthrough_4x4/forward_backward,*; do
  d=$(readlink -f "$l"); mkdir -p "scratch/temp/$i"
  for f in "$d"/layer=*; do ln -f "$f" "scratch/temp/$i/$(basename "$f")"; done
  i=$((i + 1))
done
echo "planted $i stale temporary directories"
w=$(basename "$(readlink "scratch/breakthrough_4x4/forward_backward,forward_ply_max=024,backward_ply_max=000,ply=011,winning")")
./backward_step breakthrough_4x4 10 "$w" > step.log 2>&1; echo "backward_step exit status $?"
check "after one more process"
