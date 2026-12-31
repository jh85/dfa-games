#!/usr/bin/env python3
"""Keeps free memory around while a solver runs, so that systemd-oomd
has no memory pressure to act on.

usage: memguard.py RUN_DIR [options]

  --low-gib N        start dropping page cache below N GiB MemFree (default 110)
  --high-gib N       ... and drop until N GiB are free (default 170)
  --pause-at N       SIGSTOP the solver when the session's memory pressure
                     ("full avg10" of user@UID.service) reaches N percent
                     (default 60; systemd-oomd kills at 90 for 20 s)
  --resume-at N      SIGCONT it below N percent (default 30), or after
                     45 s whatever the pressure
  --threads N        files are dropped by N threads (default 8)
  --once             drop everything that is not mapped, report, exit

Why: on 2026-12-24 systemd-oomd killed the 4x12 solve. The machine was
not out of memory (the solver had 260 of 723 GiB): the rest was page
cache of the solver's own files, MemFree was 3 GiB, and each union maps
and faults in up to 100 GiB of huge pages within seconds. All solver
threads then wait for the kernel to reclaim and compact memory, the
kernel counts that as memory pressure of the session (94% for 20 s),
and systemd-oomd kills the busiest cgroup of the session.

What it does, once a second:

1. below --low-gib of MemFree it drops the page cache of DFAs under
   RUN_DIR/scratch/dfas_by_hash that no process has mapped, coldest
   first (posix_fadvise DONTNEED: only clean pages that nobody maps go,
   the data stays on disk; a DFA is as warm as the last time it was
   seen in /proc/PID/maps of the solver or the validator). Pages
   dropped this way leave no trace in the page cache, so reading them
   again is plain disk I/O, not memory pressure.
2. at --pause-at percent pressure it stops the solver, drops cache,
   and lets it go on when the pressure has decayed. It only continues
   what it stopped itself, and not if tend.py reported a failed check
   or the disk is nearly full (tend.py's reasons to stop the solver).

It ends when the solver has been gone for ten minutes. Log lines go to
stdout: every drop, every pause, and a status line every ten minutes.
"""

import concurrent.futures
import ctypes
import os
import signal
import sys
import time

GIB = 2.0 ** 30
PAGE = os.sysconf("SC_PAGE_SIZE")
SYS_CACHESTAT = 451

libc = ctypes.CDLL(None, use_errno=True)


class CachestatRange(ctypes.Structure):
    _fields_ = [("off", ctypes.c_uint64), ("len", ctypes.c_uint64)]


class Cachestat(ctypes.Structure):
    _fields_ = [("nr_cache", ctypes.c_uint64), ("nr_dirty", ctypes.c_uint64),
                ("nr_writeback", ctypes.c_uint64), ("nr_evicted", ctypes.c_uint64),
                ("nr_recently_evicted", ctypes.c_uint64)]


def log(message):
    print("%s %s" % (time.strftime("%m-%d %H:%M:%S"), message), flush=True)


def cached_pages(fd):
    """pages of the file in the page cache, or None if the kernel cannot tell"""
    whole = CachestatRange(0, 0)
    result = Cachestat()
    if libc.syscall(SYS_CACHESTAT, fd, ctypes.byref(whole), ctypes.byref(result), 0) != 0:
        return None
    return result.nr_cache


def meminfo():
    output = {}
    with open("/proc/meminfo") as handle:
        for line in handle:
            key, value = line.split(":")
            output[key] = int(value.split()[0]) / 1048576.0
    return output


def session_pressure_path():
    try:
        with open("/proc/self/cgroup") as handle:
            group = handle.read().strip().split("::", 1)[1]
        parts = group.split("/")
        for index, part in enumerate(parts):
            if part.startswith("user@") and part.endswith(".service"):
                path = "/sys/fs/cgroup" + "/".join(parts[:index + 1]) + "/memory.pressure"
                if os.path.exists(path):
                    return path
    except (OSError, IndexError):
        pass
    return "/proc/pressure/memory"


def read_pressure(path):
    """(full avg10, full avg60, total stalled seconds)"""
    with open(path) as handle:
        for line in handle:
            if line.startswith("full"):
                fields = dict(item.split("=") for item in line.split()[1:])
                return float(fields["avg10"]), float(fields["avg60"]), int(fields["total"]) / 1e6
    return 0.0, 0.0, 0.0


def free_gib(path):
    st = os.statvfs(path)
    return st.f_bavail * st.f_frsize / GIB


def drop_directory(path):
    """drops the cached pages of a DFA directory. returns (pages dropped, pages left)"""
    dropped = 0
    left = 0
    try:
        entries = [entry.path for entry in os.scandir(path) if entry.is_file()]
    except OSError:
        return 0, 0
    for name in entries:
        try:
            fd = os.open(name, os.O_RDONLY)
        except OSError:
            continue
        try:
            before = cached_pages(fd)
            if before == 0:
                continue
            os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
            after = cached_pages(fd)
            if before is not None and after is not None:
                dropped += max(before - after, 0)
                left += after
        except OSError:
            pass
        finally:
            os.close(fd)
    return dropped, left


