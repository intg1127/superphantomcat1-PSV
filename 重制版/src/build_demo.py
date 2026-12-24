# -*- coding: utf-8 -*-
"""Build the SuperCat remake demo VPK.
Uses the viteGL objects built by probe/build_probe.py (run that once first).
Output: G:\下载\supercat-remake\supercat-demo.vpk  (TITLE_ID SCAT00001)
"""
import glob
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OLD = os.path.join(os.path.dirname(ROOT), "supercat-vita")
SDK = os.path.join(OLD, "vitasdk", "vitasdk")
BIN = os.path.join(SDK, "bin")
GCC = os.path.join(BIN, "arm-vita-eabi-gcc.exe")
GXX = os.path.join(BIN, "arm-vita-eabi-g++.exe")

PROBE_BUILD = os.path.join(ROOT, "probe", "build")
OUT = os.path.join(ROOT, "build")
STAGE = os.path.join(ROOT, "dist", "demo")
DL = r"G:\下载\supercat-remake"
os.makedirs(OUT, exist_ok=True)
os.makedirs(STAGE, exist_ok=True)
os.makedirs(DL, exist_ok=True)

INC = ["-I", HERE, "-I", os.path.join(SDK, "arm-vita-eabi", "include"),
       "-I", os.path.join(OLD, "bp", "soloader-boilerplate-master", "lib", "vitagl", "source"),
       "-I", os.path.join(OLD, "bp", "soloader-boilerplate-master", "lib", "vitashark", "source")]
DEFS = ["-mfloat-abi=softfp", "-O2", "-std=gnu17", "-DHAVE_SOFTFP_ABI", "-DUSE_GLSL_SHADERS",
        "-Wno-everything", "-Wno-incompatible-pointer-types"]

LIBS = ["-L", os.path.join(OLD, "m0", "stubs"), "-lSceLibcBridge_stub",
        "-L", os.path.join(OLD, "m0", "build", "zlib"), "-lz",
        "-lSceKernelThreadMgr_stub", "-lSceIofilemgr_stub", "-lSceProcessmgr_stub",
        "-lSceAppMgr_stub", "-lSceSysmodule_stub", "-lSceDisplay_stub", "-lSceCtrl_stub",
        "-lSceRtc_stub", "-lScePower_stub", "-lSceAudio_stub", "-lSceGxm_stub",
        "-lSceCommonDialog_stub", "-lSceTouch_stub", "-lSceVshBridge_stub",
        "-lSceShaccCg_stub", "-lSceSysmem_stub", "-lSceKernelDmacMgr_stub", "-lstdc++"]


def run(c):
    return subprocess.run(c, capture_output=True, text=True)


main_o = os.path.join(OUT, "main.o")
r = run([GCC] + DEFS + INC + ["-c", os.path.join(HERE, "main.c"), "-o", main_o])
if r.returncode:
    print("MAIN FAIL\n" + r.stderr[:3000])
    sys.exit(1)
print("main.c compiled")

objs = glob.glob(os.path.join(PROBE_BUILD, "vgl_*.o")) + glob.glob(os.path.join(PROBE_BUILD, "vglcpp_*.o")) + \
       glob.glob(os.path.join(PROBE_BUILD, "mn_*.o")) + glob.glob(os.path.join(PROBE_BUILD, "shark_*.o")) + \
       [os.path.join(PROBE_BUILD, "extra_gl.o"), os.path.join(PROBE_BUILD, "stubs_gen.o"), main_o]
print("objects:", len(objs))

elf = os.path.join(ROOT, "demo.elf")
r = run([GXX, "-Wl,-q", "-o", elf] + objs + LIBS)
if r.returncode:
    print("LINK FAIL\n" + r.stderr[:3000])
    sys.exit(1)
print("linked", os.path.getsize(elf))

shutil.copy2(elf, os.path.join(STAGE, "demo.elf"))
for name, a in [("vita-elf-create.exe", ["demo.elf", "demo.velf"]),
                ("vita-make-fself.exe", ["-c", "demo.velf", "eboot.bin"]),
                ("vita-mksfoex.exe", ["-s", "TITLE_ID=SCAT00001", "SuperCat Demo", "param.sfo"])]:
    rr = subprocess.run([os.path.join(BIN, name)] + a, cwd=STAGE, capture_output=True, text=True)
    if rr.returncode:
        print("FAIL", name, rr.stdout[:500], rr.stderr[:500]); sys.exit(1)

# data
os.makedirs(os.path.join(STAGE, "sce_sys"), exist_ok=True)
shutil.copy2(os.path.join(STAGE, "param.sfo"), os.path.join(STAGE, "sce_sys", "param.sfo"))
shutil.rmtree(os.path.join(STAGE, "data"), ignore_errors=True)
os.makedirs(os.path.join(STAGE, "data"), exist_ok=True)
for f in ("level0.bin", "forest2.rgba", "cat_strip.rgba"):
    shutil.copy2(os.path.join(ROOT, "data", f), os.path.join(STAGE, "data", f))

r = subprocess.run([os.path.join(BIN, "vita-pack-vpk.exe"), "-b", "eboot.bin",
                    "-s", "sce_sys/param.sfo", "-a", "data=data", "demo.vpk"],
                   cwd=STAGE, capture_output=True, text=True)
if r.returncode:
    print("VPK FAIL", r.stdout[:500], r.stderr[:500]); sys.exit(1)
vpk = os.path.join(DL, "supercat-demo.vpk")
shutil.copy2(os.path.join(STAGE, "demo.vpk"), vpk)
print("vpk:", vpk, os.path.getsize(vpk))
