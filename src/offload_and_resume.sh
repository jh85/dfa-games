#!/bin/bash
# offload_and_resume.sh — waits for /mnt to be writable, runs throttled cold
# offload to ~400 GiB free, checks the new disk for kernel I/O errors, resumes
# the 6x6 solver, then launches the long top-up to 1.5 TiB free. Idempotent:
# skips steps already done. Logs to offload.log.

set -u
SRC=/data1/dfa-games/src
cd "$SRC"

# 1. wait up to 12h for /mnt to become writable
writable=0
for _ in $(seq 1 720); do
  if touch /mnt/.wtest 2>/dev/null; then rm -f /mnt/.wtest; writable=1; break; fi
  sleep 60
done
if [ "$writable" != "1" ]; then
  echo "$(date -Is) /mnt never became writable; aborting" >> offload.log
  exit 1
fi
echo "$(date -Is) /mnt writable; starting stage 1 (throttled offload)" >> offload.log

# 2. stage 1: topup to 400 GiB avail (~370 GiB to move at 60 MiB/s ≈ 1.8h)
./offload_cold.sh topup 419430400

# 3. disk health: real kernel I/O errors on sdc in the last 3 hours
errs=$(journalctl -k --since "3 hours ago" 2>/dev/null | grep -acE "I/O error|DID_ERROR|reset handler|shutdown requested|Buffer I/O" || true)
avail=$(df -k --output=avail /data1 | tail -1 | tr -d ' ')
echo "$(date -Is) stage1 done: avail=${avail}k sdc_errors=$errs" >> offload.log

# 4. resume the solver if we have >= 350 GiB free and it is not running
if [ "$avail" -ge 350000000 ]; then
  if ! pgrep -f '^\./build_forward_backward' > /dev/null; then
    rm -f scratch/binarydfa/*
    rm -rf scratch/temp/*
    tmux new-session -d -s bt6x6-wdl -c "$SRC" \
      'bash -c "export DFA_GAMES_PARALLEL_MAX_BYTES=0; set -o pipefail; systemd-run --user --scope --collect --unit=bt6x6-solver /usr/bin/time -v ./build_forward_backward breakthrough_6x6 85 0 2>&1 | tee -a bt6x6_wdl_exact_h0.log"'
    echo "$(date -Is) solver resumed" >> offload.log
  fi
else
  echo "$(date -Is) NOT resuming: avail=${avail}k below 350 GiB" >> offload.log
fi

# 5. stage 2: long top-up to 1.5 TiB free, throttled; skipped if disk unhealthy
if [ "${errs:-0}" = "0" ]; then
  setsid nohup ./offload_cold.sh topup 1610612736 >> /dev/null 2>&1 < /dev/null &
  echo "$(date -Is) stage 2 launched (topup 1.5 TiB)" >> offload.log
else
  echo "$(date -Is) stage 2 SKIPPED: $errs sdc kernel errors" >> offload.log
fi