class Guard(object):
    def __init__(self, run_dir, options):
        self.run_dir = os.path.realpath(run_dir)
        self.val_dir = self.run_dir + ".val"
        self.by_hash = os.path.join(self.run_dir, "scratch", "dfas_by_hash")
        self.options = options
        self.pressure_path = session_pressure_path()
        # hash -> [time last seen mapped (0: never), may have cached pages]
        self.table = {}
        self.mapped = set()
        self.paused = None
        self.pool = concurrent.futures.ThreadPoolExecutor(options["threads"])
        self.dropped_gib = 0.0
        self.drops = 0
        self.pauses = 0
        self.exhausted_logged = 0.0

    # processes

    def processes(self):
        """pid -> kind of the solver and validator processes of this run"""
        found = {}
        for pid in os.listdir("/proc"):
            if not pid.isdigit():
                continue
            try:
                cwd = os.path.realpath(os.readlink("/proc/%s/cwd" % pid))
                if cwd not in (self.run_dir, self.val_dir):
                    continue
                exe = os.path.basename(os.readlink("/proc/%s/exe" % pid))
            except OSError:
                continue
            if exe.startswith(("build_", "backward_step")):
                found[int(pid)] = "solver"
            elif exe.startswith("validate_sample"):
                found[int(pid)] = "validator"
        return found

    @staticmethod
    def state_of(pid):
        try:
            with open("/proc/%d/stat" % pid) as handle:
                return handle.read().rsplit(")", 1)[1].split()[0]
        except OSError:
            return "?"

    @staticmethod
    def rss_anon_gib(pid):
        try:
            with open("/proc/%d/status" % pid) as handle:
                for line in handle:
                    if line.startswith("RssAnon:"):
                        return int(line.split()[1]) / 1048576.0
        except OSError:
            pass
        return 0.0

    # what is where

    def scan(self):
        try:
            names = set(name for name in os.listdir(self.by_hash) if len(name) == 64)
        except OSError:
            return
        now = time.time()
        for name in names:
            if name not in self.table:
                self.table[name] = [now, True]
        for name in list(self.table):
            if name not in names:
                del self.table[name]

    def sample_maps(self, processes):
        mapped = set()
        for pid in processes:
            try:
                with open("/proc/%d/maps" % pid) as handle:
                    for line in handle:
                        slash = line.find("/")
                        if slash < 0:
                            continue
                        directory = os.path.dirname(line[slash:].rstrip("\n"))
                        name = os.path.basename(directory)
                        if len(name) == 64:
                            mapped.add(name)
            except OSError:
                continue
        now = time.time()
        for name in mapped:
            entry = self.table.get(name)
            if entry is None:
                self.table[name] = [now, True]
            else:
                entry[0] = now
                entry[1] = True
        self.mapped = mapped

    # dropping

    def drop(self, target_gib, why):
        start = time.time()
        free_before = meminfo()["MemFree"]
        candidates = sorted((entry[0], name) for name, entry in self.table.items()
                            if entry[1] and name not in self.mapped)
        dropped = 0
        directories = 0
        batch = 2 * self.options["threads"]
        for begin in range(0, len(candidates), batch):
            names = [name for _, name in candidates[begin:begin + batch]]
            paths = [os.path.join(self.by_hash, name) for name in names]
            for name, (gone, left) in zip(names, self.pool.map(drop_directory, paths)):
                dropped += gone
                directories += 1
                entry = self.table.get(name)
                if entry is not None:
                    # dirty pages stay until they are written: look again later
                    entry[1] = left * PAGE > (64 << 20)
            if target_gib is not None and meminfo()["MemFree"] >= target_gib:
                break
        else:
            if (target_gib is not None and meminfo()["MemFree"] < target_gib
                    and time.time() - self.exhausted_logged > 300):
                self.exhausted_logged = time.time()
                info = meminfo()
                log("nothing more to drop: %.0f GiB free, %.0f cached, %.0f dirty, %.0f mapped"
                    % (info["MemFree"], info["Cached"], info["Dirty"], info["Mapped"]))
        gib = dropped * PAGE / GIB
        self.dropped_gib += gib
        self.drops += 1
        if gib >= 1.0 or target_gib is None:
            log("%s: dropped %.1f GiB of page cache from %d DFAs in %.1f s, MemFree %.0f -> %.0f GiB"
                % (why, gib, directories, time.time() - start, free_before, meminfo()["MemFree"]))

    # pausing

    def pause(self, processes, avg10):
        pids = [pid for pid, kind in processes.items() if kind == "solver" and self.state_of(pid) != "T"]
        if not pids:
            return
        for pid in pids:
            try:
                os.kill(pid, signal.SIGSTOP)
            except OSError:
                pass
        self.paused = (time.time(), pids)
        self.pauses += 1
        log("PRESSURE %.0f%%: solver stopped (SIGSTOP)" % avg10)

    def resume(self, why):
        if self.paused is None:
            return
        started, pids = self.paused
        if os.path.exists(os.path.join(self.val_dir, "FAILED")):
            log("a check has failed (%s/FAILED): leaving the solver stopped" % self.val_dir)
            self.paused = None
            return
        if free_gib(self.run_dir) < 160:
            # tend.py stops the solver below 80 GiB free and continues it
            # above 160: in between it may be tend.py's stop by now
            if time.time() - self.exhausted_logged > 300:
                self.exhausted_logged = time.time()
                log("disk nearly full (%.0f GiB free): leaving the solver stopped for now" % free_gib(self.run_dir))
            return
        for pid in pids:
            try:
                os.kill(pid, signal.SIGCONT)
            except OSError:
                pass
        self.paused = None
        log("solver continued after %.0f s (%s)" % (time.time() - started, why))

    # main loop

    def run(self):
        options = self.options
        log("guarding %s: drop below %d GiB free up to %d, pause at %d%% pressure (%s)"
            % (self.run_dir, options["low_gib"], options["high_gib"], options["pause_at"], self.pressure_path))
        if options["once"]:
            self.scan()
            self.sample_maps(self.processes())
            self.drop(None, "once")
            return
        seen_solver = False
        gone_since = None
        last_scan = 0.0
        last_maps = 0.0
        last_status = time.time()
        stall_at_status = read_pressure(self.pressure_path)[2]
        while True:
            now = time.time()
            processes = self.processes()
            solver = [pid for pid, kind in processes.items() if kind == "solver"]
            if solver:
                gone_since = None
                if not seen_solver:
                    seen_solver = True
                    # what earlier processes left in the page cache
                    self.scan()
                    self.sample_maps(processes)
                    for entry in self.table.values():
                        entry[0] = 0.0
                    self.drop(None, "solver %s found" % ", ".join(map(str, solver)))
            elif seen_solver:
                if gone_since is None:
                    gone_since = now
                elif now - gone_since > 600:
                    log("solver gone for ten minutes: done (%d drops, %.0f GiB dropped, %d pauses)"
                        % (self.drops, self.dropped_gib, self.pauses))
                    return
            if now - last_scan >= 15:
                self.scan()
                last_scan = now
            if now - last_maps >= 2:
                self.sample_maps(processes)
                last_maps = now

            avg10, avg60, stalled = read_pressure(self.pressure_path)
            free = meminfo()["MemFree"]
            if self.paused is None and avg10 >= options["pause_at"]:
                self.pause(processes, avg10)
                self.sample_maps(processes)
                self.drop(options["high_gib"], "pressure %.0f%%" % avg10)
            elif self.paused is not None:
                waited = now - self.paused[0]
                if avg10 < options["resume_at"]:
                    self.resume("pressure %.0f%%" % avg10)
                elif waited > 45:
                    self.resume("pressure still %.0f%%" % avg10)
            if free < options["low_gib"]:
                self.sample_maps(processes)
                last_maps = time.time()
                self.drop(options["high_gib"], "%.0f GiB free" % free)

            if now - last_status >= 600:
                info = meminfo()
                log("status: MemFree %.0f GiB, cached %.0f, dirty %.0f, mapped %.0f, solver RssAnon %.0f; "
                    "pressure avg10 %.1f%% avg60 %.1f%%, stalled %.1f s in the last %d s; "
                    "%d DFAs known, %d mapped; so far %d drops (%.0f GiB), %d pauses"
                    % (info["MemFree"], info["Cached"], info["Dirty"], info["Mapped"],
                       sum(self.rss_anon_gib(pid) for pid in solver), avg10, avg60,
                       stalled - stall_at_status, now - last_status,
                       len(self.table), len(self.mapped), self.drops, self.dropped_gib, self.pauses))
                last_status = now
                stall_at_status = stalled
            time.sleep(1)


def main():
    arguments = sys.argv[1:]
    options = {"low_gib": 110, "high_gib": 170, "pause_at": 60, "resume_at": 30, "threads": 8, "once": False}
    positional = []
    index = 0
    while index < len(arguments):
        argument = arguments[index]
        if argument == "--once":
            options["once"] = True
        elif argument.startswith("--"):
            key = argument[2:].replace("-", "_")
            if key not in options or index + 1 >= len(arguments):
                sys.exit(__doc__)
            index += 1
            options[key] = int(arguments[index])
        else:
            positional.append(argument)
        index += 1
    if len(positional) != 1:
        sys.exit(__doc__)
    guard = Guard(positional[0], options)
    if not os.path.isdir(guard.by_hash):
        sys.exit("no scratch/dfas_by_hash under %s" % guard.run_dir)

    def leave(signum, frame):
        raise SystemExit(0)
    signal.signal(signal.SIGTERM, leave)
    try:
        guard.run()
    finally:
        # never leave behind a solver that this program stopped
        if guard.paused is not None:
            for pid in guard.paused[1]:
                try:
                    os.kill(pid, signal.SIGCONT)
                except OSError:
                    pass
            log("leaving: solver continued")


if __name__ == "__main__":
    main()
