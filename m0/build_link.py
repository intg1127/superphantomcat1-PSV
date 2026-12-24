import io, os, glob, subprocess, sys, re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BP = os.path.join(ROOT, "bp", "soloader-boilerplate-master")
SDK = os.path.join(ROOT, "vitasdk", "vitasdk")
BIN = os.path.join(SDK, "bin")
GCC = os.path.join(BIN, "arm-vita-eabi-gcc.exe")
GXX = os.path.join(BIN, "arm-vita-eabi-g++.exe")
TARGET = os.environ.get("SC_TARGET", "vita")
OUT = os.path.join(ROOT, "m0", "build", TARGET)
M0 = os.path.join(ROOT, "m0")

INC = ["-I", os.path.join(ROOT, "kubridge2"),
       "-I", os.path.join(ROOT, "m0", "include"),
       "-I", os.path.join(SDK, "arm-vita-eabi", "include")]

LIBS = [
    *(["-L", os.path.join(ROOT, "kubridge2"), "-lkubridge_stub"]
  if os.environ.get("SC_TARGET", "vita") != "vita3k" else []),"-L", os.path.join(M0, "stubs"), "-lSceLibcBridge_stub",
        "-L", os.path.join(ROOT, "m0", "build", "zlib"), "-lz",
        "-lSceKernelThreadMgr_stub", "-lSceIofilemgr_stub", "-lSceProcessmgr_stub",
        "-lSceAppMgr_stub", "-lSceSysmodule_stub", "-lSceDisplay_stub", "-lSceCtrl_stub",
        "-lSceRtc_stub", "-lScePower_stub", "-lSceAudio_stub", "-lSceAudiodec_stub", "-lSceGxm_stub",
        "-lSceCommonDialog_stub", "-lSceTouch_stub", "-lSceVshBridge_stub", "-lSceShaccCg_stub", "-lstdc++"]

STUBS = os.path.join(M0, "stubs_gen.c")


def run(a):
    return subprocess.run(a, capture_output=True, text=True, errors="replace")


def gen_stubs(names):
    lines = ["/* auto stubs */"]
    for n in names:
        lines.append(f"void {n}(void) {{ }}")
    open(STUBS, "w", encoding="utf-8").write("\n".join(lines) + "\n")


def compile_stubs():
    o = os.path.join(OUT, "stubs_gen.o")
    r = run([GCC, "-O2", "-mfloat-abi=softfp"] + INC + ["-c", STUBS, "-o", o])
    return o if r.returncode == 0 else None


def collect():
    objs = []
    for pat in ["*.o"]:
        objs += [f for f in glob.glob(os.path.join(OUT, pat)) if not f.endswith("stubs_gen.o")]
    mp = os.path.join(ROOT, "m0", "kubridge_memprotect.o")
    if os.path.exists(mp):
        objs.append(mp)
    return objs


if os.path.exists(STUBS):
    os.remove(STUBS)

elf = os.path.join(M0, "p0.elf")
known = []
for it in range(8):
    objs = collect()
    if os.path.exists(STUBS):
        o = compile_stubs()
        if o:
            objs = [x for x in objs if not x.endswith("stubs_gen.o")] + [o]
    # __sce_headroom: armvita.x puts the RW segment at the next 64 KiB boundary
    # after the RX segment; vita-elf-create appends ~4.7 KB of SCE metadata to
    # the RX segment and the default gap is only ~4.8 KB (c71df had 152 bytes
    # left).  The A1 logging code needs the extra room.
    r = run([GXX, "-Wl,-q", "-Wl,--defsym=__sce_headroom=0x10000", "-o", elf] + objs + LIBS)
    if r.returncode == 0:
        break
    undef = sorted(set(re.findall(r"undefined reference to [`']([A-Za-z0-9_$.@]+)'", r.stderr)))
    new = [n for n in undef if n not in known]
    print(f"iter {it}: {len(undef)} undefined, {len(new)} new")
    if not new:
        print(r.stderr[:4000])
        sys.exit(1)
    known += new
    gen_stubs(known)

print("linked", elf, os.path.getsize(elf))


def tool(name, args):
    p = os.path.join(BIN, name)
    r = subprocess.run([p] + args, capture_output=True, text=True, cwd=M0)
    if r.returncode:
        print("FAIL", name, (r.stdout + r.stderr)[:1000])
        sys.exit(1)


tool("vita-elf-create.exe", ["p0.elf", "p0.velf"])
tool("vita-make-fself.exe", ["-c", "p0.velf", "eboot.bin"])
tool("vita-mksfoex.exe", ["-s", "TITLE_ID=SLDR00002", "SoLoader M0", "param.sfo"])

# --- bubble title (UTF-8, so Chinese works) --------------------------------
# bubble title: regenerate the SFO then patch TITLE in place (keeps the
# stock structure so VitaShell accepts the VPK)
subprocess.run([sys.executable, os.path.join(M0, "fix_sfo.py")])
