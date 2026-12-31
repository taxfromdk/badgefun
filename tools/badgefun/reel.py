#!/usr/bin/env python3
"""Make the badge's reel play only some of its scenes, without flashing.

    reel.py picture swarm      only these two, in this order
    reel.py                    all of them again

Takes effect at the next change of scene. Forgotten when the badge restarts.
"""
import glob
import os
import sys
import tty

NAMES = ["fluid", "picture", "rocket", "life", "teapot", "swarm", "gasket", "mandel", "ship", "link", "white", "black"]


def main():
    try:
        picks = bytes(NAMES.index(a.lower()) for a in sys.argv[1:])
    except ValueError:
        sys.exit("names: " + " ".join(NAMES))
    fd = os.open(glob.glob("/dev/ttyACM*")[0], os.O_RDWR | os.O_NOCTTY)
    tty.setraw(fd)
    os.write(fd, b"reel" + picks)
    os.close(fd)
    print("reel:", " ".join(sys.argv[1:]) or "all")


if __name__ == "__main__":
    main()
