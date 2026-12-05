"""Wait for power-on, press Enter at the boot-stop pause (normal flash boot),
log the console, then ping OpenWrt. Log: flashboot_log.txt."""
import os, subprocess, sys, time, serial

LOG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "flashboot_log.txt")
s = serial.Serial(); s.port = "COM5"; s.baudrate = 38400; s.timeout = 0.1
s.dtr = False; s.rts = False; s.open()
buf = bytearray(); log = open(LOG, "wb")
def pump(t):
    end = time.time() + t
    while time.time() < end:
        d = s.read(4096)
        if d: buf.extend(d); log.write(d); log.flush()
print("waiting for power-on...", flush=True)
end = time.time() + 900
while b"is_boot_stop = 0x00000001" not in buf and time.time() < end: pump(0.2)
if b"is_boot_stop" not in buf: sys.exit("NO_BOOTSTOP")
pump(1.5); s.write(b"\r"); print("ENTER", flush=True)
pump(120)
txt = bytes(b for b in buf if 32 <= b < 127 or b == 10).decode()
for l in txt.splitlines():
    if "bootbank" in l or "Linux version" in l or "rtl8370" in l.lower():
        print(l[:160])
print(subprocess.run(["ping", "-n", "3", "192.168.33.10"], capture_output=True, text=True).stdout)
