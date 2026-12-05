"""Minimal TFTP client (WRQ, octet, 512-byte blocks). Usage: tftp_put.py <host> <file> <remote_name>"""
import socket, struct, sys

host, path, name = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(path, "rb").read()
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.settimeout(2)
peer = (host, 69)
s.sendto(struct.pack(">H", 2) + name.encode() + b"\0octet\0", peer)

def ack(expect):
    global peer
    for _ in range(8):
        try:
            pkt, addr = s.recvfrom(1024)
        except socket.timeout:
            return False
        op, blk = struct.unpack(">HH", pkt[:4])
        if op == 5: sys.exit("TFTP error: %r" % pkt[4:])
        if op == 4 and blk == expect & 0xFFFF:
            peer = addr; return True
    return False

for t in range(5):
    if ack(0): break
    s.sendto(struct.pack(">H", 2) + name.encode() + b"\0octet\0", (host, 69))
else:
    sys.exit("no ACK for WRQ")
n = (len(data) // 512) + 1
for i in range(1, n + 1):
    chunk = data[(i - 1) * 512:i * 512]
    pkt = struct.pack(">HH", 3, i & 0xFFFF) + chunk
    for t in range(6):
        s.sendto(pkt, peer)
        if ack(i): break
    else:
        sys.exit("timeout at block %d" % i)
print("DONE", len(data), "bytes")
