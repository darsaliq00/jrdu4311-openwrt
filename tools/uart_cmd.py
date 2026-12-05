"""Send one shell line to the RMDU console (COM5 via ESP32 bridge) and print the reply.
Usage: uart_cmd.py "<cmd>" [seconds]"""
import sys, time, serial

cmd = sys.argv[1]
wait = float(sys.argv[2]) if len(sys.argv) > 2 else 3
s = serial.Serial(); s.port = "COM5"; s.baudrate = 38400; s.timeout = 0.1
s.dtr = False; s.rts = False; s.open()
s.read(65536)
for ch in (cmd + "\r").encode():
    s.write(bytes([ch])); time.sleep(0.006)
buf = bytearray(); end = time.time() + wait
while time.time() < end:
    d = s.read(4096)
    if d: buf.extend(d)
out = bytes(b if (32 <= b < 127 or b in (9, 10)) else 63 for b in buf if b != 13)
sys.stdout.write(out.decode("ascii"))
