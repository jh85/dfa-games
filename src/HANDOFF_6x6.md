> **Historical note — do not use this file to start the WDL build.**
>
> This document describes the older backward-horizon-16 experiment, which was
> killed by the kernel OOM killer. The restored forward artifacts described
> below are also no longer all present. Use
> [`START_6X6_WDL.md`](START_6X6_WDL.md) for the current horizon-zero,
> resumable WDL procedure.

# Handoff: Breakthrough 6x6 DFA solve recovery

Read this whole file before acting. The user is rebuilding storage: `/data1/dfa-games`
was backed up to `/mnt/backup/`, and `/data0` + `/data1` are being combined into one
large scratch volume. Continue only after the new filesystem is mounted and the repo has
been restored.

## Current state as of 2026-06-20

Repo/work dir:

```bash
cd /data1/dfa-games/src
```

Important facts:

- The 6x6 forward pass completed.
- True 6x6 forward max ply is **85**.
- `scratch/breakthrough_6x6/forward,ply=086` exists and has 0 positions.
- Full pipeline should use:

```bash
./run_forward_backward.pl breakthrough_6x6 85 16
```

- Backward solve is partially complete.
- Completed through:
  - `backward,ply_max=013,side=1,winning`
  - `backward,ply_max=013,side=1,unknown`
  - `backward,ply_max=014,side=0,losing`
  - `backward,ply_max=014,side=0,winning`
  - `backward,ply_max=014,side=0,unknown`
- It has **not** completed `backward,ply_max=014,side=1,losing`.
- The last retry died while building `backward,ply_max=014,side=1,losing`.

6x6 is the frontier problem from the paper; success is not guaranteed.

## What killed the runs

There were two failures:

1. 2026-06-18 around 18:06: `systemd-oomd` killed the tmux child scope under
   memory pressure. `user@1000.service ManagedOOMMemoryPressure=auto` was later set.
2. 2026-06-19 around 05:32/05:33: this was **not** `systemd-oomd`. The kernel global
   OOM killer killed `build_backward`:

```text
Out of memory: Killed process ... (build_backward)
anon-rss: 742663980kB, file-rss: 0kB, shmem-rss: 7286300kB
```

Swap was full and available RAM had reached zero. The likely cause is GCC's
TBB-backed `std::execution::par_unseq` path allocating enormous anonymous memory during
large `sort` / `unique` / `remove_if` phases in `BinaryDFA.cpp`.

Do **not** just retry the current parallel binary. Patch and rebuild serial/no-TBB first.

## Storage situation

Before repartitioning, `/data1` had only about 309 GiB free and `scratch/dfas_by_hash`
was about 3.3 TiB. That was too small:

- The named 6x6 top-level outputs were only about 20 GiB.
- The space is in cached intermediate DFAs under `scratch/dfas_by_hash`.
- The failed `backward,ply_max=014,side=1,losing` attempt alone added about 378 GiB of
  cached intermediates before dying.

## Required patch: serial/no-TBB build mode

Deleting `-ltbb` from the Makefile is not enough. The code would still compile
`std::execution::par_unseq` calls. Add an explicit serial macro.

Patch `parallel.h`:

```diff
 #ifndef PARALLEL_H
 #define PARALLEL_H

-#ifdef __cpp_lib_parallel_algorithm
+#if !defined(DFA_GAMES_SERIAL) && defined(__cpp_lib_parallel_algorithm)
 #include <execution>
 #define TRY_PARALLEL_2(f, a, b) f(std::execution::par_unseq, a, b)
 #define TRY_PARALLEL_3(f, a, b, c) f(std::execution::par_unseq, a, b, c)
```

Patch the top of `Makefile` so TBB is only linked when not building serial:

```make
CXX=g++

CXXFLAGS_SHARED=-Wall -Warith-conversion -Wconversion -Wextra -Werror -Wno-c++11-extensions --pedantic -std=c++20 -g
LDFLAGS_SHARED=-L/usr/local/opt/openssl/lib -lcrypto
SERIAL ?= 0

ifeq ($(CXX), g++)
# enable parallel execution when using g++ since available in libstdc++
CXXFLAGS=$(CXXFLAGS_SHARED) -I/usr/local/include -Wno-sign-compare
LDFLAGS=$(LDFLAGS_SHARED) -L/usr/local/lib
ifeq ($(SERIAL),1)
CXXFLAGS += -DDFA_GAMES_SERIAL
else
LDFLAGS += -ltbb
endif
else
CXXFLAGS=$(CXXFLAGS_SHARED)
LDFLAGS=$(LDFLAGS_SHARED)
endif
```

Then rebuild the binaries used by `run_forward_backward.pl`:

