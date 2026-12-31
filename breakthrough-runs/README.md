# Breakthrough runs with the fast engine

Results of the strong solves of Breakthrough done with this branch, and the
scripts that ran them. The solver itself is in `../src`; the tablebase
format is described in `../src/WDL_TABLEBASE.md`.

Boards are written `WxH` = columns x rows. Side 0 (`x`) moves first.

## Results

Every position reachable from the standard initial position is classified
as a win or a loss for the side to move (Breakthrough has no draws). The
position counts are exact and count a board together with the side to
move.

| board | winner | distinct reachable positions | wins for the side to move | plies | tablebase (unpacked / archive) | solved |
|---|---|---:|---:|---:|---|---|
| 4x8 | first player | 4,519,522,703,613 | 37.5% | 90 | 1.4 GiB / not packaged | 2026-12-20 |
| 4x9 | first player | not counted | | 106 | not built | 2026-12-20 |
| 4x10 | first player | 313,089,873,827,991 | 39.6% | 122 | 34 GiB / 11 GB | 2026-12-20 |
| 4x11 | first player | 1,804,430,232,009,698 | 40.5% | 138 | 127 GiB / 42 GB | 2026-12-22 |
| 4x12 | first player | 8,682,208,673,682,924 | 41.4% | 154 | 389 GiB / 129 GB | 2026-12-25 |
| 4x13 | first player | 36,045,338,714,827,637 | 42.1% | 170 | 1,197 GiB / 388 GB | 2026-12-29 |
| 5x7 | first player | 322,985,203,762,807 | 33.6% | 92 | 29 GiB / 10 GB | 2026-12-20 |
| 7x5 | **second player** | 833,299,795,035,607 | 27.5% | 72 | 77 GiB / 24 GB | 2026-12-21 |
| 6x6 | first player | 2,211,324,356,809,730 | 30.2% | 86 | 53 GB / 18 GB | 2026-09-28 |

- 6x6 was first solved with the previous version of the solver (about two
  months, 2026-09-28). The fast engine repeats that solve in about 5.5
  hours with bit-identical results.
- On every board with 6 or more rows the first player wins, and on 7x5,
  as on the smaller boards with 5 or fewer rows, the second player wins.
- On all the 4-column boards every one of the 10 first moves wins.
- Time of the backward solve on the machine below: 4x10 2.3 h, 4x11 9.9 h,
  4x12 55 h, 4x13 83 h, 7x5 3.3 h (after a 2.7 h forward pass), 6x6 5.1 h.
  The forward pass takes minutes on the other boards.
- Each tablebase bundle has a README with its statistics and the checks
  that were run on it (sampling validation against a plain move generator
  for every ply and for the finished tablebase, recomputed content hashes,
  exact position counts).

Machine: 2x EPYC 9115 (64 threads), 723 GiB of RAM, 7.3 TB of NVMe (two
drives, RAID 0, XFS) for the working set and a 20 TB hard disk for the
per-ply sets that are no longer being read.

### Size of the solves

| board | positions summed over plies | states in all per-ply result DFAs | largest per-ply result DFA |
|---|---:|---:|---:|
| 6x6 | 7.4e15 | 2.7e10 | 1.5e9 |
| 4x12 | 1.8e16 | 1.7e11 | 5.4e9 |
| 4x13 | 7.2e16 | 4.7e11 | 1.4e10 |

A DFA state takes 12 bytes on disk. The per-ply results of 4x13 are about
5 TiB.

### 4x13: a tablebase in parts

A layer of a DFA cannot have more than 2^32 states. The winning set of one
side of 4x13 as a single DFA would have layers of about 7e9 states, so the
4x13 tablebase uses the format `compressed-dfa-wdl-v2`: the winning
positions of each side are partitioned by which squares of the top row
hold a side-0 piece, into three DFAs (none, exactly one, two or more).
Together they have about 1.1 times the states of the single DFA (measured
on 4x10 and 4x12, where the single DFA exists). `build_wdl_tablebase_split` builds the
parts from the per-ply results; on 4x8 and 4x10 the union of the parts is
identical, by content hash, to the single winning DFA.

