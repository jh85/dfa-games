#!/usr/bin/env python3
"""verify_named.py BOARD [--cold] : after a crash or power cut, checks
that the saved results of runs/s_BOARD are what the solver wrote.

A solve with DFA_GAMES_HASH=layered names every DFA directory under
scratch/dfas_by_hash with the layered hash of its content, and the
solver does not fsync (DFA_GAMES_NO_SYNC=1), so a result that was named
minutes before a power cut may be truncated on disk. This recomputes
the hash of every DFA that a name in scratch/breakthrough_BOARD points
to and compares it with the directory name. Both of the solver's hashes
are worked out, and a DFA is intact if either is its name: the layered
hash (DFA::calculate_hash_tree of fast/DFA.cpp) names the results of
the solve, the plain SHA-256 (DFA::calculate_hash) those of the
tablebase build.

DFAs that tend.py moved to cold storage (a symbolic link in
dfas_by_hash) are skipped unless --cold is given: tend.py flushed them
and read them back when it moved them, and reading terabytes from /hdd
takes hours.

Exit status 0 if every checked DFA is intact, 1 otherwise. Bad ones are
listed with the names that point to them. Read-only; safe while a
solver is running.
"""
import hashlib, os, struct, sys
from concurrent.futures import ThreadPoolExecutor

PIECE = 1 << 23


def check(directory, name, layers):
    try:
        with open(directory + '/initial_state', 'rb') as f:
            initial = f.read()
        if len(initial) != 4:
            return 'initial_state has %d bytes' % len(initial), 0
        sizes, layer_hashes, total = [], [], 0
        for layer in range(layers):
            size = os.path.getsize(directory + '/layer=%d' % layer)
            total += size
            if size % 12:
                return 'layer %d has %d bytes (not whole states)' % (layer, size), total
            sizes.append(size // 12)
        header = initial + struct.pack('<%di' % layers, *([3] * layers)) + struct.pack('<%dQ' % layers, *sizes)
        plain = hashlib.sha256()
        plain.update(header)
        for layer in range(layers):
            pieces = hashlib.sha256()
            with open(directory + '/layer=%d' % layer, 'rb', buffering=0) as f:
                while True:
                    block = f.read(PIECE)
                    if not block:
                        break
                    pieces.update(hashlib.sha256(block).digest())
                    plain.update(block)
            layer_hashes.append(pieces.digest())
        if plain.hexdigest() == name:
            return 'ok', total
        h = hashlib.sha256()
        h.update(b'dfa-games layered hash 1\0')
        h.update(header)
        for x in layer_hashes:
            h.update(x)
        return ('ok' if h.hexdigest() == name else 'content hashes are %s (layered) and %s (plain)' % (h.hexdigest(), plain.hexdigest())), total
    except OSError as e:
        return 'cannot read: %s' % e, 0


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    flags = [a for a in sys.argv[1:] if a.startswith('--')]
    if len(args) != 1 or any(f != '--cold' for f in flags):
        sys.exit(__doc__)
    board = args[0]
    width, height = map(int, board.split('x'))
    layers = width * height
    scratch = "/data1/bt-work/runs/s_%s/scratch" % board
    by_hash = os.path.join(scratch, 'dfas_by_hash')
    names_dir = os.path.join(scratch, 'breakthrough_' + board)

    names = {}
    for n in sorted(os.listdir(names_dir)):
        if not os.path.islink(os.path.join(names_dir, n)):
            continue
        target = os.path.basename(os.readlink(os.path.join(names_dir, n)).rstrip('/'))
        names.setdefault(target, []).append(n)
    todo, cold, missing = [], 0, []
    for name in names:
        path = os.path.join(by_hash, name)
        if not os.path.isdir(path):
            missing.append(name)
        elif os.path.islink(path) and '--cold' not in flags:
            cold += 1
        else:
            todo.append(name)
    print('%d names -> %d distinct DFAs: checking %d, %d in cold storage skipped, %d missing'
          % (sum(map(len, names.values())), len(names), len(todo), cold, len(missing)), flush=True)
    bad = 0
    for name in missing:
        bad += 1
        print('MISSING %s %s' % (name, names[name]))
    total = 0
    with ThreadPoolExecutor(48) as pool:
        for name, (result, size) in zip(todo, pool.map(lambda n: check(os.path.join(by_hash, n), n, layers), todo)):
            total += size
            if result != 'ok':
                bad += 1
                print('BAD %s: %s %s' % (name, result, names[name]), flush=True)
    print('checked %.1f GiB; %d bad of %d' % (total / 2**30, bad, len(todo) + len(missing)))
    sys.exit(1 if bad else 0)


main()
