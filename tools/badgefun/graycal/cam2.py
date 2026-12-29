"""Persistent camera + badge control. Readings are means of raw luma over boxes."""
import os, glob, struct, subprocess, time, numpy as np, cv2
DEV = '/dev/video0'
S = 0x8000
def ctl(**kw):
    subprocess.run(['v4l2-ctl', '-d', DEV] + ['--set-ctrl=%s=%s' % kv for kv in kw.items()], check=True)
cap = None
def open_cam(exposure=1250, gamma=100):
    global cap
    cap = cv2.VideoCapture(DEV, cv2.CAP_V4L2)
    cap.set(cv2.CAP_PROP_FOURCC, cv2.VideoWriter_fourcc(*'YUYV'))
    cap.set(cv2.CAP_PROP_FRAME_WIDTH, 640); cap.set(cv2.CAP_PROP_FRAME_HEIGHT, 480)
    cap.set(cv2.CAP_PROP_CONVERT_RGB, 0); cap.set(cv2.CAP_PROP_BUFFERSIZE, 1)
    cap.read()
    ctl(auto_exposure=1); ctl(exposure_dynamic_framerate=0, white_balance_automatic=0, backlight_compensation=0, gamma=gamma)
    ctl(exposure_time_absolute=exposure)
    for _ in range(8): cap.read()
def frame():
    ok, f = cap.read(); assert ok
    return f.reshape(480, 640, 2)[:, :, 0].astype(np.float32)
_fd = None
def badge(n, its, every=1):
    global _fd
    if _fd is None:
        import tty
        _fd = os.open(glob.glob('/dev/ttyACM*')[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(_fd)                      # or the line discipline rewrites bytes 10 and 13
    msg = b'gcal' + bytes([n]) + struct.pack('<8H', *its) + bytes([every])
    for _ in range(2):
        os.write(_fd, msg); time.sleep(0.05)
    try: os.read(_fd, 4096)
    except BlockingIOError: pass
def image(n, its, every=1, frames=6, skip=4):
    badge(n, its, every)
    for _ in range(skip): frame()
    return sum(frame() for _ in range(frames)) / frames
PANEL = (slice(185, 255), slice(190, 402))
WIDE = (slice(150, 360), slice(120, 480))
FAR = (slice(0, 50), slice(0, 640))
def read(n, its, every=1, **kw):
    m = image(n, its, every, **kw)
    return np.array([m[PANEL].mean(), m[WIDE].mean(), m[FAR].mean(), m[PANEL].max()])
