#!/usr/bin/env python3
"""Looks after a long backward solve while it runs.

usage: tend.py RUN_DIR GAME FIRST_EMPTY_PLY COLD_DIR [options]

  --free-target-gib N   move cold plies to COLD_DIR while RUN_DIR's file
                        system has less than N GiB free (default 600;
                        a huge value moves every cold ply)
  --stop-below-gib N    SIGSTOP the solver below N GiB free (default 80),
                        SIGCONT it again above twice that
  --samples N           positions sampled per ply (default 200000)
  --threads N           validator threads (default 16)
  --validator PATH      validate_sample binary to copy (default: the one
                        in /data1/bt-work/fast)
  --interval N          seconds between rounds (default 60)
  --min-offload-mib N   leave sets smaller than this where they are
                        (default 1024)
  --once                one round, then exit
  --no-wait             do not wait for a solver to appear: check what
                        is there and exit

Every round it

1. (all the time, every 5 seconds, from a thread of its own) stops the
   solver if the disk is nearly full, and lets it go on once there is
   room again;
2. checks every ply the solver has finished with validate_sample (the
   ply itself and the sets of the next ply). A failed check stops the
   solver (SIGSTOP) and ends this program with status 3;
3. moves the sets of cold plies to COLD_DIR and leaves symbolic links
   behind, when space is short. A ply is cold when it and the ply below
   it have been checked and the solver is at least two plies past it.
   A copy is flushed, read back from the disk and compared with the
   original's SHA-256 before the original is replaced.

It ends when the solver is gone and nothing is left to check. It can
be stopped and started again at any time: the plies checked so far are
kept in VAL_DIR/state.json, and a move that was interrupted is cleaned
up or done again. (The solver flushes a result to disk before it gives
it its name, so the results found after a crash are complete.)

The validator runs in VAL_DIR = RUN_DIR + ".val", whose scratch/ only
shares the results and dfas_by_hash with the solver: every program of
this code base numbers its temporary DFAs from zero in scratch/temp and
clears what it finds there, so a second program started in RUN_DIR
itself would delete temporary files of the solver.
"""

import ctypes
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time

GIB = 2.0 ** 30
BUFFER_BYTES = 1 << 24


def log(message):
    print("%s %s" % (time.strftime("%m-%d %H:%M:%S"), message), flush=True)


def free_gib(path):
    st = os.statvfs(path)
    return st.f_bavail * st.f_frsize / GIB


def solver_pids(run_dir):
    target = os.path.realpath(run_dir)
    found = []
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            if os.path.realpath(os.readlink("/proc/%s/cwd" % pid)) != target:
                continue
            exe = os.path.basename(os.readlink("/proc/%s/exe" % pid))
        except OSError:
            continue
        if exe.startswith("build_forward"):
            found.append(int(pid))
    return found


def exchange(path_a, path_b):
    """swap two directory entries atomically (renameat2 RENAME_EXCHANGE)"""
    libc = ctypes.CDLL(None, use_errno=True)
    at_fdcwd = -100
    rename_exchange = 2
    result = libc.renameat2(at_fdcwd, os.fsencode(path_a), at_fdcwd, os.fsencode(path_b),
                            ctypes.c_uint(rename_exchange))
    if result != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error), path_a)


