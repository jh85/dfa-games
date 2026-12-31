#!/bin/bash
# chain_after_4x10.sh: waits for the running 4x10 solve, then
#   A. checks it (sampling validation), builds and checks its WDL tablebase
#      and bundle, and recomputes its largest ply with array reuse switched
#      off to compare the result;
#   B. re-solves 6x6 from the saved forward pass in runs/h_6x6 and compares
#      every ply and the four tablebase DFAs with the original 6x6 run.
# Stops at the first check that fails. Everything is logged to
# /data1/bt-work/chain.log.
set -uo pipefail
B=/data1/bt-work
S=/tmp/claude-1000/s/584918887500/scratchpad
exec >> "$B/chain.log" 2>&1
say() { echo "[$(date '+%m-%d %H:%M:%S')] $*"; }
stage() { local t0=$(date +%s); say "START $1"; shift; "$@"; local rc=$?; say "END (status $rc, $(( $(date +%s) - t0 )) s)"; return $rc; }

say "waiting for the 4x10 solve"
while pgrep -f "bin/solve.sh 4x10" > /dev/null || pgrep -f "build_forward_backward breakthrough_4x10 " > /dev/null; do sleep 20; done

############ A. 4x10
run=$B/runs/s_4x10
game=breakthrough_4x10
if ! grep -a "^PLY 0 STATS" "$run/bwd_${game}_s.log"; then say "FAILED: 4x10 backward pass did not reach ply 0"; exit 1; fi
"$B/bin/peak.py" "$run/scratch" "$game"

stage "4x10 sampling validation" "$B/bin/resume.sh" s_4x10 "val_$game" ./validate_sample "$game" 121 200000 0
grep -a "^TOTAL\|^VALIDATION" "$run/val_$game.log" | cut -c1-200
if ! grep -a -q "PASSED" "$run/val_$game.log"; then say "FAILED: 4x10 sampling validation"; exit 1; fi

# largest winning set among the plies built by the array-reuse build
ply=$("$B/bin/plysizes.py" "$run/scratch" "$game" | awk '$1 <= 40 && $1 >= 1' | sort -k2 -n -r | head -1 | awk '{print $1}')
p0=$(printf %03d "$ply")
stage "4x10 ply $ply recomputed with array reuse off" bash -c "cd $B && DFA_GAMES_MEM_POOL_GIB=0 DFA_GAMES_CACHE_LIMIT_GIB=200 bin/prof_step.sh s_4x10 4x10 $ply 121 /usr/bin/time -f 'wall %e s user %U sys %S maxrss %M KB' > runs/prof/pooloff_4x10.log 2>&1"
grep -a "^STEP\|wall " "$B/runs/prof/pooloff_4x10.log" | cut -c1-160
for w in winning losing; do
  a=$(basename "$(readlink "$run/scratch/$game/forward_backward,forward_ply_max=121,backward_ply_max=000,ply=$p0,$w")")
  b=$(basename "$(readlink "$B/runs/prof/scratch/$game/backward_step,ply=$p0,$w")")
  if [ -n "$a" ] && [ "$a" = "$b" ]; then say "4x10 ply $ply $w: identical with array reuse off"; else say "FAILED: 4x10 ply $ply $w differs with array reuse off ($a / $b)"; exit 1; fi
done
rm -f "$B/runs/prof/scratch/$game"/backward_step,*
(cd "$B" && bin/gc_scratch.py runs/prof --delete | tail -1)

DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_CACHE_LIMIT_GIB=100 \
  stage "4x10 tablebase" "$B/bin/resume.sh" s_4x10 "tb_$game" ./build_wdl_tablebase "$game" 122 0
