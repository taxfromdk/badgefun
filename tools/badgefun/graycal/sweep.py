import cam2 as c, numpy as np, os, struct, time, json, sys
c.open_cam(); c.badge(0, [0] * 8)
def fill(mask, a, b=0):
    for _ in range(2):
        os.write(c._fd, b'gpix' + struct.pack('<HBB', mask, a, b)); time.sleep(0.05)
def rd(mask, a, b=0):
    fill(mask, a, b)
    for _ in range(3): c.frame()
    m = sum(c.frame() for _ in range(5)) / 5
    return float(m[c.PANEL].mean() + m[c.WIDE].mean())
res = {}
for name, mask in (('all rows', 0x7ff), ('one row', 0x020)):
    v = [rd(mask, L) for L in range(256)]
    res[name] = v
    d = np.diff(v)
    print(name, 'reading at 0, 1, 2, 64, 128, 255:', [round(v[i], 2) for i in (0, 1, 2, 64, 128, 255)])
    print('   steps that go down:', [(i + 1, round(float(x), 3)) for i, x in enumerate(d) if x < 0], flush=True)
json.dump(res, open(sys.argv[1], 'w'))
