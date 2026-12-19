#!/usr/bin/env python3
"""Резервна копія й відновлення SD-картки T5 через USB-консоль (src/debug_console.cpp: lsr/get/put).

  t5sd.py backup DIR [--with-cache]   — усі файли картки в DIR (кеш .linecache/.textcache — лише з --with-cache)
  t5sd.py restore DIR                 — усе з DIR назад на картку (теки створюються)
Кожен файл звіряється за CRC32 (на платі esp_rom_crc32_le = zlib.crc32).
"""
import os, sys, time, zlib, serial

PORT = "/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_D8:3B:DA:6C:F8:AC-if00"
CACHE = ("/books/.linecache", "/books/.textcache")


def line(s, timeout=10):
    t = time.time()
    while time.time() - t < timeout:
        l = s.readline()
        if l:
            return l.decode(errors="replace").rstrip("\r\n")
    raise TimeoutError("немає відповіді")


def expect(s, prefix, timeout=10):
    t = time.time()
    while time.time() - t < timeout:
        l = line(s, timeout)
        if l.startswith(prefix):
            return l
    raise TimeoutError(prefix)


def listing(s):
    s.reset_input_buffer()
    s.write(b"lsr /\n")
    files, dirs = [], []
    while True:
        l = line(s)
        if l == "END":
            return files, dirs
        if l.startswith("LSR F "):
            _, _, size, path = l.split(" ", 3)
            files.append((path, int(size)))
        elif l.startswith("LSR D "):
            dirs.append(l[6:])


def backup(s, out, with_cache):
    files, dirs = listing(s)
    for d in dirs:
        if with_cache or not d.startswith(CACHE):
            os.makedirs(out + d, exist_ok=True)
    total = 0
    for path, size in files:
        if not with_cache and path.startswith(CACHE):
            continue
        s.reset_input_buffer()
        s.write(f"get {path}\n".encode())
        n = int(expect(s, "GET ").split()[1])
        data = bytearray()
        t = time.time()
        while len(data) < n and time.time() - t < 60:
            data += s.read(n - len(data))
        crc = int(expect(s, "CRC ").split()[1], 16)
        if len(data) != n or zlib.crc32(data) != crc:
            sys.exit(f"ПОМИЛКА {path}: {len(data)}/{n} байт, crc {zlib.crc32(data):08x} ≠ {crc:08x}")
        os.makedirs(os.path.dirname(out + path), exist_ok=True)
        with open(out + path, "wb") as f:
            f.write(data)
        total += n
        print(f"  ✓ {path} ({n})")
    print(f"Збережено {total} байт у {out}")


def restore(s, src):
    total = 0
    for root, _, names in os.walk(src):
        for name in sorted(names):
            local = os.path.join(root, name)
            path = "/" + os.path.relpath(local, src)
            data = open(local, "rb").read()
            s.reset_input_buffer()
            s.write(f"put {len(data)} {path}\n".encode())
            expect(s, "PUTGO")
            for i in range(0, len(data), 4096):
                s.write(data[i:i + 4096])
                expect(s, "K", 15)
            r = expect(s, "PUT ", 15)
            if r.split()[1] != "OK" or int(r.split()[2], 16) != zlib.crc32(data):
                sys.exit(f"ПОМИЛКА {path}: {r}")
            total += len(data)
            print(f"  ✓ {path} ({len(data)})")
    print(f"Відновлено {total} байт")


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] not in ("backup", "restore"):
        sys.exit(__doc__)
    s = serial.Serial(PORT, 115200, timeout=1)
    t0 = time.time()
    if sys.argv[1] == "backup":
        backup(s, sys.argv[2].rstrip("/"), "--with-cache" in sys.argv)
    else:
        restore(s, sys.argv[2].rstrip("/"))
    print(f"за {time.time() - t0:.0f} с")
