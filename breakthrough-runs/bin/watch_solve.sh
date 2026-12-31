#!/bin/bash
# watch_solve.sh BOARD [SECONDS]: waits until the backward pass of runs/s_BOARD
# ends or SECONDS (default 570) have passed, then prints a short status.
board=$1; limit=${2:-570}
run=/data1/bt-work/runs/s_$board
t=0
while [ $t -lt $limit ] && pgrep -f "build_forward_backward breakthrough_$board " > /dev/null; do sleep 10; t=$((t + 10)); done
f=$run/bwd_breakthrough_${board}_s.log
echo "$(date +%H:%M:%S) $board: $(grep -a -c '^PLY [0-9]* STATS' "$f" 2>/dev/null) plies done; running: $(pgrep -f "build_forward_backward breakthrough_$board " > /dev/null && echo yes || echo no)"
grep -a -E "^load_or_build breakthrough_$board/forward_backward.*winning build took" "$f" | sed -E 's/.*ply=([0-9]+),(winning|losing) build took ([0-9]+)s.*/\1:\3s/' | tail -6 | tr '\n' ' '; echo
/data1/bt-work/bin/plysizes.py "$run/scratch" "breakthrough_$board" 2>/dev/null | head -2
/data1/bt-work/bin/plysizes.py "$run/scratch" "breakthrough_$board" 2>/dev/null | sort -k3 -n -r | head -1 | sed 's/^/largest so far: /'
df -h /data1 | tail -1 | awk '{print "disk free: " $4}'
ps -o rss=,etimes= -C build_forward_b 2>/dev/null | awk '{printf "rss %.0f GiB, elapsed %d s\n", $1/1048576, $2}'
