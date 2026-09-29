#!/bin/bash
# memwatch.sh — memory monitor for the 6x6 Breakthrough solver.
# Once a minute, appends one line with /proc/<pid> memory stats to memwatch.log.
# If RssAnon exceeds LIMIT_KB, dumps the full smaps to memwatch-dump-<ts>.txt
# and stops the solver gracefully with SIGINT (checkpoint-safe per START_6X6_WDL.md).
# The monitor keeps running afterwards and picks up the next solver instance.

OUT="$(dirname "$0")/memwatch.log"
LIMIT_KB=629145600   # 600 GiB RssAnon safety stop
DISK_MIN_KB=102400000 # 100 GiB free on /data1: gentle-stop the solver instead of ENOSPC
                      # (raised from 40 GiB on 2026-09-23: net consumption at 32 threads
                      # is ~50-100 GiB/h, so 40 GiB was only ~25 min of margin)

disk_guard() {
  local free_kb
  free_kb=$(df -k --output=avail /data1 | tail -1 | tr -d ' ')
  if [ -n "$free_kb" ] && [ "$free_kb" -lt "$DISK_MIN_KB" ]; then
    local pid
    pid=$(pgrep -f '^\./build_forward_backward' | head -1)
    if [ -n "$pid" ]; then
      echo "$(date -Is) pid=$pid /data1 free=${free_kb}kB below ${DISK_MIN_KB}kB; gentle-stopping solver (SIGINT) to avoid ENOSPC" >> "$OUT"
      kill -INT "$pid"
    fi
  fi
}

while true; do
  pid=$(pgrep -f '^\./build_forward_backward' | head -1)
  if [ -z "$pid" ]; then
    sleep 300
    continue
  fi

  disk_guard

  ts=$(date -Is)
  status=$(grep -E '^(VmSize|VmData|VmRSS|RssAnon|RssFile|RssShmem):' "/proc/$pid/status" 2>/dev/null | tr '\n' ' ' | sed 's/  */ /g')
  if [ -z "$status" ]; then
    sleep 60
    continue
  fi
  rollup=$(grep -E '^(Rss|Anonymous|LazyFree|Swap):' "/proc/$pid/smaps_rollup" 2>/dev/null | tr '\n' ' ' | sed 's/  */ /g')
  nmaps=$(grep -c '^[0-9a-f]' "/proc/$pid/smaps" 2>/dev/null)
  echo "$ts pid=$pid $status| $rollup| mappings=$nmaps" >> "$OUT"

  anon_kb=$(echo "$status" | awk '{for(i=1;i<NF;i++) if($i=="RssAnon:"){print $(i+1)}}')
  if [ -n "$anon_kb" ] && [ "$anon_kb" -gt "$LIMIT_KB" ]; then
    echo "$ts pid=$pid RssAnon=${anon_kb}kB exceeds ${LIMIT_KB}kB; dumping smaps and sending SIGINT" >> "$OUT"
    cp "/proc/$pid/smaps" "$(dirname "$0")/memwatch-dump-$(date +%Y%m%d-%H%M%S).txt" 2>/dev/null
    kill -INT "$pid"
    sleep 300
    continue
  fi
  sleep 60
done
