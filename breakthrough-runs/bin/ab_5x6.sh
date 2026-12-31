#!/bin/bash
# Solves 5x6 twice with the current dev tree: A = default hash and syncing
# with a 30 GiB cache limit (hashes comparable with earlier runs), B = all
# fast options. Prints timings and comparisons against the kernel-only run.
set -uo pipefail
S=/tmp/claude-1000/s/584918887500/scratchpad
runA=$(/data1/bt-work/bin/mkrun.sh /data1/bt-work/fast A_5x6)
DFA_GAMES_CACHE_LIMIT_GIB=30 /data1/bt-work/bin/run_solve.sh $runA breakthrough_5x6 72 a 2>&1 | grep -E "Elapsed|PLY 0|scratch|User|System"
/data1/bt-work/bin/list_hashes.sh $runA/scratch breakthrough_5x6 > $S/A_5x6.txt
diff $S/v1_5x6.txt $S/A_5x6.txt > /dev/null; echo "A: $(wc -l < $S/A_5x6.txt) named DFAs, hash diff vs kernel-only run: exit $?"
runB=$(/data1/bt-work/bin/mkrun.sh /data1/bt-work/fast B_5x6)
DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_CACHE_LIMIT_GIB=30 /data1/bt-work/bin/run_solve.sh $runB breakthrough_5x6 72 b 2>&1 | grep -E "Elapsed|PLY 0|scratch|User|System"
diff <(grep -a "^PLY [0-9]* STATS" /data1/bt-work/fast2/bwd_breakthrough_5x6_v1.log) <(grep -a "^PLY [0-9]* STATS" $runB/bwd_breakthrough_5x6_b.log) > /dev/null; echo "B: PLY STATS diff vs kernel-only run: exit $?"
diff <(grep -a -E "^built breakthrough_5x6/" /data1/bt-work/fast2/bwd_breakthrough_5x6_v1.log | sort) <(grep -a -E "^built breakthrough_5x6/" $runB/bwd_breakthrough_5x6_b.log | sort) > /dev/null; echo "B: named state counts diff: exit $?"
