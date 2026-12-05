"""Reboot the RMDU into the <RealTek> bootloader prompt and run commands there.
Usage: bl.py [--noreboot] "<cmd>" ["<cmd>" ...]   (each waits for the prompt)"""
import sys, time, serial

args = sys.argv[1:]
reboot = True
if args and args[0] == "--noreboot":
    reboot = False; args = args[1:]
s = serial.Serial(); s.port = "COM5"; s.baudrate = 38400; s.timeout = 0.1
s.dtr = False; s.rts = False; s.open()
buf = bytearray()

def pump(t):
    end = time.time() + t
    while time.time() < end:
        d = s.read(4096)
        if d: buf.extend(d)

def wait_for(tok, t):
    end = time.time() + t
    while time.time() < end:
        if tok in buf: return True
        pump(0.2)
    return tok in buf

def send(t):
    for ch in t.encode(): s.write(bytes([ch])); time.sleep(0.006)

def show():
    sys.stdout.write(bytes(b if (32 <= b < 127 or b in (9, 10)) else 63 for b in buf if b != 13).decode())
    sys.stdout.flush()

if reboot:
    send("\rreboot\r")
    if not wait_for(b"is_boot_stop = 0x00000001", 300): show(); sys.exit("NO_BOOTSTOP")
    pump(1.5); del buf[:]
    send("\x1b")
    if not wait_for(b"<RealTek>", 30): show(); sys.exit("NO_PROMPT")
    pump(1)
show(); del buf[:]
for c in args:
    send(c + "\r")
    wait_for(b"<RealTek>", 20); pump(0.5)
    show(); del buf[:]