manifest="$run/scratch/$game/wdl-tablebase-v1,first_empty_ply=122,backward_ply_max=000.manifest"
if [ ! -s "$manifest" ]; then say "FAILED: no 4x10 tablebase manifest"; exit 1; fi
cat "$manifest"
stage "4x10 tablebase validation" "$B/bin/resume.sh" s_4x10 "tbval_$game" ./validate_sample --tablebase "$game" "$manifest" 5000000
grep -a "errors\|^VALIDATION" "$run/tbval_$game.log" | tail -4 | cut -c1-200
if ! grep -a -q "PASSED" "$run/tbval_$game.log"; then say "FAILED: 4x10 tablebase validation"; exit 1; fi
hashes=$(grep -a "_hash=" "$manifest" | cut -d= -f2 | tr '\n' ' ')
(cd "$run" && ./dfa_hash 40 $hashes) | cut -c1-200
stage "4x10 bundle" "$B/bin/make_bundle.sh" 4x10 122
df -h /data1 | tail -1

############ B. 6x6
run=$B/runs/h_6x6
game=breakthrough_6x6
free_gb=$(df --output=avail -BG /data1 | tail -1 | tr -dc 0-9)
if [ "$free_gb" -lt 900 ]; then say "NOT STARTED: 6x6 needs about 800 GB, only $free_gb GB free"; exit 1; fi
rm -f "$run/scratch/$game"/backward_step,*
DFA_GAMES_HASH=layered DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_RESTRICT_MOVES=1 DFA_GAMES_CACHE_LIMIT_GIB=300 \
  stage "6x6 backward pass" "$B/bin/resume.sh" h_6x6 "bwd_${game}_full" ./build_forward_backward "$game" 85 0
if ! grep -a "^PLY 0 STATS" "$run/bwd_${game}_full.log"; then say "FAILED: 6x6 backward pass did not reach ply 0"; exit 1; fi
"$B/bin/peak.py" "$run/scratch" "$game"
grep -a "^built" "$run/bwd_${game}_full.log" | awk '{s+=$(NF-1); if($(NF-1)>m) m=$(NF-1)} END{printf "6x6 backward: %d DFAs built, total states %.4e, largest %d\n", NR, s, m}'

# every ply's winning set against the original run's log (SHA-256)
say "START 6x6 per-ply comparison"
cd "$run"
for ply in $(seq 1 84); do
  printf '%d %s\n' "$ply" "$(basename "$(readlink "scratch/$game/forward_backward,forward_ply_max=085,backward_ply_max=000,ply=$(printf %03d "$ply"),winning")")"
done > "$B/h6x6_names.txt"
cut -d' ' -f2 "$B/h6x6_names.txt" | xargs -P 6 -n 1 ./dfa_hash 36 2>/dev/null | awk 'NF==3 {print $1, $2}' > "$B/h6x6_sha.txt"
awk -v ref="$S/ref_6x6_plies.txt" 'BEGIN{while((getline l < ref) > 0){split(l, a, " "); want[a[1]] = a[5]}}
     FNR==NR {sha[$1] = $2; next}
     {if(sha[$2] != "" && sha[$2] == want[$1]) ok++; else {bad++; print "MISMATCH ply " $1 ": " sha[$2] " / " want[$1]}}
     END{printf "6x6 winning sets identical to the original run: %d of %d plies\n", ok, ok + bad; exit (bad > 0)}' "$B/h6x6_sha.txt" "$B/h6x6_names.txt"
rc=$?
say "END 6x6 per-ply comparison (status $rc)"

DFA_GAMES_NO_SYNC=1 DFA_GAMES_NO_PARANOIA=1 DFA_GAMES_CACHE_LIMIT_GIB=100 \
  stage "6x6 tablebase" "$B/bin/resume.sh" h_6x6 "tb_$game" ./build_wdl_tablebase "$game" 86 0
manifest="$run/scratch/$game/wdl-tablebase-v1,first_empty_ply=086,backward_ply_max=000.manifest"
orig=$(find "$B/bundle6x6" -name manifest.txt | head -1)
say "new manifest: $manifest"; say "original manifest: $orig"
if diff <(grep -a "_hash=" "$manifest" | sort) <(grep -a "_hash=" "$orig" | sort); then
  say "6x6 TABLEBASE IDENTICAL: all four DFA hashes match the original bundle"
else
  say "FAILED: 6x6 tablebase hashes differ from the original bundle"; exit 1
fi
df -h /data1 | tail -1
say "CHAIN DONE (per-ply comparison status $rc)"
exit $rc
