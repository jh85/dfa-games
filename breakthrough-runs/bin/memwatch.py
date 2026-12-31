#!/usr/bin/env python3
"""memwatch.py PID [SECONDS] [INTERVAL]: the process's CPU use next to kernel memory counters."""
import sys, time
pid = int(sys.argv[1]); total = float(sys.argv[2]) if len(sys.argv) > 2 else 120; step = float(sys.argv[3]) if len(sys.argv) > 3 else 5
names = ["compact_stall", "compact_fail", "thp_fault_alloc", "thp_fault_fallback", "pgscan_kswapd", "pgscan_direct", "pgsteal_kswapd", "pgsteal_direct", "allocstall_movable", "allocstall_normal", "pgmigrate_success", "compact_migrate_scanned", "compact_free_scanned"]
def vm():
    d = {}
    for line in open("/proc/vmstat"):
        k, v = line.split()
        d[k] = int(v)
    return d
def stat(path):
    f = open(path).read().rsplit(")", 1)[1].split()
    return f[0], int(f[11]), int(f[12])   # state, utime, stime
def psi(kind):
    line = open("/proc/pressure/" + kind).readline()
    return line.split("avg10=")[1].split()[0]
def mem():
    d = {}
    for line in open("/proc/meminfo"):
        k, v = line.split(":")
        d[k] = int(v.split()[0]) / 1048576.0
    return d
pv = vm(); pp = stat("/proc/%d/stat" % pid); pm = stat("/proc/%d/task/%d/stat" % (pid, pid)); t0 = time.time()
print("  time | proc user/sys cores | main thread st user%% sys%% | THP GiB/s cstall/s kswapd-scan direct-scan (M pages/s) migr-scan | free cached dirty GiB | psi mem io")
while time.time() - t0 < total:
    time.sleep(step)
    v = vm(); p = stat("/proc/%d/stat" % pid); m = stat("/proc/%d/task/%d/stat" % (pid, pid)); mi = mem()
    d = lambda k: (v[k] - pv[k]) / step
    print("%6.0f | %5.1f %5.1f | %s %3.0f %3.0f | %5.1f %6.0f %6.2f %6.2f %7.2f | %4.0f %4.0f %3.0f | %s %s" % (
        time.time() - t0, (p[1] - pp[1]) / 100.0 / step, (p[2] - pp[2]) / 100.0 / step,
        m[0], (m[1] - pm[1]) / step, (m[2] - pm[2]) / step,
        d("thp_fault_alloc") * 2 / 1024.0, d("compact_stall"), d("pgscan_kswapd") / 1e6, d("pgscan_direct") / 1e6, d("compact_migrate_scanned") / 1e6,
        mi["MemFree"], mi["Cached"], mi["Dirty"], psi("memory"), psi("io")))
    sys.stdout.flush()
    pv, pp, pm = v, p, m
