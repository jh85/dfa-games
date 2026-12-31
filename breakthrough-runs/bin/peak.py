#!/usr/bin/env python3
"""peak.py SCRATCH GAME : sizes of the named per-ply results of a solve.

Prints the largest winning/losing DFA (states), the largest layer in any of
them, the sum over all winning and losing results, and the largest forward
(reachable) DFA.
"""
import os, re, sys

def dfa_layers(path):
    out = []
    for name in os.listdir(path):
        if name.startswith("layer="):
            out.append(os.path.getsize(os.path.join(path, name)) // 12)
    return out

def main():
    scratch, game = sys.argv[1], sys.argv[2]
    names = os.path.join(scratch, game)
    best = {}      # kind -> (states, name, max layer)
    total = {}
    seen = {}
    for name in sorted(os.listdir(names)):
        link = os.path.join(names, name)
        if not os.path.islink(link):
            continue
        if name.startswith("forward,ply="):
            kind = "forward"
        elif name.startswith("forward_backward,") and name.endswith(",winning"):
            kind = "winning"
        elif name.startswith("forward_backward,") and name.endswith(",losing"):
            kind = "losing"
        else:
            continue
        target = os.path.join(scratch, "dfas_by_hash", os.path.basename(os.readlink(link).rstrip("/")))
        if target not in seen:
            layers = dfa_layers(target) if os.path.isdir(target) else []
            seen[target] = (sum(layers), max(layers) if layers else 0)
        states, max_layer = seen[target]
        total[kind] = total.get(kind, 0) + states
        if kind not in best or states > best[kind][0]:
            best[kind] = (states, name, max_layer)
    for kind in ("forward", "winning", "losing"):
        if kind in best:
            states, name, max_layer = best[kind]
            ply = re.search(r"ply=(\d+)(?:,|$)", name.replace("forward_ply_max=", "f=").replace("backward_ply_max=", "b="))
            print("%-8s peak %13d states (ply %s), its largest layer %12d (%.1f%%), sum over plies %.4e" %
                  (kind, states, ply.group(1) if ply else "?", max_layer, 100.0 * max_layer / max(states, 1), total[kind]))

if __name__ == "__main__":
    main()
