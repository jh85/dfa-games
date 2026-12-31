#!/usr/bin/env python3
"""plytimes.py BWD_LOG... : per ply, the states of the winning and losing
DFA and the seconds the solver reports for building each (from the
"built ... => N states" and "load_or_build ... took Ns" lines of
build_forward_backward logs). Later logs override earlier ones.
Output: ply winning_states losing_states winning_s losing_s"""
import re, sys
st, tk = {}, {}
rb = re.compile(rb"^built \S+/forward_backward,\S*?ply=(\d+),(winning|losing) => (\d+) states")
rt = re.compile(rb"^load_or_build forward_backward,\S*?ply=(\d+),(winning|losing)\s+took (\d+)s")
for path in sys.argv[1:]:
    for line in open(path, "rb"):
        if line.startswith(b"built "):
            m = rb.match(line)
            if m: st[(int(m.group(1)), m.group(2))] = int(m.group(3))
        elif line.startswith(b"load_or_build f"):
            m = rt.match(line)
            if m: tk[(int(m.group(1)), m.group(2))] = int(m.group(3))
for ply in sorted({p for p, _ in st}, reverse=True):
    print(ply, st.get((ply, b"winning"), 0), st.get((ply, b"losing"), 0), tk.get((ply, b"winning"), -1), tk.get((ply, b"losing"), -1))
