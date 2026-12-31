#!/bin/bash
# usage: bench.sh TREE TAG OP LEFT_HASH RIGHT_HASH [env assignments / wrapper via BENCH_WRAP]
# runs one binary operation benchmark in TREE and prints timing plus kernel memory counters.
set -uo pipefail
tree=$1; tag=$2; op=$3; left=$4; right=$5
cd "$tree"
keys='^(pgfault|pgalloc_normal|thp_fault_alloc|thp_fault_fallback|numa_pte_updates|numa_pages_migrated|compact_stall) '
grep -E "$keys" /proc/vmstat > "/tmp/claude-1000/s/584918887500/scratchpad/vm_${tag}_0.txt"
{ DFA_GAMES_MEM_VERBOSE=1 /usr/bin/time -v ${BENCH_WRAP:-} ./bench_binary 36 "$op" "$left" "$right"; } > "bench_${tag}.log" 2>&1
grep -E "$keys" /proc/vmstat > "/tmp/claude-1000/s/584918887500/scratchpad/vm_${tag}_1.txt"
grep -E "BENCH|Elapsed|User time|System time|Maximum resident|pairs=" "bench_${tag}.log"
paste "/tmp/claude-1000/s/584918887500/scratchpad/vm_${tag}_0.txt" "/tmp/claude-1000/s/584918887500/scratchpad/vm_${tag}_1.txt" | awk '{printf "  %-24s %14d\n", $1, $4-$2}'
