import cam2 as c, numpy as np
def stat(n, its, every=1):
    r = c.read(n, its, every, frames=5, skip=3)
    return r[0] + r[1]
def pulses(t, k, strong):
    return [(c.S if strong else 0) | t] * k + [0] * (8 - k)
def match(n, strong, ref_its, k, lo, hi, every=1):
    """real-valued t such that k pulses of t give the same reading as ref_its"""
    cache = {}
    def f(t):
        if t not in cache:
            ref = stat(n, ref_its, every)
            cache[t] = stat(n, pulses(t, k, strong), every) - ref
        return cache[t]
    if f(lo) > 0 or f(hi) < 0:
        return None, cache
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if f(mid) < 0: lo = mid
        else: hi = mid
    return lo + (0 - f(lo)) / (f(hi) - f(lo)), cache
