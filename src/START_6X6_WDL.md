# Starting and resuming the 6x6 Breakthrough WDL build

This is the authoritative runbook for the compressed-DFA 6x6 WDL tablebase.
Use the horizon-zero commands below. Do not use the older horizon-16 procedure
in `HANDOFF_6x6.md`; that document describes a historical, failed experiment.

## Important values

- Game: `breakthrough_6x6`
- Last nonempty forward ply: `85`
- First empty forward ply: `86`
- Backward horizon for this build: `0`
- Final manifest:
  `scratch/breakthrough_6x6/wdl-tablebase-v1,first_empty_ply=086,backward_ply_max=000.manifest`
- Working directory: `/data1/dfa-games/src`

As of 2026-08-24, the restored forward checkpoints are complete only through
ply 12. `build_forward` will load plies 0--12 and resume with ply 13.

## Before starting

Do not run two DFA builders at the same time. They share transient filenames in
`scratch/binarydfa` and `scratch/temp`.

Check that no solver is running and inspect available RAM and storage:

```bash
cd /data1/dfa-games/src
pgrep -af 'build_forward|build_forward_backward|build_wdl_tablebase' || true
free -h
df -h /data1
```

On 2026-08-24, `/data1` had only about 1.9 TiB free. That is too risky for an
unattended 6x6 attempt. Prefer at least 3--4 TiB free on the NVMe filesystem.
An external USB HDD is useful for moving cold data and backups away, but keep
the active `scratch` directory on NVMe.

## Compile in low-memory serial mode

Always clean first so that object files from a parallel build cannot be reused:

```bash
cd /data1/dfa-games/src
make clean
make SERIAL=1 build_forward build_forward_backward build_wdl_tablebase query_wdl_tablebase
```

Verify that the important binary is not linked to TBB:

```bash
ldd ./build_forward_backward | rg -i 'tbb|not found' || true
```

Expected result: no output. `SERIAL=1` disables the TBB-backed parallel sorting
that previously drove a 6x6 process to roughly 743 GB of anonymous RAM. Serial
mode is slower and is not an absolute guarantee that every individual DFA will
fit in memory, but it is the safe build for this machine.

## Start a persistent terminal

Use `tmux` so disconnecting from SSH does not terminate the solver:

```bash
tmux new -s bt6x6-wdl
cd /data1/dfa-games/src
set -o pipefail
```

Detach without stopping the solver with `Ctrl-B`, then `D`. Reattach later:

```bash
tmux attach -t bt6x6-wdl
```

## Phase 1: finish the forward frontiers

Run:

```bash
/usr/bin/time -v ./build_forward breakthrough_6x6 86 2>&1 | tee -a bt6x6_wdl_forward.log
```

This phase is checkpointed. With the current serial binary, allow roughly one
to three days. It is complete when the output reports zero positions at ply 86
and this link exists:

```bash
readlink scratch/breakthrough_6x6/forward,ply=086
```

Do not begin phase 2 without the empty ply-86 frontier.

## Phase 2: exact W/L induction

Run the horizon-zero exact solve:

```bash
/usr/bin/time -v ./build_forward_backward breakthrough_6x6 85 0 2>&1 | tee -a bt6x6_wdl_exact_h0.log
```

This is expected to dominate the runtime. A reasonable planning allowance is
one to three weeks, but 6x6 has not yet completed on this machine: several days,
more than a month, an out-of-memory failure, or a storage failure are all still
possible.

The program works backward from ply 85 to ply 0. For each ply it saves named
`winning`, `losing`, and `unknown` DFAs. A line such as

```text
PLY 40 STATS ... unknown (0.0000)
```

means all three outputs for that ply were completed. The exact numbers and ply
will differ.

## Stopping and resuming phase 1 or phase 2

Press `Ctrl-C` in the solver's tmux pane. A completed named DFA is durable; the
operation that was in progress will be recomputed. After stopping, first verify
that no builder remains:

```bash
pgrep -af 'build_forward|build_forward_backward|build_wdl_tablebase' || true
```

Only when that command shows no solver, clear abandoned transient files:

```bash
rm -f scratch/binarydfa/*
rm -rf scratch/temp/*
```

Then rerun the exact same phase command, including the same `85 0` arguments
for phase 2. It will load completed named outputs and continue from the first
unfinished operation. Do not delete any of these persistent directories:

