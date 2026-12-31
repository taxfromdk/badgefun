#!/usr/bin/env python3
"""Show in a web browser what the badge's panel shows, and how it is doing.

    viewer.py                    then open http://localhost:9000, or from another
                                 machine on the network http://<this one>:9000
    viewer.py --host 127.0.0.1   to keep it to this machine

The badge sends its frames and, once a second, its own figures over USB
(see frame_out() in src/life.c). This program reads them from the serial
port and passes them on to every browser that has the page open, over a
WebSocket (on the port after the page's). The page decides how much the
badge sends: nothing, every frame, or every N-th. With no page open the
badge is told to send nothing.

The port may come and go (flashing, unplugging): it is found again.
The page carries a version (when it or this program was last changed) and
loads itself again when there is a newer one; this program starts itself
again when its own file has been changed.
Needs the Python package "websockets".
"""
import argparse
import asyncio
import glob
import json
import os
import re
import socket
import sys
import termios
import time
import tty

import websockets

import reel

MAGIC = b"\xa5\x5aFR"             # a frame as the pages get it: 8 bytes of head, then the planes
PACKED = b"\xa5\x5aFZ"            # a frame as the badge sends it: 12 bytes of head, then the planes packed
HEAD = 12                         # mark, number (2), fade, scene, when it was shown in ms (4)
PLANES = 8 * 44 * 2
FRAME = 8 + PLANES + 4            # to the pages: mark, number, fade, scene; the planes; when


def unpack(buf, at):
    """The planes of a packed frame whose packed bytes begin at buf[at]: (planes, where they end),
    or None if not all of it is there yet.

    Packed are first the low bytes of the 352 columns, then the high bytes, as runs: a byte c below
    128 is followed by c + 1 bytes as they are, one from 128 by one byte to be taken c - 125 times."""
    out = bytearray()
    while len(out) < PLANES:
        if at + 1 >= len(buf):
            return None
        c = buf[at]
        if c < 128:
            if at + 2 + c > len(buf):
                return None
            out += buf[at + 1:at + 2 + c]
            at += 2 + c
        else:
            out += bytes([buf[at + 1]]) * (c - 125)
            at += 2
    if len(out) != PLANES:
        return bytes(PLANES), at        # spoilt: a dark frame, and on
    planes = bytearray(PLANES)
    planes[0::2] = out[:PLANES // 2]
    planes[1::2] = out[PLANES // 2:]
    return bytes(planes), at
PAGE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "viewer.html")
SELF = os.path.abspath(__file__)
WATCHED = [SELF, reel.__file__]             # when one of these changes, this program starts itself again
STARTED = [os.path.getmtime(f) for f in WATCHED]


def version():
    """Of the page and this program together: when the newer of the two was last changed.
    A page that finds itself older than this loads itself again."""
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(max(os.path.getmtime(f) for f in [PAGE] + WATCHED)))


