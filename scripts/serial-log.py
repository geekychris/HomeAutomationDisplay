#!/usr/bin/env python3
"""Capture a display's serial log for a while, without the interactive monitor.

    scripts/serial-log.py PORT [-s SECONDS] [--reset] [--grep REGEX] [-o FILE]

    scripts/serial-log.py /dev/cu.wchusbserial10 -s 25 --reset
        restart the board, then 25 s of its boot log
    scripts/serial-log.py /dev/cu.usbserial-110 -s 60 --grep 'touch|screen|E \\('
        a minute of what it is doing now, only the matching lines

Opening the port leaves DTR and RTS alone, so a running board is not
restarted unless you ask. --reset restarts it through esptool (a bare RTS
pulse did not restart the 7" CrowPanel's CH340 reliably).
Every line is printed with a "+12.3s" offset from the start of the capture;
-o keeps the raw log too. Needs pyserial: ESP-IDF's python has it
($HOME/.espressif/python_env/idf5.4_py3.11_env/bin/python).
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("needs pyserial: run it with ESP-IDF's python, or pip install pyserial")


def esptool_reset(port: str) -> None:
    # chip_id connects through the bootloader and hard-resets on the way out.
    subprocess.run([sys.executable, "-m", "esptool", "-p", port, "-b", "115200", "chip_id"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("port")
    p.add_argument("-s", "--seconds", type=float, default=20)
    p.add_argument("--reset", action="store_true", help="restart the board first")
    p.add_argument("--grep", help="only lines matching this regular expression")
    p.add_argument("-o", "--out", help="also write the raw log here")
    p.add_argument("-b", "--baud", type=int, default=115200)
    a = p.parse_args()

    if a.reset:
        esptool_reset(a.port)

    s = serial.Serial()
    s.port, s.baudrate, s.timeout = a.port, a.baud, 0.2
    s.dtr = s.rts = False
    s.open()
    pat = re.compile(a.grep) if a.grep else None
    raw = bytearray()
    t0 = time.time()
    pending = b""
    while time.time() - t0 < a.seconds:
        chunk = s.read(4096)
        if not chunk:
            continue
        raw += chunk
        pending += chunk
        *lines, pending = pending.split(b"\n")
        for line in lines:
            text = line.decode(errors="replace").rstrip("\r")
            if pat and not pat.search(text):
                continue
            print(f"+{time.time() - t0:5.1f}s {text}", flush=True)
    if a.out:
        with open(a.out, "wb") as f:
            f.write(raw)
    return 0


if __name__ == "__main__":
    sys.exit(main())