```bash
make clean
make SERIAL=1 validate_terminal build_forward validate_forward build_backward validate_backward build_forward_backward validate_forward_backward stats_forward_backward
```

Verify the serial binary is not linked to TBB:

```bash
ldd ./build_backward | rg 'tbb|not found' || true
```

Expected: no `libtbb` line.

## Other code changes that must be preserved

Verify these after restore:

1. `VectorBitSet.cpp` must have a `size_t` loop counter in the prefix-sum/index build,
   not `int`. This fixed the forward ply 72 overflow:

```bash
rg -n "for\\((int|size_t) i = 1; i <= mm->size" VectorBitSet.cpp
```

Expected: `size_t`.

2. `state_size.cpp` and the `state_size` Makefile target may be local/untracked. Preserve them
   if present. They were used for counting reachable positions.

3. `BinaryDFA.cpp` may have local edits suppressing verbose pair-count/stat output. Preserve
   them unless there is a clear reason to revert.

## Safe cleanup before retry

Confirm no solver is running:

```bash
pgrep -af 'build_forward|build_backward|build_forward_backward|run_forward_backward|breakthrough_6x6' || true
```

Only these are transient and safe to delete when no solve is running:

```bash
rm -f scratch/binarydfa/*
rm -rf scratch/temp/*
```

Do **not** delete:

- `scratch/dfas_by_hash`
- `scratch/breakthrough_6x5`
- `scratch/breakthrough_6x6`
- `scratch/union_cache`
- `scratch/intersection_cache`
- `scratch/change_cache`
- `scratch/difference_cache`
- `scratch/inverse_cache`
- `scratch/move_nodes`

Do not run `gc.pl` or `gc.sh`; those could break saved 6x5/6x6 references.
Give the retry command to user so that he can run by himself.

## Retry command

Run from tmux so it survives disconnects:

```bash
tmux new -s bt6x6
cd /data1/dfa-games/src
```

If the machine was rebooted or user services were restarted, the runtime `systemd-oomd`
setting may have reset. For a tmux-based run, verify or reapply it:

```bash
sudo systemctl set-property --runtime user@$(id -u).service ManagedOOMMemoryPressure=auto
systemctl show user@$(id -u).service \
    -p ManagedOOMMemoryPressure \
    -p ManagedOOMMemoryPressureLimit \
    -p MemoryCurrent \
    -p MemoryPeak
```

This only avoids `systemd-oomd` memory-pressure kills of the user slice. It does not prevent
kernel global OOM if the process truly exhausts RAM/swap.

```bash
cd /data1/dfa-games/src
./run_forward_backward.pl breakthrough_6x6 85 16 2>&1 | tee -a bt6x6_retry_serial.log
```

The pipeline will rerun earlier steps, but cached outputs should load quickly:

1. `validate_terminal`
2. `build_forward breakthrough_6x6 85`
3. `validate_forward`
4. `build_backward breakthrough_6x6 16`
5. `validate_backward`
6. `build_forward_backward breakthrough_6x6 85 16`
7. `validate_forward_backward`
8. `stats_forward_backward`

Expected resume point: it should load completed backward cache and continue at or near
`backward,ply_max=014,side=1,losing`.

## Monitoring

In another tmux pane:

```bash
watch -n 60 'date; df -h /data1; free -h; pgrep -af "build_forward|build_backward|build_forward_backward|run_forward_backward"'
```

If it dies again, immediately inspect:

```bash
journalctl -k --since "2 hours ago" | tail -200
journalctl --since "2 hours ago" | rg -i 'oom|killed process|build_backward|build_forward_backward|tmux|memory pressure'
tail -200 bt6x6_retry_serial.log
du -sh scratch/dfas_by_hash scratch/binarydfa scratch/temp
```

## Reachable-position count

Forward completed successfully. The exact **per-ply visit total** from the forward `size_cache`
files was:

```text
7,371,359,553,827,181
```

That double-counts boards reachable at multiple plies. The exact distinct board(+side) count
requires unioning the forward plies with `state_size`; do not run that until storage/RAM risks
are under control because it is another large BinaryDFA workload.

## Safety rules

- Never run two solves concurrently. They share `scratch/binarydfa` transient filenames.
- Work from `/data1/dfa-games/src`; scratch paths are relative to cwd.
- Keep the user's restored scratch cache intact. The cache is the only reason this can resume
  instead of restarting from scratch.
- Be precise about whether a failure was `systemd-oomd`, kernel OOM, disk full, or assertion.
  The 2026-06-19 failure was kernel OOM, not `systemd-oomd`.
- If uncertain, inspect logs and source before changing strategy.
