"""Reliable access to the JRDU4311 serial console through the ESP32 UART bridge (COM5).

The ESP32 dev board has the usual auto-reset wiring: RTS drives EN and DTR drives
GPIO0. Opening or closing the port can glitch those lines, which resets the ESP32
(its ROM banner then shows up as 0xFF noise at 38400) or, at worst, leaves it in
the flash-download mode where the bridge firmware never runs and the console looks
dead. Characters sent while the bridge restarts are lost.

This helper therefore:
  1. opens the port with DTR and RTS released,
  2. optionally pulses RTS alone (EN low, GPIO0 high) for a clean normal boot,
  3. waits for the bridge firmware to come up and drains the noise,
  4. wakes the shell ("Please press Enter to activate this console") before
     sending the real command.

Usage:
  python console.py "<command>" [seconds]       run one command, print output
  python console.py --reset "<command>" [s]     reset the bridge first
  python console.py --reset                      just reset the bridge
"""
import sys, time
import serial

PORT, BAUD = "COM5", 38400


def open_console(reset=False):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = PORT, BAUD, 0.1
    s.dtr = False
    s.rts = False
    s.open()
    if reset:
        s.dtr = False
        s.rts = True          # EN low, GPIO0 high
        time.sleep(0.15)
        s.rts = False         # release EN: normal flash boot
    time.sleep(1.5)           # bridge firmware start-up
    s.read(65536)             # drop ROM banner noise
    return s


def send(s, text, pace=0.006):
    for ch in text.encode():
        s.write(bytes([ch]))
        time.sleep(pace)


def read_for(s, seconds):
    buf = bytearray()
    end = time.time() + seconds
    while time.time() < end:
        d = s.read(4096)
        if d:
            buf.extend(d)
    return buf


def clean(b):
    return bytes(c if (32 <= c < 127 or c in (9, 10)) else 63 for c in b if c != 13).decode("ascii")


def run(s, cmd, seconds=3.0):
    # Wake the console first; output from the wake-up is discarded.
    send(s, "\r")
    read_for(s, 1.0)
    send(s, cmd + "\r")
    return clean(read_for(s, seconds))


if __name__ == "__main__":
    args = sys.argv[1:]
    reset = bool(args) and args[0] == "--reset"
    if reset:
        args = args[1:]
    con = open_console(reset=reset)
    if args:
        wait = float(args[1]) if len(args) > 1 else 3.0
        sys.stdout.write(run(con, args[0], wait))
    else:
        print("bridge reset done")
    con.close()
