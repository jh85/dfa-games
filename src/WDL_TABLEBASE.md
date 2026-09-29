# Compressed-DFA WDL tablebases

The WDL layer packages a completed `build_forward_backward` solve into four
minimized DFAs:

- reachable positions with side 0 to move;
- winning positions with side 0 to move;
- reachable positions with side 1 to move;
- winning positions with side 1 to move.

A reachable position that is absent from the corresponding winning DFA is a
loss. Breakthrough is finite and has no draws. Positions outside the forward
reachable set return `UNREACHABLE`; this tablebase deliberately does not assign
values to arbitrary legal-looking boards that cannot arise from the standard
initial position.

The small text manifest records the game, solve horizons, and SHA-256 content
hashes of the four DFAs. Named links and content-addressed data remain under
`scratch/`, using the solver's existing storage scheme.

## Build

Use a serial build on the large boards. This avoids the very high transient
memory use observed in the TBB-backed sort operations:

```bash
make clean
make SERIAL=1 build_forward build_forward_backward build_wdl_tablebase \
  query_wdl_tablebase validate_wdl_tablebase_dense
```

For a game whose first empty forward ply is `E`, finish the exact-ply solve
through `E-1`, then package it:

```bash
./build_forward_backward breakthrough_6x5 61 0
./build_wdl_tablebase breakthrough_6x5 62 0

./build_forward_backward breakthrough_5x6 71 0
./build_wdl_tablebase breakthrough_5x6 72 0
```

Using backward horizon zero starts from terminal/no-move positions and performs
ordinary exact backward induction over the saved reachable frontiers. Every
ply is checkpointed. A larger precomputed backward horizon can also be supplied
to both commands, but the horizon values must match.

`build_wdl_tablebase` refuses to emit a manifest unless:

1. `forward,ply=E` exists and is empty;
2. all W/L/unknown exact-ply artifacts through `E-1` exist; and
3. every unknown set is empty.

## Query

```bash
./query_wdl_tablebase \
  breakthrough_6x5 \
  scratch/breakthrough_6x5/wdl-tablebase-v1,first_empty_ply=062,backward_ply_max=000.manifest \
  0 \
  'xxxxxx/xxxxxx/....../oooooo/oooooo'
```

The symbols are `x` for side 0, `o` for side 1, and `.` for empty. Slashes,
vertical bars, and whitespace are ignored. Omit the board argument to read it
from standard input. The result is `WIN`, `LOSS`, or `UNREACHABLE`, always from
the stated side-to-move's perspective.

Membership takes one transition per square: 30 transitions on 5x6/6x5 and 36
on 6x6. It does not enumerate or decompress the represented positions.

## Cross-validation against the dense table

The validator has an independent implementation of the dense table's ZDD rank
and slab-file reader. It generates legal random playouts, samples reachable
positions, and compares the compressed result to the dense bit for the same
board and side to move. Sample zero is always the initial position.

```bash
./validate_wdl_tablebase_dense \
  breakthrough_6x5 \
  scratch/breakthrough_6x5/wdl-tablebase-v1,first_empty_ply=062,backward_ply_max=000.manifest \
  /data1/breakthrough/data 1000000 1
```

Run the analogous command for `breakthrough_5x6`. Different final arguments
give reproducible independent sample streams.

Reference results on this machine (seed 1, sampled reachable nonterminal
positions) are:

| Game | Samples | Wins | Losses | Initial position |
|---|---:|---:|---:|---|
| 6x5 | 1,000,000 | 721,648 | 278,352 | `LOSS` |
| 5x6 | 1,000,000 | 716,176 | 283,824 | `WIN` |

Both comparisons passed without a mismatch. This is randomized
cross-validation, not an exhaustive comparison of the enormous represented
state sets. The four packaged DFA payloads total 2,786,566,464 bytes for 6x5
and 967,736,040 bytes for 5x6 (not counting shared operation caches).

## 6x6 execution path

The historical `bt6x6_fwd.log` proves that the true last nonempty frontier is
ply 85 and the first empty frontier is ply 86. However, an artifact audit on
2026-08-24 found that the corresponding content-addressed DFA payloads were not
restored after the storage migration. A cache replay reconstructed valid named
frontiers only through ply 12. Treat the old log as horizon evidence, not as a
usable current forward table.

First resume the checkpointed forward build and let it reach the known empty
ply:

```bash
./build_forward breakthrough_6x6 86
```

Only after `forward,ply=086` exists and reports zero positions, run the
reachable-only exact induction and package it:

```bash
./build_forward_backward breakthrough_6x6 85 0
./build_wdl_tablebase breakthrough_6x6 86 0
```

Do not run another DFA solve concurrently: the programs share transient paths
under `scratch/binarydfa`. Monitor RAM and `/data1` while the solve crosses the
large middle plies. On this machine, the earlier unrestricted backward-horizon
16 construction reached roughly 743 GB anonymous RSS and was killed by the
kernel, so horizon zero is intentional. The completed exact-ply links make the
run restartable by issuing the same command again.

The dense 6x6 representation is not a viable fallback: its one-bit W/L payload
alone is about 125 TiB. The compressed result size is data-dependent and cannot
be guaranteed before the middle-ply DFAs are built.