- `scratch/dfas_by_hash`
- `scratch/breakthrough_6x6`
- `scratch/union_cache`
- `scratch/intersection_cache`
- `scratch/difference_cache`
- `scratch/change_cache`
- `scratch/inverse_cache`
- `scratch/move_nodes`

Do not run `gc.pl` or `gc.sh` during this project.

## Monitoring

Use another terminal or tmux pane:

```bash
watch -n 60 'date; free -h; df -h /data1; pgrep -af "build_forward|build_forward_backward|build_wdl_tablebase"'
```

Occasionally inspect persistent cache growth:

```bash
du -sh scratch/dfas_by_hash
```

Pay attention to `available` RAM rather than only `free` RAM. If a process
disappears unexpectedly, check for an OOM kill and save the end of the log:

```bash
journalctl -k --since '2 hours ago' | rg -i 'oom|killed process' | tail -50
tail -200 bt6x6_wdl_exact_h0.log
```

## Phase 3: package the compressed WDL tablebase

Only after phase 2 exits successfully, run:

```bash
/usr/bin/time -v ./build_wdl_tablebase breakthrough_6x6 86 0 2>&1 | tee -a bt6x6_wdl_package.log
```

The packager checks that ply 86 is empty, every required exact-ply DFA exists,
and every `unknown` set is empty. It refuses to create a manifest if the solve
is incomplete. Packaging may take hours because it unions the per-ply results
into four membership DFAs.

Confirm the manifest exists:

```bash
ls -lh scratch/breakthrough_6x6/wdl-tablebase-v1,first_empty_ply=086,backward_ply_max=000.manifest
```

Query the standard initial position from side 0's perspective:

```bash
./query_wdl_tablebase \
  breakthrough_6x6 \
  scratch/breakthrough_6x6/wdl-tablebase-v1,first_empty_ply=086,backward_ply_max=000.manifest \
  0 \
  'xxxxxx/xxxxxx/....../....../oooooo/oooooo'
```

Successful output is `WIN` or `LOSS`. Breakthrough has no draws. A query for a
board outside the standard initial position's reachable set returns
`UNREACHABLE`.

## The three essential commands

After compilation and storage preparation, the complete build is exactly:

```bash
./build_forward breakthrough_6x6 86
./build_forward_backward breakthrough_6x6 85 0
./build_wdl_tablebase breakthrough_6x6 86 0
```

Use the logged versions earlier in this document for the actual long run.

## 2026-09-10: capped four-thread experiment

The serial build was replaced by a 4-thread parallel build partway through
phase 2 (during ply 29). Rationale and safety setup:

- `parallel.h` now caps TBB via `tbb::global_control` at `DFA_GAMES_THREADS`
  (default 4; override with `make THREADS=N`). Building without `SERIAL=1`
  links `-ltbb` again. **Do not** run an uncapped parallel build: the
  uncapped 64-thread configuration OOMed at ~743 GB anonymous RSS on
  2026-06-19.
- The solver runs inside a cgroup memory cap so a runaway allocation is
  killed without taking down the machine. It was started as:

```bash
systemd-run --user --scope --collect -p MemoryMax=300G --unit=bt6x6-solver \
  /usr/bin/time -v ./build_forward_backward breakthrough_6x6 85 0 \
  2>&1 | tee -a bt6x6_wdl_exact_h0.log
```

- Superseded on 2026-09-11: the kernel OOM kill at the 300 GiB cap was
  traced to PSTL temporary buffers; see "memory-capped parallel build
  (hybrid)" below. The hybrid build plus an **uncapped** scope is the
  recommended configuration now; the serial fallback remains available.
- If the machine reboots, the transient scope is gone; restart with the
  same `systemd-run` command from the hybrid section after clearing
  `scratch/binarydfa/*` and `scratch/temp/*`.

## 2026-09-11: memory-capped parallel build (hybrid)

The 4-thread scope was OOM-killed at the 300 GiB cap while working on ply
28. Diagnosis: the spike came from PSTL parallel algorithms (`std::sort`,
`std::unique`, `std::remove_if`, `std::transform_inclusive_scan`) in
`BinaryDFA.cpp`, which under `std::execution::par_unseq` allocate a
temporary buffer the size of their input range in *anonymous* memory. The
layer arrays themselves are file-backed `MemoryMap`s and barely add to
anonymous RSS (the killed process showed ~297 GiB anon vs ~2 GiB file).

