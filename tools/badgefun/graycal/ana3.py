import pickle, numpy as np
from scipy.optimize import minimize
d = pickle.load(open('scale.pkl', 'rb'))
box = (slice(178, 262), slice(180, 412)); k = np.arange(1, 9); YMAX = 200
ser = []
for t in (5, 12, 30):
    Y = np.stack([d[(t, i)][box] for i in k]).reshape(8, -1); D = d[('dark', t)][box].reshape(-1)
    for kk in (8, 4, 2):                                 # pixels unsaturated up to k = kk
        ok = (Y[kk - 1] < YMAX) & (Y[kk - 1] > 60) & ((Y[kk] >= YMAX) if kk < 8 else True)
        if ok.sum() > 200: ser.append((Y[:kk, ok], D[ok], k[:kk]))
print([(s[0].shape) for s in ser])
def g(Y, p):
    q, b, a = p; z = np.clip(Y - b, 0.01, None) / 100
    return z ** q * (1 + a * z)
def cost(p, show=False):
    e = 0
    for Y, D, kk in ser:
        L = g(Y, p) - g(D, p); c = (L * kk[:, None]).sum(0) / (kk ** 2).sum()
        r = (L - kk[:, None] * c) / (kk[-1] * c); e += (r ** 2).mean()
        if show: print('  ', Y.shape[1], np.round(np.median(L / c, 1), 3))
    return e
r = minimize(cost, [1.4, 14, 0.0], method='Nelder-Mead', options={'xatol': 1e-4, 'fatol': 1e-9, 'maxiter': 4000})
print('q b a', np.round(r.x, 4), 'cost', r.fun); cost(r.x, True)
pickle.dump(r.x, open('resp_p.pkl', 'wb'))
