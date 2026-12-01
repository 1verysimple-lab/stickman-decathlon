"""Grab screenshots from the Stickman Decathlon board over USB.

Plug the board in (game running), then:

    python tools/screenshot.py              press Enter for each shot, q + Enter to quit
    python tools/screenshot.py --every 2    a shot every 2 s while you play (Ctrl+C to stop)
    python tools/screenshot.py --once       one shot and exit
    python tools/screenshot.py --scale 2    960 x 960 pictures (crisp, pixel-doubled)

Pictures land in screenshots/ next to this repo's README. Needs pyserial only.
"""

import argparse
import datetime
import os
import struct
import sys
import time
import zlib

import serial
from serial.tools import list_ports

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_port():
    for p in list_ports.comports():
        if p.vid == 0x303A and p.pid == 0x1001:
            return p.device
    return None


def open_board(port):
    s = serial.Serial()
    s.port = port
    s.baudrate = 115200
    s.timeout = 0.5
    s.write_timeout = 3
    s.dtr = True      # the USB serial port only talks with DTR up
    s.rts = False     # (RTS would reset the chip)
    s.open()
    return s


def read_line(s, prefix, timeout):
    """Read lines until one starts with prefix (log lines are skipped)."""
    end = time.time() + timeout
    buf = b""
    while time.time() < end:
        buf += s.read(s.in_waiting or 1)
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            line = line.strip(b"\r")
            if line.startswith(prefix):
                return line.decode(errors="replace"), buf
    return None, buf


def grab(s):
    s.reset_input_buffer()
    s.write(b"S")
    head, rest = read_line(s, b"@", 5)
    if not head or not head.startswith("@SHOT"):
        raise RuntimeError(head or "no answer from the board")
    _, w, h, n, crc = head.split()
    w, h, n, crc = int(w), int(h), int(n), int(crc)
    data = bytearray(rest)
    end = time.time() + 15
    while len(data) < n and time.time() < end:
        data += s.read(n - len(data))
    data = bytes(data[:n])
    if len(data) < n or zlib.crc32(data) != crc:
        raise RuntimeError("picture got garbled on the way, try again")
    # unpack the runs: [count][hi][lo] -> RGB
    rgb = bytearray(w * h * 3)
    o = 0
    for i in range(0, n, 3):
        cnt, hi, lo = data[i], data[i + 1], data[i + 2]
        v = (hi << 8) | lo
        r = (v >> 11) & 31
        g = (v >> 5) & 63
        b = v & 31
        px = bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
        rgb[o:o + 3 * cnt] = px * cnt
        o += 3 * cnt
    if o != len(rgb):
        raise RuntimeError("picture has the wrong size, try again")
    return w, h, bytes(rgb)


def write_png(path, w, h, rgb, scale):
    row = w * 3
    raw = bytearray()
    for y in range(h):
        line = rgb[y * row:(y + 1) * row]
        if scale > 1:
            line = b"".join(line[x * 3:x * 3 + 3] * scale for x in range(w))
        for _ in range(scale):
            raw += b"\x00" + line

    def chunk(kind, body):
        c = kind + body
        return struct.pack(">I", len(body)) + c + struct.pack(">I", zlib.crc32(c))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w * scale, h * scale, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def shoot(s, outdir, scale):
    for attempt in range(3):
        try:
            w, h, rgb = grab(s)
            break
        except RuntimeError as e:
            print(f"  ({e})")
    else:
        print("  couldn't get a clean picture")
        return
    name = datetime.datetime.now().strftime("stickman_%Y%m%d_%H%M%S_%f")[:-3] + ".png"
    path = os.path.join(outdir, name)
    write_png(path, w, h, rgb, scale)
    print(f"  saved {os.path.relpath(path, ROOT)}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="COM port (found automatically)")
    ap.add_argument("--every", type=float, help="take a shot every N seconds")
    ap.add_argument("--once", action="store_true", help="one shot and exit")
    ap.add_argument("--scale", type=int, default=1, choices=(1, 2, 3, 4), help="enlarge the picture N times")
    ap.add_argument("--out", default=os.path.join(ROOT, "screenshots"), help="folder for the pictures")
    a = ap.parse_args()

    port = a.port or find_port()
    if not port:
        sys.exit("Board not found. Plug it in with the game running.")
    os.makedirs(a.out, exist_ok=True)
    s = open_board(port)
    s.reset_input_buffer()
    s.write(b"P")
    pong, _ = read_line(s, b"@PONG", 3)
    if not pong:
        sys.exit(f"The board on {port} didn't answer. It needs firmware 1.13.0 or newer.")
    print(f"Connected on {port}: {pong[6:]}")

    try:
        if a.once:
            shoot(s, a.out, a.scale)
        elif a.every:
            print(f"A shot every {a.every:g} s. Ctrl+C to stop.")
            while True:
                shoot(s, a.out, a.scale)
                time.sleep(a.every)
        else:
            print("Press Enter for a screenshot, q + Enter to quit.")
            while input().strip().lower() != "q":
                shoot(s, a.out, a.scale)
    except KeyboardInterrupt:
        pass
    finally:
        s.close()


if __name__ == "__main__":
    main()
