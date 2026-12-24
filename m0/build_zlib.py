import io, os, glob, subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BP = os.path.join(ROOT, "bp", "soloader-boilerplate-master")
SDK = os.path.join(ROOT, "vitasdk", "vitasdk")
BIN = os.path.join(SDK, "bin")
GCC = os.path.join(BIN, "arm-vita-eabi-gcc.exe")
AR = os.path.join(BIN, "arm-vita-eabi-ar.exe")

OUT = os.path.join(ROOT, "m0", "build", "zlib")
os.makedirs(OUT, exist_ok=True)

INC = ["-I", os.path.join(BP, "lib", "zlib"),
       "-I", os.path.join(SDK, "arm-vita-eabi", "include")]
DEFS = ["-O2", "-mfloat-abi=softfp", "-std=gnu17", "-Wno-everything"]

objs = []
for src in sorted(glob.glob(os.path.join(BP, "lib", "zlib", "*.c"))):
    o = os.path.join(OUT, os.path.basename(src)[:-2] + ".o")
    r = subprocess.run([GCC] + DEFS + INC + ["-c", src, "-o", o],
                       capture_output=True, text=True)
    if r.returncode:
        print("FAIL", os.path.basename(src), r.stderr[:300])
    else:
        objs.append(o)

print("zlib objects:", len(objs))
lib = os.path.join(OUT, "libz.a")
if os.path.exists(lib):
    os.remove(lib)
r = subprocess.run([AR, "rcs", lib] + objs, capture_output=True, text=True)
print("ar rc:", r.returncode, r.stderr[:200])
print("libz.a:", os.path.getsize(lib) if os.path.exists(lib) else "MISSING")