class Badge:
    def __init__(self, port):
        self.want_port = port
        self.fd = None
        self.port = None
        self.buf = bytearray()
        self.clients = set()
        self.every = 1                      # what the pages have asked for
        self.told = None                    # what the badge says it is doing
        self.bytes = self.frames = self.resyncs = self.packed = 0

    # ---- the serial port ----
    def open(self):
        ports = [self.want_port] if self.want_port else sorted(glob.glob("/dev/ttyACM*"))
        for p in ports:
            try:
                fd = os.open(p, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
                tty.setraw(fd)
                termios.tcflush(fd, termios.TCIFLUSH)
            except OSError:
                continue
            self.fd, self.port = fd, p
            self.buf.clear()
            self.told = None
            asyncio.get_running_loop().add_reader(fd, self.readable)
            return

    def close(self):
        if self.fd is not None:
            asyncio.get_running_loop().remove_reader(self.fd)
            try:
                os.close(self.fd)
            except OSError:
                pass
        self.fd = self.port = None

    def write(self, data):
        if self.fd is None:
            return
        try:
            os.write(self.fd, data)
        except BlockingIOError:
            pass
        except OSError:
            self.close()

    def active(self):
        return self.every if self.clients else 0

    def tell(self):
        self.write(b"strm" + bytes([self.active()]))

    def readable(self):
        try:
            data = os.read(self.fd, 65536)
        except BlockingIOError:
            return
        except OSError:
            data = b""
        if not data:                        # unplugged, or restarting
            self.close()
            return
        self.bytes += len(data)
        self.buf += data
        self.parse()

    # ---- what comes from the badge: frames in between lines of text ----
    def parse(self):
        buf = self.buf
        while buf:
            at = buf.find(PACKED)
            if at == 0:
                done = unpack(buf, HEAD) if len(buf) >= HEAD else None
                end = done[1] if done else len(buf)
                # a frame cut short by the badge shows as a new one beginning inside it
                inside = buf.find(PACKED, 4, end)
                if inside > 0 and self.plausible(inside):
                    self.resyncs += 1
                    del buf[:inside]
                    continue
                if not done:
                    return
                self.frames += 1
                self.packed += end
                self.send(MAGIC + bytes(buf[4:8]) + done[0] + bytes(buf[8:12]))
                del buf[:end]
                continue
            text = buf[:at] if at > 0 else buf
            if at < 0:
                end = text.rfind(b"\n")
                if end < 0:
                    if len(buf) > 4096:     # neither a line nor a frame: rubbish
                        self.resyncs += 1
                        buf.clear()
                    return
                text = buf[:end + 1]
            for line in bytes(text).splitlines():
                self.line(line.decode("ascii", "replace").strip())
            del buf[:len(text)]

    def plausible(self, at):
        """Is what begins at `at` a frame head, not picture bytes that happen to look like one?"""
        head = self.buf[at:at + 8]
        return len(head) == 8 and (head[7] == 255 or head[7] < 32)

    def line(self, line):
        if not line.startswith("stat "):
            return
        stat = {"type": "stat"}
        for key, value in re.findall(r"(\w+)=(\S+)", line):
            stat[key] = int(value) if key != "v" and re.fullmatch(r"-?\d+", value) else value
        scene = stat.get("scene", -1)
        stat["name"] = reel.NAMES[scene] if 0 <= scene < len(reel.NAMES) else ""
        self.told = stat.get("every")
        self.send(json.dumps(stat))

    # ---- the pages ----
    def send(self, message):
        for ws in list(self.clients):
            # a page that cannot keep up misses frames; it does not hold the others back
            if isinstance(message, bytes) and ws.transport.get_write_buffer_size() > 200000:
                continue
            asyncio.ensure_future(self.send_one(ws, message))

    async def send_one(self, ws, message):
        try:
            await ws.send(message)
        except websockets.ConnectionClosed:
            pass

    async def page(self, ws, path=None):
        self.clients.add(ws)
        self.tell()
        try:
            async for message in ws:
                try:
                    every = int(json.loads(message)["every"])
                except (ValueError, KeyError, TypeError):
                    continue
                self.every = max(0, min(255, every))
                self.tell()
        except websockets.ConnectionClosed:
            pass
        finally:
            self.clients.discard(ws)
            self.tell()

    async def tick(self):
        """Once a second: find the badge, keep it doing what was asked, tell the pages about the link."""
        last = time.monotonic()
        while True:
            await asyncio.sleep(1)
            try:
                changed = [os.path.getmtime(f) for f in WATCHED] != STARTED
            except OSError:                 # a file is being replaced just now (git, an editor): look again
                changed = False
            if changed:                     # this program has been changed: start as the new one
                self.close()
                os.execv(sys.executable, [sys.executable, SELF] + sys.argv[1:])
            if self.fd is None:
                self.open()
            elif self.told is not None and self.told != self.active():
                self.tell()                 # it restarted, or gave up sending
            now = time.monotonic()
            span, last = now - last, now
            self.send(json.dumps({
                "type": "link", "port": self.port or "", "want": self.every,
                "bytes": round(self.bytes / span), "frames": round(self.frames / span, 1),
                "packed": round(self.packed / self.frames) if self.frames else 0, "plain": HEAD + PLANES,
                "resyncs": self.resyncs, "pages": len(self.clients), "page": version()}))
            self.bytes = self.frames = self.packed = 0


async def serve_page(reader, writer):
    """The one page there is, to whoever asks for anything."""
    try:
        await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), 5)
        with open(PAGE, "rb") as f:
            body = f.read().replace(b"{{VERSION}}", version().encode())
        writer.write(b"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                     b"Cache-Control: no-store\r\nConnection: close\r\nContent-Length: "
                     + str(len(body)).encode() + b"\r\n\r\n" + body)
        await writer.drain()
    except (asyncio.TimeoutError, asyncio.IncompleteReadError, asyncio.LimitOverrunError, OSError):
        pass
    finally:
        writer.close()


async def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--host", default="0.0.0.0", help="address to listen on (default: all interfaces)")
    ap.add_argument("--http", type=int, default=9000, help="port of the page; the WebSocket is on the next one")
    ap.add_argument("--port", help="serial port of the badge (default: the first /dev/ttyACM*)")
    a = ap.parse_args()
    badge = Badge(a.port)
    badge.open()
    await asyncio.start_server(serve_page, a.host, a.http)
    async with websockets.serve(badge.page, a.host, a.http + 1, max_size=4096):
        names = ["localhost"] if a.host in ("127.0.0.1", "0.0.0.0") else [a.host]
        if a.host == "0.0.0.0":
            try:                            # this machine's address on the network: no packet is sent
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                    s.connect(("192.0.2.1", 9))
                    names.append(s.getsockname()[0])
            except OSError:
                pass
        print("   ".join(f"http://{n}:{a.http}" for n in names)
              + f"   (badge: {badge.port or 'not found yet'})", flush=True)
        await badge.tick()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
