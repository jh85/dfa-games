#!/bin/bash
# Copies the sources that differ in the dev tree (/data1/bt-work/fast) into
# the fast-engine worktree (/data1/dfa-games-fast/src). Nothing is committed.
set -euo pipefail
src=/data1/bt-work/fast
dst=/data1/dfa-games-fast/src
for f in BinaryDFAMem.cpp bench_binary.cpp validate_sample.cpp dfa_hash.cpp backward_step.cpp \
         BinaryDFA.cpp BinaryDFA.h DFA.cpp DFA.h MemoryMap.cpp ChangeDFA.cpp DFAUtil.cpp \
         MoveGraph.cpp MoveGraph.h Game.cpp Game.h BreakthroughGame.cpp BreakthroughGame.h test_utils.cpp \
         build_forward_backward.cpp Profile.cpp Makefile; do
  if ! cmp -s "$src/$f" "$dst/$f"; then cp "$src/$f" "$dst/$f"; echo "copied $f"; fi
done
cp /data1/bt-work/bin/gc_scratch.py "$dst/gc_scratch.py"
# anything else that differs from the dev tree?
for f in "$src"/*.cpp "$src"/*.h; do
  b=$(basename "$f")
  if [ ! -e "$dst/$b" ]; then echo "NOT PORTED (new): $b"; elif ! cmp -s "$f" "$dst/$b"; then echo "NOT PORTED (differs): $b"; fi
done
cd /data1/dfa-games-fast && git status --short
