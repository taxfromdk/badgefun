import json, os, numpy as np
lad = json.load(open('ladder.json')); fit = json.load(open('scale_fit.json'))
t3r = {int(k): v for k, v in fit['t3'].items()}
meas = {}
for key, e in lad.items():
    n = int(key); t3 = e['up']['3']
    if any(e['up'].get(str(k)) is None for k in (4, 5, 6, 7)): continue
    meas[n] = [(e['down'][str(k)] or 0) / t3 for k in (0, 1, 2)] + [1.0] + [e['up'][str(k)] / t3 for k in (4, 5, 6, 7)]
print({n: np.round(v, 3) for n, v in meas.items()})
rows = []
for n in range(1, 23):
    strong = n > 5
    pts = sorted(m for m in meas if (m > 5) == strong)
    r = [np.interp(n, pts, [meas[m][k] for m in pts]) for k in range(8)]
    t3 = int(round(t3r[n]))
    t = [0] * 8
    t[3] = t3
    for k in (4, 5, 6, 7): t[k] = int(round(r[k] * t3))
    t[2] = int(r[2] * t3 + 0.3)
    t[1] = max(5, int((r[1] if r[1] else 0.21) * t3 + 0.3))
    t[0] = max(4, int((r[0] if r[0] else 0.10) * t3 + 0.3))
    if t[1] <= t[0]: t[1] = t[0] + 1
    rows.append((strong, t))
out = ['/* On-times of the eight brightness periods for 1..22 LEDs lit together in a',
       ' * double column: passes of 1/15 us, bit 15 = strong drive. Measured with a',
       ' * camera on one FOSSASIA 11x44 badge; made by tools/badgefun/graycal/gen.py. */',
       'static const uint16_t gray_cal_it[LED_ROWS * 2][8] = {']
for n, (s, t) in enumerate(rows, 1):
    out.append('\t{ ' + ', '.join(('0x8000 | %3d' if s else '         %3d') % v for v in t) + ' },   /* %2d */' % n)
out.append('};')
open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../src/gray_cal.h'), 'w').write('\n'.join(out) + '\n')
print('\n'.join(out))
