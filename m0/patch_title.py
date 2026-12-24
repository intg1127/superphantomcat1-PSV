# -*- coding: utf-8 -*-
"""Set param.sfo TITLE / STITLE to 超级幻影猫1."""
import struct, os, io

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
p = os.path.join(ROOT, "m0", "param.sfo")
d = bytearray(open(p, "rb").read())
magic, version, key_off, data_off, count = struct.unpack_from("<IIIII", d, 0)
new = "超级幻影猫1".encode("utf-8") + b"\0"
changed = []
for i in range(count):
    o = 20 + i * 16
    koff, fmt, dlen, dmax, doff = struct.unpack_from("<HHIII", d, o)
    key = d[key_off + koff:d.index(b"\0", key_off + koff)].decode()
    if key in ("TITLE", "STITLE"):
        assert len(new) <= dmax, (key, dmax)
        d[data_off + doff:data_off + doff + dmax] = new + b"\0" * (dmax - len(new))
        struct.pack_into("<I", d, o + 4, len(new))
        changed.append(key)
open(p, "wb").write(d)
print("changed:", changed)

# verify
d = open(p, "rb").read()
_, _, ko, do, cnt = struct.unpack_from("<IIIII", d, 0)
vals = {}
for i in range(cnt):
    o = 20 + i * 16
    koff, fmt, dlen, dmax, doff = struct.unpack_from("<HHIII", d, o)
    key = d[ko + koff:d.index(b"\0", ko + koff)].decode()
    vals[key] = d[do + doff:do + doff + dlen].rstrip(b"\0").decode("utf-8", "replace")
print("TITLE=", vals.get("TITLE"), "STITLE=", vals.get("STITLE"))
