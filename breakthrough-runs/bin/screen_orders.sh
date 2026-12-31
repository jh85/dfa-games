#!/bin/bash
# usage: screen_orders.sh BOARD FIRST_EMPTY_PLY JOBS ORDER...
# Solves breakthrough-ORDER_BOARD for every ORDER (JOBS at a time) and prints
# one line per order with the peak sizes, plus a check that the per-ply
# position counts agree with the first order listed.
set -uo pipefail
board=$1; empty=$2; jobs=$3; shift 3
one() {
  local order=$1 board=$2 empty=$3
  local game="breakthrough-${order}_${board}"
  local run
  run=$(/data1/bt-work/bin/mkrun.sh /data1/bt-work/fast "ord_${order}_${board}")
  local t0=$(date +%s)
  DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=${LIMIT:-10} \
    /data1/bt-work/bin/run_solve.sh "$run" "$game" "$empty" o > "$run/solve.out" 2>&1
  local t1=$(date +%s)
  local peaks
  peaks=$(/data1/bt-work/bin/peak.py "$run/scratch" "$game" | awk '{printf "%s %s (ply %s) maxlayer %s sum %s | ", $1, $3, substr($6,1,3), $10, $NF}')
  grep -a "^PLY [0-9]* STATS" "$run/bwd_${game}_o.log" > "$run/plystats.txt" 2>/dev/null
  echo "$order $((t1-t0))s $(grep -a 'PLY 0 STATS' "$run/bwd_${game}_o.log" | cut -d' ' -f4-7) | $peaks"
}
export -f one
printf '%s\n' "$@" | xargs -P "$jobs" -I{} bash -c "one {} $board $empty"
first=$1
for order in "$@"; do
  if ! cmp -s "/data1/bt-work/runs/ord_${first}_${board}/plystats.txt" "/data1/bt-work/runs/ord_${order}_${board}/plystats.txt"; then
    echo "PLY STATS of $order DIFFER from $first"
  fi
done
echo "ply stats compared for $# orders ($(wc -l < /data1/bt-work/runs/ord_${first}_${board}/plystats.txt) plies in $first)"