def fsync_directory(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def listing(directory):
    """name -> (size, mtime_ns) of the regular files of a DFA directory"""
    output = {}
    for entry in os.scandir(directory):
        if not entry.is_file(follow_symlinks=False):
            raise RuntimeError("unexpected entry %s" % entry.path)
        st = entry.stat(follow_symlinks=False)
        output[entry.name] = (st.st_size, st.st_mtime_ns)
    return output


def copy_and_hash(source, target):
    """copy a file, flush it, and drop it from the page cache so that a
    later read comes from the disk. returns the SHA-256 of what was read."""
    digest = hashlib.sha256()
    with open(source, "rb", buffering=0) as fin, open(target, "wb", buffering=0) as fout:
        while True:
            block = fin.read(BUFFER_BYTES)
            if not block:
                break
            digest.update(block)
            fout.write(block)
        os.fsync(fout.fileno())
        os.posix_fadvise(fout.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)
    return digest.hexdigest()


def hash_file(path):
    digest = hashlib.sha256()
    with open(path, "rb", buffering=0) as fin:
        while True:
            block = fin.read(BUFFER_BYTES)
            if not block:
                break
            digest.update(block)
        os.posix_fadvise(fin.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)
    return digest.hexdigest()


class Tender(object):
    def __init__(self, run_dir, game, first_empty_ply, cold_dir, options):
        self.run_dir = os.path.realpath(run_dir)
        self.game = game
        self.last_ply = first_empty_ply - 1
        self.cold_dir = os.path.realpath(cold_dir)
        self.options = options
        self.scratch = os.path.join(self.run_dir, "scratch")
        self.by_hash = os.path.join(self.scratch, "dfas_by_hash")
        self.val_dir = self.run_dir + ".val"
        self.swap_dir = self.run_dir + ".swap"
        self.state_path = os.path.join(self.val_dir, "state.json")
        self.validated = set()
        self.stopped_by_us = False

    # setup

    def setup(self):
        if not os.path.isdir(self.by_hash):
            sys.exit("no scratch/dfas_by_hash under %s" % self.run_dir)
        os.makedirs(self.cold_dir, exist_ok=True)
        os.makedirs(self.swap_dir, exist_ok=True)
        if os.stat(self.swap_dir).st_dev != os.stat(self.by_hash).st_dev:
            sys.exit("%s is not on the file system of the run" % self.swap_dir)
        for name in os.listdir(self.swap_dir):
            # left by a move that was interrupted
            leftover = os.path.join(self.swap_dir, name)
            local = os.path.join(self.by_hash, name)
            if os.path.islink(leftover):
                # the link never took the directory's place
                os.unlink(leftover)
            elif os.path.islink(local) and os.path.isdir(local):
                # the link is in place: this is the original, half deleted
                shutil.rmtree(leftover)
            else:
                sys.exit("do not know what to make of %s" % leftover)
            log("cleaned up %s" % leftover)

        val_scratch = os.path.join(self.val_dir, "scratch")
        os.makedirs(val_scratch, exist_ok=True)
        for name in ("temp", "binarydfa", "change_cache", "difference_cache", "intersection_cache",
                     "inverse_cache", "move_nodes", "union_cache"):
            os.makedirs(os.path.join(val_scratch, name), exist_ok=True)
        for name in (self.game, "dfas_by_hash"):
            link = os.path.join(val_scratch, name)
            if not os.path.islink(link):
                os.symlink(os.path.join(self.scratch, name), link)
        shutil.copy2(self.options["validator"], os.path.join(self.val_dir, "validate_sample"))

        if os.path.exists(self.state_path):
            with open(self.state_path) as handle:
                self.validated = set(json.load(handle)["validated"])
            log("resuming: %d plies already checked" % len(self.validated))

    def save_state(self):
        temporary = self.state_path + ".tmp"
        with open(temporary, "w") as handle:
            json.dump({"validated": sorted(self.validated)}, handle)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, self.state_path)

    # what the solver has finished

    def result_path(self, ply, kind):
        return os.path.join(self.scratch, self.game,
                            "forward_backward,forward_ply_max=%03d,backward_ply_max=000,ply=%03d,%s"
                            % (self.last_ply, ply, kind))

    def finished(self, ply):
        return all(os.path.isdir(self.result_path(ply, kind)) for kind in ("winning", "losing"))

    def finished_plies(self):
        return [ply for ply in range(self.last_ply, -1, -1) if self.finished(ply)]

    # 1. disk watchdog

    def watchdog(self):
        free = free_gib(self.run_dir)
        stop_below = self.options["stop_below_gib"]
        pids = solver_pids(self.run_dir)
        if free < stop_below and pids and not self.stopped_by_us:
            for pid in pids:
                os.kill(pid, signal.SIGSTOP)
            self.stopped_by_us = True
            log("DISK LOW: %.0f GiB free, solver stopped (SIGSTOP) until there is room" % free)
        elif self.stopped_by_us and free > 2 * stop_below:
            for pid in pids:
                os.kill(pid, signal.SIGCONT)
            self.stopped_by_us = False
            log("%.0f GiB free again, solver continued" % free)

    # 2. validation

    def validate(self, finished):
        done = set(finished)
        for ply in finished:
            if ply in self.validated:
                continue
            if ply < self.last_ply and (ply + 1) not in done:
                continue
            command = ["./validate_sample", self.game, str(self.last_ply), str(self.options["samples"]),
                       "0", "1", str(self.options["threads"]), str(ply), str(ply)]
            start = time.time()
            with open(os.path.join(self.val_dir, "validate.log"), "a") as out:
                result = subprocess.run(command, cwd=self.val_dir, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, errors="replace")
                out.write(result.stdout)
            lines = [line for line in result.stdout.splitlines() if line.startswith("PLY %d " % ply)]
            good = (result.returncode == 0 and "VALIDATION PASSED" in result.stdout and len(lines) == 1 and
                    (lines[0].endswith(" errors 0") or lines[0].endswith("has no positions")))
            if not good:
                log("VALIDATION FAILED at ply %d (status %d); see %s/validate.log"
                    % (ply, result.returncode, self.val_dir))
                for pid in solver_pids(self.run_dir):
                    os.kill(pid, signal.SIGSTOP)
                    log("solver %d stopped (SIGSTOP)" % pid)
                with open(os.path.join(self.val_dir, "FAILED"), "w") as handle:
                    handle.write("ply %d\n%s\n" % (ply, result.stdout[-4000:]))
                sys.exit(3)
            self.validated.add(ply)
            self.save_state()
            log("ply %d checked in %.0f s: %s" % (ply, time.time() - start, lines[0]))

    # 3. moving cold plies away

    def cold_plies(self, finished):
        if not finished:
            return []
        lowest = min(finished)
        return [ply for ply in finished
                if ply >= lowest + 2 and ply in self.validated and (ply - 1) in self.validated]

    def offload(self, finished):
        target = self.options["free_target_gib"]
        for ply in self.cold_plies(finished):
            for kind in ("winning", "losing"):
                if free_gib(self.run_dir) >= target:
                    return
                link = os.readlink(self.result_path(ply, kind))
                name = os.path.basename(link.rstrip("/"))
                local = os.path.join(self.by_hash, name)
                if os.path.islink(local) or not os.path.isdir(local):
                    continue
                before = listing(local)
                total = sum(size for size, _ in before.values())
                if total < self.options["min_offload_mib"] * (1 << 20):
                    continue
                self.move(ply, kind, name, local, before, total)

    def move(self, ply, kind, name, local, before, total):
        start = time.time()
        final = os.path.join(self.cold_dir, name)
        partial = final + ".partial"
        # leftovers of a move that was interrupted before the original
        # was replaced (the caller made sure the original is still here)
        for leftover in (final, partial):
            if os.path.exists(leftover):
                shutil.rmtree(leftover)
        os.mkdir(partial)

        hashes = {}
        for file_name in sorted(before):
            hashes[file_name] = copy_and_hash(os.path.join(local, file_name), os.path.join(partial, file_name))
        fsync_directory(partial)
        os.rename(partial, final)
        fsync_directory(self.cold_dir)

        # read the copy back from the disk
        for file_name in sorted(before):
            if hash_file(os.path.join(final, file_name)) != hashes[file_name]:
                shutil.rmtree(final)
                raise RuntimeError("copy of %s/%s differs from the original" % (name, file_name))
        if listing(local) != before:
            shutil.rmtree(final)
            log("ply %d %s changed while it was copied: left where it is" % (ply, kind))
            return
        if set(os.listdir(final)) != set(before):
            raise RuntimeError("copy of %s has other files than the original" % name)

        # put a link in the directory's place, then delete the directory
        swap = os.path.join(self.swap_dir, name)
        os.symlink(final, swap)
        exchange(swap, local)
        fsync_directory(self.by_hash)
        shutil.rmtree(swap)
        log("ply %d %s moved to %s: %.1f GiB in %.0f s, %.0f GiB free"
            % (ply, kind, final, total / GIB, time.time() - start, free_gib(self.run_dir)))

    # main loop

    def watch(self):
        # a round can take long (a copy of a large set takes many
        # minutes), and the solver writes gigabytes a second
        while True:
            try:
                self.watchdog()
            except Exception as error:
                log("watchdog: %s" % error)
            time.sleep(5)

    def round(self):
        finished = self.finished_plies()
        self.validate(finished)
        self.offload(finished)
        return finished

    def run(self):
        self.setup()
        log("tending %s: results up to ply %d, cold storage %s" % (self.run_dir, self.last_ply, self.cold_dir))
        threading.Thread(target=self.watch, daemon=True).start()
        seen_solver = False
        while True:
            finished = self.round()
            if self.options["once"]:
                return
            running = bool(solver_pids(self.run_dir))
            seen_solver = seen_solver or running
            if not running:
                everything = len(self.validated) == self.last_ply + 1
                if everything:
                    log("all %d plies checked, solver gone: done" % (self.last_ply + 1))
                    return
                if seen_solver or self.options["no_wait"]:
                    # one more round for results named since the last look
                    finished = self.round()
                    if len(self.validated) == self.last_ply + 1:
                        log("all %d plies checked, solver gone: done" % (self.last_ply + 1))
                        return
                    log("solver gone with %d of %d plies finished and %d checked"
                        % (len(finished), self.last_ply + 1, len(self.validated)))
                    sys.exit(4)
            time.sleep(self.options["interval"])


def main():
    arguments = sys.argv[1:]
    options = {"free_target_gib": 600.0, "stop_below_gib": 80.0, "samples": 200000, "threads": 16,
               "validator": "/data1/bt-work/fast/validate_sample", "interval": 60.0,
               "once": False, "no_wait": False, "min_offload_mib": 1024.0}
    positional = []
    index = 0
    while index < len(arguments):
        argument = arguments[index]
        if argument in ("--once", "--no-wait"):
            options[argument[2:].replace("-", "_")] = True
        elif argument.startswith("--"):
            key = argument[2:].replace("-", "_")
            if key not in options or index + 1 >= len(arguments):
                sys.exit(__doc__)
            kind = type(options[key])
            options[key] = kind(arguments[index + 1])
            index += 1
        else:
            positional.append(argument)
        index += 1
    if len(positional) != 4:
        sys.exit(__doc__)
    run_dir, game, first_empty_ply, cold_dir = positional
    if not re.fullmatch(r"[a-z]+_\d+x\d+", game):
        sys.exit("unexpected game name %s" % game)
    Tender(run_dir, game, int(first_empty_ply), cold_dir, options).run()


if __name__ == "__main__":
    main()
