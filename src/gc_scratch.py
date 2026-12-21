#!/usr/bin/env python3
"""Delete the intermediate DFAs of a scratch directory, keeping results.

usage: gc_scratch.py RUN_DIR [--delete]

Keeps every DFA that a name outside of the caches points to (the
directories of scratch/ other than dfas_by_hash, temp, binarydfa,
move_nodes and *_cache: the per-ply results of each game and such), and
deletes all other entries of scratch/dfas_by_hash together with the
contents of the caches, move_nodes, temp and binarydfa.

Without --delete it only reports what it would do.

Do not run it while a solver is working in RUN_DIR: it would delete
intermediate DFAs that the solver is still using. It refuses to start
if it finds a process whose working directory is RUN_DIR.
"""

import os
import shutil
import sys


def find_processes_in(directory):
    found = []
    target = os.path.realpath(directory)
    for pid in os.listdir("/proc"):
        if not pid.isdigit() or int(pid) == os.getpid():
            continue
        try:
            cwd = os.path.realpath(os.readlink("/proc/%s/cwd" % pid))
        except OSError:
            continue
        if cwd == target or cwd.startswith(target + os.sep):
            found.append(int(pid))
    return found


def directory_bytes(path):
    total = 0
    for root, _, files in os.walk(path):
        for name in files:
            try:
                total += os.lstat(os.path.join(root, name)).st_blocks * 512
            except OSError:
                pass
    return total


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    flags = [a for a in sys.argv[1:] if a.startswith("--")]
    if len(args) != 1 or any(f != "--delete" for f in flags):
        sys.exit(__doc__)
    delete = "--delete" in flags

    run_dir = args[0]
    scratch = os.path.join(run_dir, "scratch")
    by_hash = os.path.join(scratch, "dfas_by_hash")
    if not os.path.isdir(by_hash):
        sys.exit("no scratch/dfas_by_hash under %s" % run_dir)

    processes = find_processes_in(run_dir)
    if processes:
        sys.exit("processes are running in %s (pids %s): not touching it" %
                 (run_dir, ", ".join(map(str, processes))))

    transient = []
    keep = set()
    lasting_names = 0
    for entry in sorted(os.listdir(scratch)):
        path = os.path.join(scratch, entry)
        if entry == "dfas_by_hash" or not os.path.isdir(path) or os.path.islink(path):
            continue
        if entry in ("temp", "binarydfa", "move_nodes") or entry.endswith("_cache"):
            transient.append(path)
            continue
        # a directory of lasting names: symbolic links to DFA
        # directories (os.walk lists those under dirs, not files)
        for root, dirs, files in os.walk(path):
            for name in dirs + files:
                link = os.path.join(root, name)
                if not os.path.islink(link):
                    continue
                target = os.path.basename(os.readlink(link).rstrip("/"))
                if len(target) == 64:
                    keep.add(target)
                    lasting_names += 1

    entries = [e for e in os.listdir(by_hash) if len(e) == 64]
    doomed = [e for e in entries if e not in keep]
    missing = [h for h in keep if h not in set(entries)]

    doomed_bytes = 0
    for entry in doomed:
        path = os.path.join(by_hash, entry)
        if os.path.islink(path):
            continue
        doomed_bytes += directory_bytes(path)

    print("%d lasting names point to %d DFAs (%d of them missing from dfas_by_hash)" %
          (lasting_names, len(keep), len(missing)))
    print("%d of %d dfas_by_hash entries are not kept: %.1f GiB" %
          (len(doomed), len(entries), doomed_bytes / 2.0 ** 30))
    print("transient directories to empty: %s" % ", ".join(os.path.basename(t) for t in transient))

    if not delete:
        print("nothing deleted (run again with --delete)")
        return

    if not keep:
        sys.exit("found no results to keep, which would delete every DFA: not deleting anything")
    if missing:
        sys.exit("some results are already missing their DFAs: not deleting anything")

    for entry in doomed:
        path = os.path.join(by_hash, entry)
        if os.path.islink(path):
            os.unlink(path)
        else:
            shutil.rmtree(path)
    for path in transient:
        for name in os.listdir(path):
            item = os.path.join(path, name)
            if os.path.isdir(item) and not os.path.islink(item):
                shutil.rmtree(item)
            else:
                os.unlink(item)
    print("deleted")


if __name__ == "__main__":
    main()