### 6x7: tried, not solved

A trial on 2026-12-31 did the forward pass (23 minutes; 9.3e17 positions
summed over plies, 13 times 4x13) and the backward plies 109 to 42 in 9
hours, all of them passing the sampling check. It was stopped there: the
sets were still growing 1.68-fold every two plies (ply 42: 1.3e10 states),
the largest layer of a set is about 20% of the set, and so a single result
DFA would pass the 2^32 limit a few plies later (projected largest set:
5e10 to 8e10 states, total 1.2e12 to 2e12 states). Solving 6x7 with this
method would need the per-ply sets split the way the 4x13 tablebase is,
15 to 25 TiB of disk, and weeks of computation.

## Scripts

`bin/` and `tools/` are the scripts as they were used, kept as a record of
how the runs were done. They are **not portable as they are**: the paths
of the solving machine are written into them (`/data1/bt-work` for the
work directory with the solver tree in `fast/` and the runs in `runs/`,
`/hdd/bt-cold` for cold storage, `/hdd/bt_works` for the archives), and
several of them start or expect `systemd-run --user` units.

A run directory (`bin/mkrun.sh`) gets its own copy of the solver binaries
and its own `scratch/`.

Solving
- `bin/solve.sh`, `bin/run_solve.sh`: forward pass and exact backward
  induction with the fast options; a rerun continues from the last
  finished ply.
- `bin/solve_tended.sh` + `bin/tend.py`: the same with a companion process
  that checks every finished ply by sampling (`validate_sample`), moves
  plies that are no longer read to cold storage (copy, read back, compare,
  then swap in a symbolic link), and pauses the solver if the disk is
  about to fill up.
- `bin/memguard.py`: keeps free memory around while a solver runs (drops
  the page cache of DFAs that are not in use, pauses the solver under
  memory pressure), so that the kernel's and systemd's out-of-memory
  handling has nothing to act on.
- `bin/after_outage.sh` + `tools/verify_named.py`: restart after a crash
  or a power cut. The solve runs without fsync, so every saved result is
  re-hashed against its name before the solve continues.
- `bin/gc_scratch.py` is `../src/gc_scratch.py`: deletes the intermediate
  DFAs that no result refers to.

Tablebases and bundles
- `bin/finish_tb.sh`, `bin/make_bundle.sh`: tablebase with one winning DFA
  per side (`build_wdl_tablebase`), validation, hash check, bundle.
- `bin/finish_tb_split.sh`, `bin/make_bundle_split.sh`: the same for a
  tablebase in parts (`build_wdl_tablebase_split`); `bin/offload.py` moves
  per-ply sets of one kind to cold storage to make room.
- `bin/package_bundles.sh`: checksums, `tar | zstd -19 --long=27`, and a
  comparison of the archive with its source.
- `tools/query_v2.py`: the `tools/query.py` of the bundles; reads both
  tablebase formats, no dependencies.
- `tools/dfa_count.cpp`: exact number of positions in a DFA (128-bit
  counters).
- `tools/prefix_split_stats.cpp`: how a DFA would split if its positions
  were partitioned by the first row; used to choose the parts of the 4x13
  tablebase.

Measuring
- `tools/plytimes.py`, `bin/peak.py`, `bin/plysizes.py`: per-ply sizes and
  times from a solve's log or scratch directory.
- `tools/project_4x13.py`: projects the size of a running solve from the
  finished solve of the next smaller board.
- `bin/tbstep.sh`, `bin/step6x6.sh`, `bin/prof_step.sh`, `bin/bench.sh`,
  `tools/gdb_sampler.py`, `bin/memwatch.py`: repeat and profile single
  steps.
- `tools/dc_minimize.cpp`: experiment on how much smaller a DFA gets if it
  only has to be right on the reachable positions.

The remaining scripts in `bin/` are the chains and experiments of single
days (rehearsals of the cold-storage path, comparisons of engine versions,
board-order experiments); each says what it does in its first lines.