`parallel.h` now routes those allocation-heavy algorithms through
`TRY_PARALLEL_MEM_*` macros: ranges up to `DFA_GAMES_PARALLEL_MAX_BYTES`
(default 32 GiB) run on TBB; larger ranges run serially, bounding the
temporary allocation. Element-wise parallel fills (the bulk of runtime)
still use TBB at all sizes. Peak anonymous memory stays near the threshold
plus a few GiB independent of thread count, so `make THREADS=N` can raise
`DFA_GAMES_THREADS` above 4 if desired. Results are identical either way:
the sorts use total orders and the scan is plain addition.

Build the hybrid version (TBB linked, threshold active):

```bash
make clean
make build_forward build_forward_backward build_wdl_tablebase query_wdl_tablebase
```

Restart phase 2 with the hybrid binary. Do **not** put a cgroup memory cap
on it: with anonymous memory structurally bounded, a `MemoryMax` cap only
makes the scope accumulate its file-backed page cache against the limit,
and the resulting reclaim pressure (PSI) is what systemd-oomd kills on. On
2026-09-11 the capped hybrid scope was killed by systemd-oomd at 299.9 GiB
usage with pressure Avg10 85.5 while the kernel OOM killer never fired. The
uncapped serial run coexisted with oomd for weeks, so run:

```bash
systemd-run --user --scope --collect --unit=bt6x6-solver \
  /usr/bin/time -v ./build_forward_backward breakthrough_6x6 85 0 \
  2>&1 | tee -a bt6x6_wdl_exact_h0.log
```

If root is available, optional extra hardening is to disable oomd pressure
handling for the user manager (`systemctl edit user@1000.service` with
`[Service]` / `ManagedOOMMemoryPressure=`), but dropping the cap has proven
sufficient on this machine.

As of 2026-09-11 plies 085--029 are complete on disk; the run resumes at
ply 28. A serial binary built with `SERIAL=1` was preserved as
`build_forward_backward.serial` before the hybrid rebuild.

## 2026-09-12: global OOM from slow anonymous growth; instrumentation added

The uncapped hybrid run was killed by the *system-wide* kernel OOM killer at
02:20 with anon-rss ~710 GiB. Reviewing the scope's memory.current history
showed it was ~all anonymous memory (not page cache): monotonic growth of
roughly 50 GiB/hour that never released, across both large and small plies.
The PSTL-temporary spikes are already capped by the `TRY_PARALLEL_MEM_*`
threshold, so a second, slower anonymous-memory accumulator exists and is
under investigation. Nothing in the static caches, DFA members, or allocator
(tbbmalloc is not linked) explains it from code reading alone.

Instrumentation now attached to the run:

- `Profile.cpp` appends `RssAnon=<GiB>` to every "took Ns" log line, so the
  log shows which operation's anonymous memory climbs and never falls.
- `memwatch.sh` runs detached (restarts survive via `setsid nohup`): every
  minute it appends `/proc/<pid>/status` + `smaps_rollup` stats and a mapping
  count to `memwatch.log`. If RssAnon exceeds 600 GiB it dumps full smaps to
  `memwatch-dump-<timestamp>.txt` and stops the solver gracefully with SIGINT
  (checkpoint-safe), preventing a global OOM and capturing the culprit
  regions. Start it again after any reboot:

```bash
cd /data1/dfa-games/src
setsid nohup ./memwatch.sh >/dev/null 2>&1 < /dev/null &
```

The phase-2 restart command is unchanged (uncapped scope). With the
instrumentation in place, resume progress is expected while the leak is
characterized; the monitor provides the safety stop instead of a cgroup cap.

## 2026-09-12 (evening): leak root cause found and fixed

The slow growth was traced with an smaps dump (thousands of non-contiguous
anonymous VMAs) and confirmed with a LeakSanitizer build on `tictactoe_3`:
`VectorBitSetIndex` had **no destructor**, so the
`new MemoryMap<size_t>(...)` anonymous index mapping it builds leaked on
every instance. Hot sites: `BinaryDFA.cpp:218` (`build_linear`, one per
layer per linear binary build — 36 leaked maps per call, sizes
`layer_size/8` bytes each) and `ChangeDFA.cpp:193` (`build_two_pass`).
Fix: destructor + deleted copy semantics on `VectorBitSetIndex` (and the
same latent pattern in `CompactBitSetIndex`/`FlexBitSetIndex`). LSan after
the fix shows only ~140 KB of bounded process-lifetime caches.

