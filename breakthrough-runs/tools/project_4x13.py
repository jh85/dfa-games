#!/usr/bin/env python3
"""project_4x13.py : compares the 4x13 solve so far with the finished 4x12
solve and projects its total size and time.
Sizes: states(ply) of 4x13 are predicted from its forward position counts
and 4x12's positions-per-state ratio at the same offset from the peak ply,
scaled by a factor fitted on the plies 4x13 has finished.
Time: seconds per million result states, 4x13 so far vs 4x12."""
import glob, re, subprocess, sys
R = '/data1/bt-work/runs/'
def pos(board):
    d = {}
    for f in sorted(glob.glob(R + 's_%s/fwd_breakthrough_%s_s.log*' % (board, board))):
        for l in open(f, 'rb'):
            m = re.match(rb'^([0-9.e+]+) positions after (\d+) ply', l)
            if m: d[int(m.group(2))] = float(m.group(1))
    return d
def pt(board):
    logs = sorted(glob.glob(R + 's_%s/bwd_breakthrough_%s_s.log*' % (board, board)), key=lambda f: (not f.endswith('.log'), f))[::-1]
    logs = [f for f in logs if not f.endswith('.before_rerun') or board != '4x12']
    out = subprocess.run(['/data1/bt-work/tools/plytimes.py'] + logs, capture_output=True, text=True).stdout
    d = {}
    for l in out.splitlines():
        p, w, lo, tw, tl = map(int, l.split())
        if w and lo: d[p] = (w + lo, max(tw, 0) + max(tl, 0))
    return d
P12, P13, T12, T13 = pos('4x12'), pos('4x13'), pt('4x12'), pt('4x13')
pk12 = max(T12, key=lambda p: T12[p][0])
tot12 = sum(v[0] for v in T12.values()); time12 = sum(v[1] for v in T12.values())
done = sorted(T13)
print('4x13 done: plies %d..%d, %.3e states, %.2f h of building' % (done[-1], done[0], sum(v[0] for v in T13.values()), sum(v[1] for v in T13.values()) / 3600))
best = None
for pk13 in range(pk12 + 2, pk12 + 12):
    sh = pk13 - pk12
    pred = {p: P13[p] / (P12[p - sh] / T12[p - sh][0]) for p in P13 if p - sh in T12 and P12.get(p - sh)}
    # fit the scale on the 12 most recent finished plies with sizeable sets
    fit = [p for p in done if p in pred and T13[p][0] > 1e5][:12]
    if not fit: continue
    import math
    lr = [math.log(T13[p][0] / pred[p]) for p in fit]
    k = math.exp(sum(lr) / len(lr)); spread = max(lr) - min(lr)
    total = sum(T13[p][0] if p in T13 else pred.get(p, 0) * k for p in P13)
    peak = max(pred.values()) * k
    print('  assumed peak ply %d: fitted scale %.2f (spread %.2f over plies %d..%d) -> peak %.2e, total %.2e states (%.2f x 4x12)' % (pk13, k, spread, fit[-1], fit[0], peak, total, total / tot12))
# schedule under the best-fitting peak ply (smallest spread), at the recent rate
import datetime
bestfit = None
for pk13 in range(pk12 + 2, pk12 + 12):
    sh = pk13 - pk12
    pred = {p: P13[p] / (P12[p - sh] / T12[p - sh][0]) for p in P13 if p - sh in T12 and P12.get(p - sh)}
    fit = [p for p in done if p in pred and T13[p][0] > 1e5][:12]
    lr = [math.log(T13[p][0] / pred[p]) for p in fit]
    k = math.exp(sum(lr) / len(lr)); spread = max(lr) - min(lr)
    if bestfit is None or spread < bestfit[0]: bestfit = (spread, pk13, k, pred)
_, pk13, k, pred = bestfit
recent = [p for p in done if T13[p][0] > 1e8][:8]
rate = sum(T13[p][1] for p in recent) / sum(T13[p][0] for p in recent) * 1e6 if recent else 1.16
print('schedule for peak ply %d at the recent rate of %.2f s per million states (plies %s):' % (pk13, rate, ('%d..%d' % (recent[-1], recent[0])) if recent else '-'))
now = datetime.datetime.now(); t = 0.0
for p in range(done[0] - 1, -1, -1):
    s = pred.get(p, 0) * k; t += s * rate / 1e6
    if p % 6 == 0 or p == pk13:
        print('  ply %3d: %.2e states, done after %5.1f more days (%s)' % (p, s, t / 86400, (now + datetime.timedelta(seconds=t)).strftime('%m-%d %H:%M')))
print('4x12: total %.3e states, %.1f h, %.2f s per million states' % (tot12, time12 / 3600, time12 / tot12 * 1e6))
import math
print('seconds per million states by set size (4x12 | 4x13 so far):')
def buckets(T):
    b = {}
    for p, (s, t) in T.items():
        k = int(math.log10(s) * 2) / 2; x = b.setdefault(k, [0, 0, 0]); x[0] += 1; x[1] += s; x[2] += t
    return b
b12, b13 = buckets(T12), buckets(T13)
for k in sorted(b13):
    if k >= 6.5 and k in b12:
        print('  1e%.1f: %.2f (%d plies) | %.2f (%d plies)' % (k, b12[k][2] / b12[k][1] * 1e6, b12[k][0], b13[k][2] / b13[k][1] * 1e6, b13[k][0]))
