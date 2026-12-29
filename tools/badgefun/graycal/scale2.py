import cam2 as c, numpy as np, pickle, json
p = pickle.load(open('resp_p.pkl', 'rb'))
def g(Y):
    q, b, a = p; z = np.clip(np.asarray(Y, np.float64) - b, 0.01, None) / (200 - b)
    return z ** q * (1 + a * z * (200 - b) / 100)
box = (slice(178, 262), slice(180, 412))
c.open_cam()
def light(n, strong, t=6):
    for k in (2, 1):
        D = c.image(0, [0] * 8, frames=5, skip=3)[box]
        Y = c.image(n, [(c.S if strong else 0) | t] * k + [0] * (8 - k), frames=5, skip=3)[box]
        if Y.max() < 200: break
    return float((g(Y) - g(D)).sum() / (n * k)), k, float(Y.max())
out = {}
for n in list(range(1, 23)) + [22, 1]:
    r = light(n, n > 5); out.setdefault(n, []).append(r[0])
    alt = light(n, n <= 5) if 2 <= n <= 10 else None
    print(n, 'light %.4g (k=%d, max %.0f)' % r, 'other drive: %.4g (k=%d, max %.0f)' % alt if alt else '', flush=True)
    if alt: out[-n] = [alt[0]]
json.dump(out, open('scale2.json', 'w'))