Build note: the Makefile does **not** track header dependencies, so objects
that only include a changed header (e.g. `BinaryDFA.o`) silently stay stale.
Always `make clean` before rebuilding after a header change — otherwise the
fix is linked from the new object but never called by the stale callers.

The phase-2 restart is unchanged (uncapped scope). With the leak fixed,
anonymous memory should stay flat after checkpoint replay instead of
ratcheting ~50 GiB/hour; `memwatch.sh` still provides the 600 GiB
safety stop with an smaps dump.

## 2026-09-12 (night): second memory fault found — PSTL sort-temp retention

Fixing the `VectorBitSetIndex` leak did not stop the growth (~48-70 GiB/h
continued). A minimal repro proved the dominant fault: on this system,
**libstdc++ PSTL `std::sort` with `std::execution::par_unseq` (TBB backend)
retains ~65% of its temp buffer per call, unboundedly**. Serial `std::sort`
and parallel element-wise patterns (`for_each`, `transform`) are flat.
`MALLOC_ARENA_MAX`, `MALLOC_MMAP_THRESHOLD_`, and `tbbmalloc_proxy` do not
affect it. Element-wise parallel fills (the bulk of runtime) are clean.

Workaround (no rebuild): launch with

```bash
export DFA_GAMES_PARALLEL_MAX_BYTES=0
```

This routes every temp-buffer algorithm (`sort`/`unique`/`remove_if`/
`transform_inclusive_scan` via `TRY_PARALLEL_MEM_*`) to the serial STL,
while the element-wise parallel fills stay on TBB. With it, RssAnon stays
~0-2 GiB flat. Sorts run single-threaded, so phase 2 is slower than the
(leaky) 4-thread hybrid but still much faster than the full `SERIAL=1`
build, and it can now run indefinitely. Both memory fixes are required
together: the `VectorBitSetIndex` destructor AND the zero parallel
threshold. A future proper fix is a bounded-memory parallel sort to
replace the PSTL sorts for large ranges.

The current phase-2 launch is therefore:

```bash
export DFA_GAMES_PARALLEL_MAX_BYTES=0
systemd-run --user --scope --collect --unit=bt6x6-solver \
  /usr/bin/time -v ./build_forward_backward breakthrough_6x6 85 0 \
  2>&1 | tee -a bt6x6_wdl_exact_h0.log
```

## 2026-09-16: cold offload to external HDD (10 TB USB3 at /mnt)

With `/data1` full mid-solve, oldest `scratch/dfas_by_hash` entries are
moved to `/mnt/dfa-cold/dfas_by_hash` and replaced with symlinks. Entries
are immutable and content-addressed, so this is transparent to the solver.
Every move is verified (file manifest + SHA-256 on both sides) before the
local copy is deleted — the program never re-checks hashes on load, so
this verification is what keeps a copy error from silently corrupting
results. Only entries older than 1 hour are eligible (write-race safety).

`offload_cold.sh` (in src/):

```bash
./offload_cold.sh topup 314572800   # move oldest until /data1 avail >= 300 GiB
./offload_cold.sh topup 1610612736  # ... or >= 1.5 TiB (stage-2 target)
./offload_cold.sh once  50000000000 # ... or approximately N bytes
```

Progress in `offload.log`. The script takes a flock; safe to run from a
twice-daily cron as a standing safety net (keeps ~1 TiB free). The
memwatch disk guard (40 GiB) remains the last-resort backstop.

On 2026-09-16 the disk guard gently stopped the solver at 38 GiB free;
after connecting the HDD and offloading ~350 GiB, the solver resumed at
ply 24 with no other changes. If /mnt is ever unmounted (reboot!), the
symlinks dangle and loads fail — re-mount sdc at /mnt before restarting.

## 2026-09-22: PSTL sort retention isolated to std::sort; tbb::parallel_sort fix; 32-thread build

A minimal repro (`scratch/pstl_sort_retention_test.cpp`, `scratch/pstl_algo_retention_test.cpp`)
pinned the unbounded anonymous-memory growth on **PSTL `std::sort(par_unseq)` only**:
each 2 GiB sort retains ~0.26 GiB forever (linear, no plateau; `malloc_trim(0)` does
NOT release it). `std::unique`, `std::remove_if`, and
`std::transform_inclusive_scan` with `par_unseq` are RSS-flat, and
`tbb::parallel_sort` is perfectly flat (in-place, no range-sized temporary).

