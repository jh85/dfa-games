#!/bin/bash
# usage: after_outage.sh BOARD FIRST_EMPTY_PLY COLD_DIR [FREE_TARGET_GIB]
#   e.g. after_outage.sh 4x13 170 /hdd/bt-cold/4x13 1500
# Restarts a tended solve after a power cut or crash:
#   1. refuses if the solver, tend.py or memguard.py is still running,
#      or if /data1 or the cold storage is not mounted;
#   2. checks every saved result on /data1 against its content hash
#      (tools/verify_named.py; the solver does not fsync, so a result
#      named minutes before a power cut can be truncated) and stops if
#      one is damaged, without changing anything;
#   3. copies the solver's logs to runN.* (solve.sh keeps only one
#      generation as *.before_rerun; tools/plytimes.py needs them all);
#   4. starts the bt-BOARD-solve and bt-BOARD-memguard user services the
#      way the first start did. solve_tended.sh continues from the last
#      finished ply.
# If step 2 reports a damaged result: it can only be one of the lowest
# finished plies. Delete the three names (winning, losing, unknown) of
# that ply and of every lower ply in scratch/breakthrough_BOARD, remove
# those plies from runs/s_BOARD.val/state.json, and run this again.
set -uo pipefail
board=$1; empty=$2; cold=$3; target=${4:-1500}
B=/data1/bt-work
run=$B/runs/s_$board
game=breakthrough_$board

if systemctl --user is-active -q "bt-$board-solve" || pgrep -f "tend.py $run " > /dev/null || pgrep -f "memguard.py $run" > /dev/null; then
  echo "the $board solve (or its tend.py / memguard.py) is running: nothing to do"; exit 1
fi
for dir in /data1 "$(df --output=target "$cold" 2>/dev/null | tail -1)"; do
  if [ -z "$dir" ] || [ "$dir" = / ]; then echo "cold storage $cold is not on a mounted disk"; exit 1; fi
  if ! mountpoint -q "$dir"; then echo "$dir is not mounted"; exit 1; fi
done
[ -d "$run/scratch/$game" ] || { echo "no results in $run"; exit 1; }
echo "mount options of /data1: $(findmnt -no OPTIONS /data1)"

echo "checking the saved results ..."
if ! "$B/tools/verify_named.py" "$board"; then
  echo "DAMAGED RESULTS: not restarting (see the header of $0)"; exit 1
fi

n=1; while [ -e "$run/run$n.bwd_${game}_s.log" ]; do n=$((n + 1)); done
for kind in bwd fwd; do
  if [ -e "$run/${kind}_${game}_s.log" ]; then cp -p "$run/${kind}_${game}_s.log" "$run/run$n.${kind}_${game}_s.log"; fi
done
echo "logs of the interrupted run kept as $run/run$n.*"
grep -a "^PLY .* STATS" "$run/run$n.bwd_${game}_s.log" | tail -1

systemctl --user reset-failed "bt-$board-solve" "bt-$board-memguard" 2> /dev/null
systemd-run --user --unit="bt-$board-solve" --description="Breakthrough $board strong solve (restart $n)" \
  -p ManagedOOMPreference=omit -p LimitNOFILE=1048576 -p LimitSTACK=8388608 --working-directory=$B \
  $B/bin/solve_tended.sh "$board" "$empty" "$cold" "$target" || exit 1
systemd-run --user --unit="bt-$board-memguard" --description="Memory guard for the $board solve" \
  -p ManagedOOMPreference=omit -p Restart=on-failure -p RestartSec=5 \
  -p StandardOutput=append:$run.memguard.log -p StandardError=append:$run.memguard.log --working-directory=$B \
  /usr/bin/python3 -u $B/bin/memguard.py "$run" || exit 1
sleep 30
systemctl --user is-active "bt-$board-solve" "bt-$board-memguard"
tail -2 "$B/chain.log"
tail -2 "$run.tend.log"
