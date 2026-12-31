#!/bin/bash
# usage: resume.sh RUN_NAME TAG PROGRAM ARGS...     (environment: the DFA_GAMES_* options to use)
# Continues a solve in /data1/bt-work/runs/RUN_NAME with the binaries
# currently built in /data1/bt-work/fast: results that are already
# saved under their names are loaded, the rest is built. The log goes
# to RUN_NAME/TAG.log.
set -uo pipefail
name=$1; tag=$2; shift 2
run=/data1/bt-work/runs/$name
for f in build_forward build_forward_backward build_wdl_tablebase build_wdl_tablebase_split query_wdl_tablebase bench_binary validate_sample dfa_hash backward_step; do
  if [ -e "/data1/bt-work/fast/$f" ]; then cp -f "/data1/bt-work/fast/$f" "$run/$f"; fi
done
# intermediate DFAs left by earlier processes are not known to the new
# one, so its cache limit would not cover them: delete them first
# (results saved under their names are kept). KEEP_CACHE=1 skips this.
if [ -z "${KEEP_CACHE:-}" ]; then
  /data1/bt-work/bin/gc_scratch.py "$run" --delete | tail -2
fi
cd "$run"
export DFA_GAMES_PARALLEL_MAX_BYTES=${DFA_GAMES_PARALLEL_MAX_BYTES:-68719476736}
date
{ /usr/bin/time -v "$@"; } > "$tag.log" 2>&1
date
grep -a -E "Elapsed \(wall clock\)|Maximum resident|User time|System time|Exit status" "$tag.log" | sed 's/^\s*/   /'