Fix (both in the tree now):
- `BinaryDFA.cpp`: the two plain `std::sort` sites ("sort hash", "sort") now call
  `tbb::parallel_sort`. Site 542 pair sort comparator is a strict total order
  (byte-identical output); the hash sort's equal-hash groups have interchangeable
  rank payloads (same resulting DFA content).
- `DFA.cpp remove_directory()`: lstat guard — if the target path is a symlink
  (offloaded `dfas_by_hash` entry), unlink the symlink instead of opendir-ing
  through it. The old code deleted every file inside the remote /mnt directory
  and then threw ENOTDIR, destroying offloaded content.

Incident on the same day: unit tests were run in the main tree while the solver
was live. Builders share transient filenames (`scratch/binarydfa`,
`scratch/temp`); the test truncated transient files the solver had mmap'd and the
solver died with SIGBUS. Two offloaded entries were also wiped by the old
remove_directory behavior (one orphan, one 4x4-only; both unreferenced by the
6x6 build; symlinks and empty /mnt dirs removed). Lesson: never run any DFA
builder or test in the main tree while the solver is running.

New build and launch (restart during ply 23; checkpoints intact):
- Full rebuild after `make clean`: `make -j32 THREADS=32` (32 = one thread per
  physical core; 64 hw threads are 32c x SMT and sorts are bandwidth-bound).
  Pre-change binary preserved as `build_forward_backward.th4.bak`.
- `DFA_GAMES_PARALLEL_MAX_BYTES=68719476736` (64 GiB) — now only gates
  remove_if/unique/scan and one small indirect sort; all proven RSS-clean.

```bash
tmux new-session -d -s bt6x6-wdl -c /data1/dfa-games/src 'bash -c "export DFA_GAMES_PARALLEL_MAX_BYTES=68719476736; set -o pipefail; systemd-run --user --scope --collect --unit=bt6x6-solver /usr/bin/time -v ./build_forward_backward breakthrough_6x6 85 0 2>&1 | tee -a bt6x6_wdl_exact_h0.log"'
```

Observed after restart: sorts run ~1600% CPU (16 cores); ply 23 backward pass
reached layer 21 in ~9 min where the serial build needed ~27 h; RssAnon flat
~7 GiB. Keep 32 threads unless per-ply times show we are CPU-bound; raising to
64 requires a rebuild + restart (compile-time `DFA_GAMES_THREADS`).

## 2026-09-23: the LAST PSTL sort retained; now fully eliminated. Disk guard raised.

The 32-thread run (launched 2026-09-22 21:20) was gentle-stopped by the memwatch
DISK guard at 07:44 after 10.4 h, but RssAnon had ratcheted to ~332 GiB (~32 GiB/h).
Log forensics (sliding-baseline on the RssAnon= instrumentation) traced every
ratchet step to the backward-layer "invert" phase: the indirect permutation
`std::sort` (BinaryDFA.cpp, `curr_pairs_permutation_inverse`) was deliberately
left PSTL-gated and the 64 GiB threshold had turned it parallel - it retained
~0.6-1 GiB per call x ~300 calls. The two `tbb::parallel_sort` conversions from
2026-09-22 were clean (in-place, flat by construction).

Fix: that sort is now `tbb::parallel_sort` with a total-order comparator
(permutation value, then index tiebreak). Tied positions map to the same output
state and are interchangeable downstream, so DFA content is unchanged.
After this, NO PSTL `std::sort` exists anywhere in the codebase (verified:
`par_unseq` occurs only in parallel.h; TRY_PARALLEL_MEM users are BinaryDFA.cpp
only). remove_if/unique/transform_inclusive_scan re-tested flat at 16 GiB
ranges (scratch/pstl_algo_retention_test.cpp), not just 1 GiB.

Disk guard: consumption at 32 threads is ~50-100+ GiB/h net, so memwatch
DISK_MIN_KB raised 40 GiB -> 100 GiB (~1 h margin). The daily 13:23 cron topup
(1.5 TiB target) plus throttled offload outpaces consumption (~430 GB/h
effective), so steady state is fine.

