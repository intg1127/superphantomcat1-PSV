import io, os, struct, subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
M0 = os.path.join(ROOT, "m0")
SDK_BIN = os.path.join(ROOT, "vitasdk", "vitasdk", "bin")
SFO = os.path.join(M0, "param.sfo")

# 1) regenerate a pristine SFO with the stock tool
subprocess.run([os.path.join(SDK_BIN, "vita-mksfoex.exe"), "-s", "TITLE_ID=SLDR00002",
                "SoLoader M0", "param.sfo"], cwd=M0, check=True)

# 2) patch TITLE in place: keep every offset, length and max_len untouched
TITLE = "\u8d85\u7ea7\u5e7b\u5f71\u732b"   # 超级幻影猫
data = bytearray(open(SFO, "rb").read())
magic, version, key_off, data_off, count = struct.unpack_from("<IIIII", data, 0)
assert magic == 0x46535000, "not an SFO"

patched = False
for i in range(count):
    o = 20 + i * 16
    koff, fmt, dlen, dmax, doff = struct.unpack_from("<HHIII", data, o)
    end = data.index(b"\0", key_off + koff)
    key = bytes(data[key_off + koff:end]).decode("utf-8", "replace")
    if key != "TITLE":
        continue
    raw = TITLE.encode("utf-8") + b"\0"
    if len(raw) > dmax:
        raise SystemExit("TITLE does not fit: %d > %d" % (len(raw), dmax))
    start = data_off + doff
    for k in range(dmax):
        data[start + k] = 0
    data[start:start + len(raw)] = raw
    struct.pack_into("<I", data, o + 4, len(raw))     # data_len only
    patched = True
    print("  TITLE patched in place (%d bytes, slot %d)" % (len(raw), dmax))

assert patched, "TITLE entry not found"
open(SFO, "wb").write(bytes(data))

# 3) verify
d = open(SFO, "rb").read()
magic, version, key_off, data_off, count = struct.unpack_from("<IIIII", d, 0)
print("entries:", count, "size:", len(d))
for i in range(count):
    o = 20 + i * 16
    koff, fmt, dlen, dmax, doff = struct.unpack_from("<HHIII", d, o)
    end = d.index(b"\0", key_off + koff)
    key = d[key_off + koff:end].decode("utf-8", "replace")
    if key in ("TITLE", "TITLE_ID", "CATEGORY", "APP_VER", "VERSION"):
        print("  %-10s fmt=0x%04x len=%d max=%d val=%r" %
              (key, fmt, dlen, dmax, d[data_off + doff:data_off + doff + dlen]))
