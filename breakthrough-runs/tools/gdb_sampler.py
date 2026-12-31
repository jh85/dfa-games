# gdb_sampler.py : poor man's sampling profiler for a program started
# under gdb (no special privileges needed).
#
#   gdb -q -batch -x gdb_sampler.py --args PROGRAM ARGS...
#
# Every SAMPLE_MS milliseconds the program is interrupted and the stack
# of the main thread is recorded, together with how many threads were
# not idle. At the end the most common stacks are printed.
import gdb, os, signal, threading, time, collections

SAMPLE_MS = float(os.environ.get("SAMPLE_MS", "40"))
DEPTH = int(os.environ.get("SAMPLE_DEPTH", "7"))
stacks = collections.Counter()
alone = collections.Counter()
leafs = collections.Counter()
busy_hist = collections.Counter()
state = {"running": True, "pid": None, "samples": 0}

def strip_brackets(name, open_ch, close_ch):
    out = []; depth = 0
    for ch in name:
        if ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth = max(0, depth - 1)
        elif depth == 0:
            out.append(ch)
    return "".join(out)

def short_name(name):
    # "(anonymous namespace)::reduce_layer<...>(...)::{lambda(int)#1}::operator()(int) const"
    #   -> "reduce_layer::{lambda#1}"
    if not name:
        return "?"
    n = name.replace("(anonymous namespace)::", "")
    n = n.replace("operator()", "CALL")
    n = strip_brackets(n, "<", ">")
    n = strip_brackets(n, "(", ")")
    n = n.replace("{lambda", "{L").replace(" const", "").replace("::CALL", "")
    n = n.replace("BinaryDFA::", "").replace("std::", "")
    return n[-64:]

def frames_of(thread):
    thread.switch()
    out = []
    f = gdb.newest_frame()
    while f is not None and len(out) < 40:
        name = f.name()
        out.append(name if name else "??")
        f = f.older()
    return out

IDLE = ("futex", "pthread_cond", "__lll_lock_wait", "syscall", "nanosleep", "epoll", "sched_yield", "do_futex")

def sample():
    try:
        inf = gdb.selected_inferior()
        main = None
        busy = 0
        for th in inf.threads():
            fr = frames_of(th)
            idle = any(any(k in x for k in IDLE) for x in fr[:4]) and not any("BinaryDFA" in x or "DFA::" in x for x in fr[:3])
            if th.num == 1:
                main = fr
            elif not idle:
                busy += 1
        if main is not None:
            short = [short_name(x) for x in main[:DEPTH]]
            kind = "main only" if busy == 0 else ("main + 1-4" if busy <= 4 else "main + many")
            stacks[" < ".join(short)] += 1
            leafs[short[0]] += 1
            busy_hist[kind] += 1
            if busy <= 4:
                # what the main thread is doing while (nearly) alone:
                # name the first frames that say something
                named = [short_name(x) for x in main[:16] if x and x != "??" and not x.startswith("std::") and not x.startswith("__gnu") and not x.startswith("tbb::") and not x.startswith("d1::") and not x.startswith("r1::")]
                dedup = []
                for x in named:
                    if not dedup or dedup[-1] != x:
                        dedup.append(x)
                alone[" < ".join(dedup[:4])] += 1
            state["samples"] += 1
    except Exception as e:
        state["errors"] = state.get("errors", 0) + 1

def on_exit(event):
    state["running"] = False

def ticker():
    while state["running"]:
        time.sleep(SAMPLE_MS / 1000.0)
        pid = state["pid"]
        if pid and state["running"]:
            try:
                os.kill(pid, signal.SIGINT)
            except OSError:
                break

gdb.execute("set pagination off")
gdb.execute("set confirm off")
gdb.execute("set print thread-events off")
gdb.execute("handle SIGINT stop print nopass")
gdb.events.exited.connect(on_exit)

t = threading.Thread(target=ticker, daemon=True)
gdb.execute("starti")
state["pid"] = gdb.selected_inferior().pid
t.start()
while state["running"]:
    try:
        gdb.execute("continue", to_string=True)
    except gdb.error:
        break
    if not state["running"]:
        break
    sample()

print("SAMPLES %d (every %.0f ms), errors %d" % (state["samples"], SAMPLE_MS, state.get("errors", 0)))
print("-- what else was running:")
for k, v in busy_hist.most_common():
    print("  %5d  %s" % (v, k))
print("-- main thread, innermost function:")
for k, v in leafs.most_common(25):
    print("  %5d  %s" % (v, k))
print("-- main thread while at most 4 other threads were busy:")
for k, v in alone.most_common(30):
    print("  %5d  %s" % (v, k))
print("-- main thread stacks:")
for k, v in stacks.most_common(25):
    print("  %5d  %s" % (v, k))
