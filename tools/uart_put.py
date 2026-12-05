"""Copy a file to the RMDU over the serial console as gzip+base64.
Usage: uart_put.py <local> <remote>"""
import base64, gzip, hashlib, sys, time, serial

src, dst = sys.argv[1], sys.argv[2]
raw = open(src, "rb").read()
b64 = base64.b64encode(gzip.compress(raw, 9)).decode()
s = serial.Serial(); s.port = "COM5"; s.baudrate = 38400; s.timeout = 0.05
s.dtr = False; s.rts = False; s.open()

def send(t, pace=0.006):
    for ch in t.encode():
        s.write(bytes([ch])); time.sleep(pace)

def drain(t):
    end = time.time() + t; b = bytearray()
    while time.time() < end:
        d = s.read(4096)
        if d: b.extend(d)
    return b

send("\r"); drain(1)
send("stty -echo; rm -f /tmp/x.b64\r"); drain(1)
lines = [b64[i:i + 76] for i in range(0, len(b64), 76)]
print(len(raw), "bytes,", len(lines), "lines", flush=True)
CH = 40
for i in range(0, len(lines), CH):
    blk = "\n".join(lines[i:i + CH])
    send("cat >> /tmp/x.b64 <<'Z'\r", 0.004)
    send(blk.replace("\n", "\r") + "\rZ\r", 0.0003)
    drain(0.3)
    if i % 400 == 0: print(i, flush=True)
drain(1)
dec = "ucode -e \"let fs=require('fs'); fs.writefile('/tmp/x.gz', b64dec(replace(fs.readfile('/tmp/x.b64'), /[^A-Za-z0-9+\\/=]/g, '')))\""
send("stty echo; %s; gunzip -c /tmp/x.gz > %s && chmod +x %s && md5sum %s\r" % (dec, dst, dst, dst))
print(drain(4).decode("ascii", "replace"))
print("local", hashlib.md5(raw).hexdigest())