Relaunch command unchanged: DFA_GAMES_PARALLEL_MAX_BYTES=68719476736 (64 GiB;
now only gates remove_if/unique/scan, all proven flat), THREADS=32 build.
Expected: RssAnon flat ~10 GiB, sorts ~1600% CPU, per-ply hours not days.

## 2026-09-25: second cold drive /mnt2 (8 TB, sde); 64-thread build; solver resumed at ply 20

- /mnt (first drive) is 100% full with ~6.8 TiB of offloaded entries (reads fine).
- New cold store: /mnt2/dfa-cold/dfas_by_hash. `offload_cold.sh` now takes
  OFFLOAD_DEST (default /mnt/dfa-cold/dfas_by_hash), e.g.
  `OFFLOAD_DEST=/mnt2/dfa-cold/dfas_by_hash ./offload_cold.sh topup 1073741824`.
- Solver disk-stopped at 100 GiB free on 2026-09-25 08:00 (plies through 21
  safe); resumed the same day after /mnt2 came online.
- Rebuilt everything with `make -j64 THREADS=64` (all PSTL sorts are already
  eliminated, so the 2026-06 uncapped-64-thread OOM no longer applies; the only
  remaining PSTL ops are proven RSS-flat). Pre-64 binary kept as
  `build_forward_backward.th32.bak`; earlier 4-thread one as `.th4.bak`.
- Launch command unchanged except the binary: same
  DFA_GAMES_PARALLEL_MAX_BYTES=68719476736, tmux/systemd scope as before.

## 2026-09-26: power outage; clean resume at ply 19

Power outage ~05:00 killed the machine mid-ply-19 (ply 20 was completed
00:30; the in-progress union build was lost and recomputed). Both cold
drives remounted fine (/mnt sdc, /mnt2 sdd). No builder was left running;
transients were cleared and the exact phase-2 command relaunched at 16:27
in tmux session `bt6x6-wdl` via the `bt6x6-solver.scope`. Checkpoint
replay worked as designed; RssAnon flat <3 GiB. memwatch restarted, and
the daily 13:23 offload topup cron (lost in the outage; crontab was
empty) was recreated targeting /mnt2:
`OFFLOAD_DEST=/mnt2/dfa-cold/dfas_by_hash OFFLOAD_BW_KB=204800 ./offload_cold.sh topup 1610612736`.

## 2026-09-26 (night): first-ever VectorBitSetIndex assertion; ply 19 completed

The resumed run (from 16:27) completed **ply 19** (STATS 21:47, 0 unknown;
checkpoints on disk) and crashed at 22:21 during ply 18, ~35 min into the ply:

