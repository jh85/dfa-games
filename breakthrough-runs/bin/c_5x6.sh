#!/bin/bash
# 5x6 once more with the early restriction of moves switched on, default
# hash, so that the named results can be compared with the earlier runs.
set -uo pipefail
S=/tmp/claude-1000/s/584918887500/scratchpad
run=$(/data1/bt-work/bin/mkrun.sh /data1/bt-work/fast C_5x6)
DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=30 /data1/bt-work/bin/run_solve.sh $run breakthrough_5x6 72 c 2>&1 | grep -E "Elapsed|PLY 0|scratch|User|System"
/data1/bt-work/bin/list_hashes.sh $run/scratch breakthrough_5x6 > $S/C_5x6.txt
/data1/bt-work/bin/cmp_hashes.sh $S/v1_5x6.txt $S/C_5x6.txt "C_5x6 (restricted moves) vs kernel-only run"
grep -a "^built" $run/bwd_breakthrough_5x6_c.log | awk '{s+=$(NF-1); if($(NF-1)>m) m=$(NF-1)} END{printf "C backward: %d DFAs built, total states %.3e, largest %d\n", NR, s, m}'
