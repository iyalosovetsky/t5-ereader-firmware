#!/usr/bin/env python3
"""USB debug console of the T5 reader (src/debug_console.cpp).
  t5ctl.py shot out.png          — screenshot of the portrait framebuffer
  t5ctl.py tap X Y | hold X Y [MS] | btn [N] | boot [N] | state
  t5ctl.py log [SECONDS]         — print serial output
Several commands: t5ctl.py tap 270 480 -- sleep 2 -- shot a.png"""
import sys, time, serial
from PIL import Image

PORT = "/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_D8:3B:DA:6C:F8:AC-if00"

def open_port():
    s = serial.Serial(None, 115200, timeout=2)
    s.port = PORT
    s.dtr = True; s.rts = False           # RTS=1 при DTR=0 — це скидання USB-JTAG; задаємо до open()
    s.open()
    time.sleep(0.1); s.reset_input_buffer()
    return s

def send(s, line):
    s.write((line + "\n").encode()); s.flush()

def wait_line(s, prefix, timeout=15):
    end = time.time() + timeout
    while time.time() < end:
        l = s.readline().decode("utf-8", "replace").strip()
        if l.startswith(prefix): return l
        if l: print("  ·", l, file=sys.stderr)
    raise TimeoutError(prefix)

def shot(s, path):
    send(s, "shot")
    _, w, h, n = wait_line(s, "SHOT").split()
    w, h, n = int(w), int(h), int(n)
    buf = b""
    end = time.time() + 20
    while len(buf) < n and time.time() < end: buf += s.read(n - len(buf))
    if len(buf) < n: raise TimeoutError(f"shot: {len(buf)}/{n}")
    px = bytearray(w * h)
    for i, b in enumerate(buf):
        px[2 * i] = (b >> 4) * 17; px[2 * i + 1] = (b & 15) * 17
    Image.frombytes("L", (w, h), bytes(px)).save(path)
    print(path)

def run(s, args):
    c = args[0]
    if c == "shot": shot(s, args[1] if len(args) > 1 else "shot.png")
    elif c == "sleep": time.sleep(float(args[1]))
    elif c == "log":
        end = time.time() + float(args[1] if len(args) > 1 else 5)
        while time.time() < end:
            l = s.readline().decode("utf-8", "replace").rstrip()
            if l: print(l)
    elif c in ("tap", "hold", "btn", "boot"): send(s, " ".join(args)); wait_line(s, "OK")
    elif c == "page":
        send(s, "page"); print(wait_line(s, "PAGE"))
        while True:
            l = s.readline().decode("utf-8", "replace").rstrip("\r\n")
            if l == "END": break
            if l.startswith("|"): print(l)
    elif c == "state": send(s, "state"); print(wait_line(s, "STATE"))
    elif c == "zipcrc": send(s, f"zipcrc {args[1]} {args[2]}"); print(wait_line(s, "ZIPCRC", 120))
    elif c == "wtest": send(s, "wtest"); print(wait_line(s, "WTEST", 120))
    elif c == "strip":
        send(s, f"strip {args[1]} {args[2]} {args[3]}"); h = wait_line(s, "STRIP", 120); print(h)
        n = int(h.split("n=")[1].split()[0]); data = s.read(n); sys.stdout.write(data.decode("utf-8", "replace") + "\n")
    elif c == "rm": send(s, "rm " + " ".join(args[1:])); print(wait_line(s, "RM"))
    elif c == "resets":
        send(s, "resets")
        while (l := wait_line(s, "")) != "END":
            if l.startswith("RESETS"): print(l)
    elif c == "jump": send(s, "jump " + " ".join(args[1:])); print(wait_line(s, "JUMP", 120))
    elif c == "open": send(s, "open " + " ".join(args[1:])); print(wait_line(s, "OPEN", 180))
    elif c == "gpio0": send(s, "gpio0"); print(wait_line(s, "GPIO0"))
    elif c == "epd": send(s, "epd"); print(wait_line(s, "EPD"))
    elif c == "heap": send(s, "heap"); print(wait_line(s, "HEAP"))
    elif c == "crc": send(s, "crc " + " ".join(args[1:])); print(wait_line(s, "CRC", 120))
    elif c == "head":
        send(s, f"head {args[1]} {args[2] if len(args) > 2 else 0} {args[3] if len(args) > 3 else 2000}")
        n = int(wait_line(s, "HEAD").split()[1]); data = b""
        while len(data) < n: data += s.read(n - len(data))
        sys.stdout.write(data.decode("utf-8", "replace") + "\n")
    elif c == "ls":
        send(s, "ls " + args[1])
        while (l := wait_line(s, "")) != "END":
            if l.startswith("LS"): print(l)
    elif c == "usb": send(s, "usb"); print(wait_line(s, "USB"))
    else: sys.exit(__doc__)

if __name__ == "__main__":
    if len(sys.argv) < 2: sys.exit(__doc__)
    s = open_port()
    cmd = []
    for a in sys.argv[1:] + ["--"]:
        if a == "--":
            if cmd: run(s, cmd)
            cmd = []
        else: cmd.append(a)
