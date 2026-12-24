# -*- coding: utf-8 -*-
"""Build assetpack.dat: raw copies of every non-PNG/non-MP3 file in
E:\\data\\supercat\\assets, stored in ONE file so AAssetManager_open can
serve them with sceIoPread instead of a slow per-file FAT fopen.

Layout (little endian):
  header 64B: "SCAPACK1", ver=1, count, index_off=64, index_size=count*32,
              names_off, names_size, data_off
  index (32B/entry): name_off, name_len, data_off, size, reserved[4]
  names: NUL-terminated relative paths ("res/x.ccbi")
  data: 16-byte aligned raw file contents
"""
import os, sys, struct, time
sys.stdout.reconfigure(encoding='utf-8')
ASSETS = r'E:\data\supercat\assets'
OUT = r'E:\data\supercat\assetpack.dat'
OUT2 = r'G:\下载\supercat-remake\assetpack.dat'

def main():
    t0 = time.time()
    entries = []
    for root, dirs, files in os.walk(ASSETS):
        for fn in files:
            if fn.lower().endswith('.png') or fn.lower().endswith('.mp3'):
                continue
            fp = os.path.join(root, fn)
            rel = os.path.relpath(fp, ASSETS).replace('\\', '/')
            with open(fp, 'rb') as f:
                data = f.read()
            entries.append((rel, data))
    entries.sort(key=lambda x: x[0])
    count = len(entries)
    print('files', count, 'bytes', sum(len(d) for _, d in entries))
    names = bytearray(); idx = bytearray(); data = bytearray()
    index_off = 64; index_size = count * 32; names_off = index_off + index_size
    for rel, d in entries:
        nb = rel.encode('utf-8')
        name_off = len(names)
        names += nb + b'\0'
        while len(data) % 16:
            data += b'\0'
        idx += struct.pack('<IIIIIIII', name_off, len(nb), len(data), len(d), 0, 0, 0, 0)
        data += d
    pad = (-(names_off + len(names))) % 16
    names += b'\0' * pad
    names_size = len(names)
    data_off = names_off + names_size
    idx2 = bytearray()
    for i, (rel, d) in enumerate(entries):
        no, nl, rel_off, sz, _, _, _, _ = struct.unpack_from('<IIIIIIII', idx, i * 32)
        idx2 += struct.pack('<IIIIIIII', no, nl, data_off + rel_off, sz, 0, 0, 0, 0)
    hdr = struct.pack('<8sIIIIIII', b'SCAPACK1', 1, count, index_off, index_size, names_off, names_size, data_off)
    hdr += b'\0' * (64 - len(hdr))
    with open(OUT, 'wb') as f:
        f.write(hdr); f.write(idx2); f.write(names); f.write(data)
    print('wrote', OUT, os.path.getsize(OUT), 'bytes')
    with open(OUT, 'rb') as fi, open(OUT2, 'wb') as fo:
        while True:
            b = fi.read(1 << 20)
            if not b: break
            fo.write(b)
    print('copied ->', OUT2, 'elapsed %.1fs' % (time.time() - t0))

if __name__ == '__main__':
    main()
