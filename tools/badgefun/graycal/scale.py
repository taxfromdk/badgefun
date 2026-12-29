# Camera response (per pixel, from 1..8 identical pulses) and light per LED against n.
import cam2 as c, numpy as np, pickle
c.open_cam()
S = c.S
def img(n, its): return c.image(n, its, frames=6, skip=3)
d = {}
for t in (5, 12, 30):
    d[('dark', t)] = img(0, [0] * 8)
    for k in range(1, 9):
        d[(t, k)] = img(22, [S | t] * k + [0] * (8 - k))
    print('series', t, flush=True)
for n in (1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 19, 22):
    s = S if n > 5 else 0
    d[('darkn', n)] = img(0, [0] * 8)
    for t, k in ((6, 8), (20, 4), (50, 2)):
        d[('n', n, t)] = img(n, [s | t] * k + [0] * (8 - k))
    # both drive modes around the switch
    if 3 <= n <= 8:
        d[('alt', n, 20)] = img(n, [(S - s) | 20] * 4 + [0] * 4)
    print('n', n, flush=True)
pickle.dump(d, open('scale.pkl', 'wb'))
