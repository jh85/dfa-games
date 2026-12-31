#!/usr/bin/env python3
"""plysizes.py SCRATCH GAME : states of the winning and losing DFA of every ply."""
import os, re, sys
scratch, game = sys.argv[1], sys.argv[2]
names = os.path.join(scratch, game)
sizes = {}
for name in os.listdir(names):
    m = re.match(r"forward_backward,forward_ply_max=\d+,backward_ply_max=\d+,ply=(\d+),(winning|losing)$", name)
    if not m:
        continue
    target = os.path.join(scratch, "dfas_by_hash", os.path.basename(os.readlink(os.path.join(names, name)).rstrip("/")))
    try:
        states = sum(os.path.getsize(os.path.join(target, f)) // 12 for f in os.listdir(target) if f.startswith("layer="))
    except OSError:
        continue
    sizes.setdefault(int(m.group(1)), {})[m.group(2)] = states
for ply in sorted(sizes):
    s = sizes[ply]
    print(ply, s.get("winning", 0), s.get("losing", 0))