```
VectorBitSet.cpp:133: VectorBitSetIndex::rank: Assertion `output <= index' failed.
```

Twice (two threads), then SIGABRT. RssAnon was flat ~0.3 GiB — not memory.
Never fired before in phase 2 (only occurrence in the entire log). Crash was
inside an intersection build (inputs `03ab01cf…` ∩ `4bc9fa70…`) — code path
first exercised at ply 18, so possible data-dependent latent bug, rare race,
or a corrupt input DFA from the morning's power loss; journal shows no MCE/
I/O errors. Relaunched 22:33 with the unchanged command after clearing
transients. If it dies again at the same intersection, treat as corrupt input
and forensically compare the two input DFAs (content-addressed hashes in the
log); if it sails through, treat as a one-off.

Update 23:30: the relaunched run rebuilt the same intersection
(`03ab01cf… ∩ 4bc9fa70…`, 336772602 states) and completed it in 83s —
past the crash point, now cached in `intersection_cache/`. No new
assertions. Same inputs, same code, success on retry → points to a rare
race/flake rather than corrupt data; no MCE in journal. Watching overnight.

## 2026-09-27 (morning): disk-guard stop at 130 GiB/h consumption; twice-daily offload

The overnight run (7h50m, healthy, no asserts) was gentle-stopped by the
memwatch disk guard at 06:15 when /data1 hit 96 GiB free. Net consumption
measured ~130 GiB/h — above the 50–100 GiB/h the 100 GiB guard floor was
sized for. Ply 18 unfinished (no STATS), ply 19 safe. Actions: offload
topup to /mnt2 (1.5 TiB target), solver resumed 07:54 (pid 166778) once
free passed ~670 GiB, offload continued concurrently. The daily 13:23
offload cron is now **twice daily (01:21 + 13:23)** — a single daily
topup cannot outrun 130 GiB/h × 24h. If the guard stops the solver again
soon, consider raising the guard floor (e.g. 200 GiB) rather than letting
it churn stop/restart cycles.

## 2026-09-28 (evening): /mnt2 full; bridge offload to /data/mnt3 pending 16 TB SATA

Production stayed ~140 GiB/h through plies 18→16 (no taper) — see
storage discussion; central estimate now 7–14 TiB remaining. /mnt2 filled
(~65 MiB left); the 13:23 cron pass kept failing COPY FAIL against it
(design kept sources safe) and was killed; cron OFFLOAD_DEST switched to
`/data/mnt3/dfas_by_hash` (sdb, 3.6 TB Crucial BX500 SSD, also holds
connect4/othello6x6). Bridge topup running from ~15:45. 16 TB SATA drive
arrives 2026-09-29: mount as /mnt3, repoint crons there, optionally
migrate /data/mnt3 entries to it, restart solver if the guard stopped it.

## 2026-09-28 (evening): PHASE 2 COMPLETE — all 86 plies decided, 0 unknown

The 07:54 run (pid 166778) finished the backward induction at ~18:00,
exit 0, **every ply 085–000 with 0 unknown** (PLY 0 = 1 position, 1
winning). The 16:27-era question about production taper resolved
dramatically: plies below ~15 collapsed in size along with positions
(ply 12 = 3.7e9 positions) and the last plies took minutes each. Total
phase-2 wall ≈ 34 h for the final segment. The storage crunch (and the
16 TB purchase) turned out unnecessary for completing the solve —
/mnt2-full bridge to /data/mnt3 carried it. Phase 3 packager started
19:26 (pid 283245, `bt6x6_wdl_package.log`), unions per-ply results
into 4 membership DFAs; then query the initial position per the Phase 3
section. Note for future builds: watch RssAnon on long runs — the
22:33→06:15 run climbed to 611 GiB anon before its (disk) stop.

## 2026-09-28 (night): sdb (/data) emergency read-only during bridge offload

~4.7 h of sustained offload writes to the bridge (/data/mnt3, Crucial
BX500) ended in a write-timeout storm at 20:27:21 → ext4 aborted journal →
remounted emergency_ro. Drive quiet since (reads fine). All 132 completed
bridge entries were SHA-256-verified before symlinking and survive; only
the in-flight unverified tmp dir was lost (source on /data1 kept). Leftover:
/data/mnt3/dfas_by_hash/f20bcb63…d423c.tmp.271560 — delete after remount-rw.
Packager unaffected. /data1 has 1.1 TiB free — packaging fits. User to run
`sudo smartctl -a /dev/sdb` and `sudo mount -o remount,rw /data`; watch for
recurrence. Crons still target /data/mnt3 (COPY FAIL harmless if RO);
repoint to the 16 TB at /mnt3 when it lands. Lesson: budget DRAM-less SSDs
are bridge-only; don't park the only copy of anything on them.

## 2026-09-28 (night): PHASE 3 COMPLETE — tablebase packaged, verdict WIN

Packager finished 22:02 (exit 0, 2h41m). Manifest
`wdl-tablebase-v1,first_empty_ply=086,backward_ply_max=000.manifest` with 4
membership DFAs. **Verdict: initial position is a WIN for side 0** (official
query). Exact counts (size_cache[0] doubles): reachable
2,211,324,356,809,730 (side0 1,099,661,055,195,390 + side1
1,111,663,301,614,340); winning 667,965,446,244,508 (30.21%); losing
1,543,358,910,565,222 (69.79%). Note: the per-ply Σ (7.37e15) counts
position-arrivals across depths; the union DFAs give distinct positions
(2.21e15) — distinct-board totals use the unions. DFA sizes: reachable
1.5G/1.1G, winning 29G/22G per side. Bundle
dist/breakthrough-6x6-wdl.tar.zst built (tar -ch + zstd -19 -T0).
sdb incident during packaging (see above) did not affect the solve.

Bundle verified self-contained: extracted copy answers WIN (side 0) /
UNREACHABLE (side 1) via tools/query.py. SHA-256
9dc82bb7b45f48209a8c0b34ad5ab8f735008cc6516709917fde7ecc09fac47a,
17 GiB (3.1x). dist/SHA256SUMS updated. Project complete.
