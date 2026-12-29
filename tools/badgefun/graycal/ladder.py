# Per number of lit LEDs: pulse lengths t0..t7 whose light doubles from one to the next.
import cam2 as c, match as m, json, sys
anchors = json.load(open('anchors.json'))          # n -> [strong, t3]
c.open_cam()
out = json.load(open('ladder.json')) if len(sys.argv) > 1 else {}
def its_of(ts, strong):
    v = [(c.S if strong else 0) | t for t in ts]
    return v + [0] * (8 - len(v))
def find(n, strong, ref, k, pred):
    lo, hi = max(4, int(pred * 0.8)), int(pred * 1.25) + 2
    for _ in range(3):
        t, cache = m.match(n, strong, ref, k, lo, hi)
        if t is not None: return t
        lo, hi = max(4, int(lo * 0.7)), int(hi * 1.4)      # widen
    return None
for key, (strong, t3) in anchors.items():
    n = int(key)
    if key in out: continue
    ts = {3: t3}
    for k in (4, 5, 6, 7):                       # one pulse against all the lower ones plus one more t3
        lower = [ts[j] for j in range(k - 1, 2, -1)] + [t3]
        t = find(n, strong, its_of(lower, strong), 1, 2.05 * ts[k - 1])
        ts[k] = int(round(t)) if t else None
        if t is None: break
    down = {}
    for k, cnt in ((2, 2), (1, 4), (0, 8)):       # cnt pulses against one t3
        down[k] = find(n, strong, its_of([t3], strong), cnt, t3 / cnt)
    out[key] = {'strong': strong, 'up': ts, 'down': down}
    print(n, out[key], flush=True)
    json.dump(out, open('ladder.json', 'w'))
