# -*- coding: utf-8 -*-
"""Build fasttex.pack: LZ4-compressed, premultiplied RGBA8888 copies of every
PNG in E:\\data\\supercat\\assets.  Read by main.c (ft_try) to skip the slow
libpng decode + FAT per-file open on the Vita.

Pack layout (little endian):
  header 64 bytes:
    char magic[8] = "SCFTEX01"
    u32 version, count, index_off, index_size, names_off, names_size, data_off
    u32 pad[...]
  index: count * 32 bytes:
    u32 name_off, name_len, data_off, comp_size, raw_size, width, height, reserved
  names: NUL-terminated relative paths ("res/x.png")
  data: 16-byte aligned lz4 blocks (no frame, no size prefix)
"""
import os, sys, struct, time
sys.stdout.reconfigure(encoding='utf-8')
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'pylib'))
import numpy as np
from PIL import Image
import lz4.block

ASSETS = r'E:\data\supercat\assets'
OUT = r'E:\data\supercat\fasttex.pack'
OUT2 = r'G:\下载\supercat-remake\fasttex.pack'


def premultiply(rgba: bytes, w: int, h: int) -> bytes:
    a = np.frombuffer(rgba, dtype=np.uint8).reshape(h, w, 4).astype(np.uint32)
    alpha = a[:, :, 3:4] + 1
    a[:, :, :3] = (a[:, :, :3] * alpha) >> 8
    return a.astype(np.uint8).tobytes()


def main():
    entries = []
    t0 = time.time()
    for root, dirs, files in os.walk(ASSETS):
        for fn in files:
            if not fn.lower().endswith('.png'):
                continue
            fp = os.path.join(root, fn)
            rel = os.path.relpath(fp, ASSETS).replace('\\', '/')
            try:
                with Image.open(fp) as im:
                    im2 = im.convert('RGBA')
                    w, h = im2.size
                    raw = im2.tobytes()
            except Exception as e:
                print('SKIP (decode fail)', rel, e)
                continue
            pre = premultiply(raw, w, h)
            comp = lz4.block.compress(pre, store_size=False)
            entries.append((rel, w, h, comp))
            if len(entries) % 100 == 0:
                print('..', len(entries), 'elapsed %.1fs' % (time.time() - t0), flush=True)
    entries.sort(key=lambda x: x[0])
    count = len(entries)
    print('total', count, 'decode+compress %.1fs' % (time.time() - t0))
    names = bytearray()
    idx = bytearray()
    data = bytearray()
    index_off = 64
    index_size = count * 32
    names_off = index_off + index_size
    for rel, w, h, comp in entries:
        name_off = len(names)
        nb = rel.encode('utf-8')
        names += nb + b'\0'
        # pad data to 16 bytes
        while len(data) % 16:
            data += b'\0'
        data_off = names_off + len(names)  # will be fixed below? names size not final yet
        idx += struct.pack('<IIIIIIII', name_off, len(nb), len(data), len(comp),
                           w * h * 4, w, h, 0)
        data += comp
    names_size = len(names)
    pad = (-(names_off + names_size)) % 16
    names += b'\0' * pad
    names_size += pad
    # recompute data offsets now that names_size is known (we stored relative data offsets)
    idx2 = bytearray()
    for i, (rel, w, h, comp) in enumerate(entries):
        name_off, name_len, rel_data_off, comp_size, raw_size, ww, hh, _ = struct.unpack_from('<IIIIIIII', idx, i * 32)
        abs_off = names_off + names_size + rel_data_off
        idx2 += struct.pack('<IIIIIIII', name_off, name_len, abs_off, comp_size, raw_size, ww, hh, 0)
    data_off = names_off + names_size
    hdr = struct.pack('<8sIIIIIII', b'SCFTEX01', 1, count, index_off, index_size,
                      names_off, names_size, data_off)
    hdr += b'\0' * (64 - len(hdr))
    with open(OUT, 'wb') as f:
        f.write(hdr); f.write(idx2); f.write(names); f.write(data)
    print('wrote', OUT, os.path.getsize(OUT), 'bytes  (%.1f MB)' % (os.path.getsize(OUT) / 1e6))
    # copy for backup/reinstall
    try:
        with open(OUT, 'rb') as fi, open(OUT2, 'wb') as fo:
            while True:
                b = fi.read(1 << 20)
                if not b:
                    break
                fo.write(b)
        print('copied ->', OUT2)
    except Exception as e:
        print('copy failed', e)
    # self-check: read back 3 entries & verify decompress + headers
    with open(OUT, 'rb') as f:
        raw_h = f.read(64)
        magic, ver, cnt, ioff, isz, noff, nsz, doff = struct.unpack('<8sIIIIIII', raw_h[:36])
        assert magic == b'SCFTEX01' and ver == 1 and cnt == count
        f.seek(ioff); idxb = f.read(isz)
        f.seek(noff); namesb = f.read(nsz)
        for k in (0, count // 2, count - 1):
            name_off, name_len, do, cs, rs, ww, hh, _ = struct.unpack_from('<IIIIIIII', idxb, k * 32)
            nm = namesb[name_off:name_off + name_len].decode()
            f.seek(do); cb = f.read(cs)
            import lz4.block as lb
            raw2 = lb.decompress(cb, uncompressed_size=rs)
            assert len(raw2) == ww * hh * 4
            print('check ok', nm, ww, hh, cs, rs)
    print('done %.1fs' % (time.time() - t0))


if __name__ == '__main__':
    main()
