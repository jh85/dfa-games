#!/usr/bin/env python3
"""offload.py BOARD COLD_DIR KIND [MIN_MIB]

Moves the exact-ply results of one kind (winning or losing) of
runs/s_BOARD that are still on /data1 to COLD_DIR, the way tend.py does
during a solve: copy, fsync, read the copy back from the disk and
compare SHA-256, then put a symbolic link in the directory's place and
delete the original. Results smaller than MIN_MIB (default 64) stay.
Do not run it while a solver is working on the run.
"""
import os, shutil, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tend

def log(message):
    print("%s %s" % (time.strftime("%m-%d %H:%M:%S"), message), flush=True)

def main():
    if len(sys.argv) not in (4, 5) or sys.argv[3] not in ("winning", "losing"):
        sys.exit(__doc__)
    board, cold, kind = sys.argv[1:4]
    minimum = (int(sys.argv[4]) if len(sys.argv) == 5 else 64) << 20
    run = "/data1/bt-work/runs/s_" + board
    by_hash = os.path.join(run, "scratch", "dfas_by_hash")
    names_dir = os.path.join(run, "scratch", "breakthrough_" + board)
    swap_dir = run + ".swap"
    os.makedirs(swap_dir, exist_ok=True)
    os.makedirs(cold, exist_ok=True)
    moved = 0
    for entry in sorted(os.listdir(names_dir)):
        if not entry.startswith("forward_backward,") or not entry.endswith("," + kind):
            continue
        name = os.path.basename(os.readlink(os.path.join(names_dir, entry)).rstrip("/"))
        local = os.path.join(by_hash, name)
        if os.path.islink(local) or not os.path.isdir(local):
            continue
        before = tend.listing(local)
        total = sum(size for size, _ in before.values())
        if total < minimum:
            continue
        start = time.time()
        final = os.path.join(cold, name)
        partial = final + ".partial"
        for leftover in (final, partial):
            if os.path.exists(leftover):
                shutil.rmtree(leftover)
        os.mkdir(partial)
        hashes = {}
        for file_name in sorted(before):
            hashes[file_name] = tend.copy_and_hash(os.path.join(local, file_name), os.path.join(partial, file_name))
        tend.fsync_directory(partial)
        os.rename(partial, final)
        tend.fsync_directory(cold)
        for file_name in sorted(before):
            if tend.hash_file(os.path.join(final, file_name)) != hashes[file_name]:
                shutil.rmtree(final)
                raise RuntimeError("copy of %s/%s differs from the original" % (name, file_name))
        if tend.listing(local) != before or set(os.listdir(final)) != set(before):
            shutil.rmtree(final)
            raise RuntimeError("%s changed while it was copied" % name)
        swap = os.path.join(swap_dir, name)
        os.symlink(final, swap)
        tend.exchange(swap, local)
        tend.fsync_directory(by_hash)
        shutil.rmtree(swap)
        moved += total
        log("%s moved to %s: %.1f GiB in %.0f s" % (entry.split("ply=")[-1], final, total / 2.0**30, time.time() - start))
    log("done: %.1f GiB moved" % (moved / 2.0**30))

main()
