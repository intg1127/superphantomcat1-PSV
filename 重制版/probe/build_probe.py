# -*- coding: utf-8 -*-
"""Build catprobe: a standalone PS Vita homebrew (needs: patched viteGL from
the supercat-vita tree).  Run:  python build_probe.py
"""
import glob
import os
import re
import shutil
import subprocess
import sys

OLD = r"D:\文档\deepseek-harness\default-workspace\psv\02_移植项目\SuperCat\旧移植"
BP = os.path.join(OLD, "bp", "soloader-boilerplate-master")
SDK = os.path.join(OLD, "vitasdk", "vitasdk")
BIN = os.path.join(SDK, "bin")
GCC = os.path.join(BIN, "arm-vita-eabi-gcc.exe")
GXX = os.path.join(BIN, "arm-vita-eabi-g++.exe")

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "build")
DIST = os.path.join(os.path.dirname(HERE), "dist")
DL = r"G:\下载\supercat-remake"

os.makedirs(OUT, exist_ok=True)
os.makedirs(DIST, exist_ok=True)
os.makedirs(DL, exist_ok=True)

INC = ["-I", BP, "-I", os.path.join(BP, "source"), "-I", os.path.join(BP, "source", "reimpl"),
       "-I", os.path.join(BP, "lib", "so_util"), "-I", os.path.join(BP, "lib", "falso_jni"),
       "-I", os.path.join(BP, "lib", "fios"), "-I", os.path.join(BP, "lib", "sha1"),
       "-I", os.path.join(BP, "lib", "libc_bridge"),
       "-I", os.path.join(BP, "lib"),
       "-I", os.path.join(OLD, "kubridge2"),
       "-I", os.path.join(OLD, "m0", "include"),
       "-I", os.path.join(BP, "lib", "math-neon", "source"),
       "-I", os.path.join(BP, "lib", "vitagl", "source"),
       "-I", os.path.join(BP, "lib", "vitagl", "source", "shaders"),
       "-I", os.path.join(BP, "lib", "vitashark", "source"),
       "-I", os.path.join(BP, "lib", "zlib"),
       "-I", os.path.join(SDK, "arm-vita-eabi", "include")]

VGL_DEFS = ["-O1", "-std=gnu17", "-fno-strict-aliasing", "-fno-tree-vectorize",
            "-mtune=cortex-a9", "-mfpu=neon", "-DSKIP_SPLASHSCREEN",
            "-mfp16-format=ieee", "-mfloat-abi=softfp", "-DHAVE_SOFTFP_ABI",
            "-DLOG_ERRORS=1", "-DSC_HOOKS_OFF=1",
            "-Wno-incompatible-pointer-types", "-Wno-everything",
            "-DVGL_GIT_HASH=\"dev\""]
PP_DEFS = ["-O1", "-fno-strict-aliasing", "-fno-tree-vectorize", "-mtune=cortex-a9",
           "-mfpu=neon", "-mfloat-abi=softfp", "-mfp16-format=ieee",
           "-DHAVE_SOFTFP_ABI", "-DLOG_ERRORS=1",
           "-DSC_HOOKS_OFF=1", "-Wno-incompatible-pointer-types", "-Wno-everything",
           "-DVGL_GIT_HASH=\"dev\""]
MAIN_DEFS = ["-mfloat-abi=softfp", "-O2", "-std=gnu17", "-DHAVE_SOFTFP_ABI",
             "-DUSE_GLSL_SHADERS", "-Wno-everything", "-Wno-incompatible-pointer-types"]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def compile_all():
    objs = []
    fails = 0
    # ---- viteGL C (source, source/utils, source/utils/preprocessor) ----
    srcs = []
    for d in ["source", "source/utils", "source/utils/preprocessor"]:
        srcs += sorted(glob.glob(os.path.join(BP, "lib", "vitagl", d, "*.c")))
    for s in srcs:
        o = os.path.join(OUT, "vgl_" + os.path.basename(s)[:-2] + ".o")
        if not os.path.exists(o) or os.path.getmtime(s) > os.path.getmtime(o):
            r = run([GCC] + VGL_DEFS + INC + ["-c", s, "-o", o])
            if r.returncode:
                print("VGL FAIL", os.path.basename(s), r.stderr[:600])
                fails += 1
        objs.append(o)
    # ---- viteGL C++ ----
    for s in sorted(glob.glob(os.path.join(BP, "lib", "vitagl", "source", "utils", "*.cpp")) +
                    glob.glob(os.path.join(BP, "lib", "vitagl", "source", "utils", "preprocessor", "*.cpp"))):
        o = os.path.join(OUT, "vglcpp_" + os.path.basename(s)[:-4] + ".o")
        if not os.path.exists(o) or os.path.getmtime(s) > os.path.getmtime(o):
            flags = PP_DEFS if ("preprocessor" + os.sep) in s else VGL_DEFS
            r = run([GXX] + flags + INC + ["-std=gnu++17", "-include",
                    os.path.join(SDK, "arm-vita-eabi", "include", "errno.h"),
                    "-c", s, "-o", o])
            if r.returncode:
                print("VGL CXX FAIL", os.path.basename(s), r.stderr[-800:])
                fails += 1
        objs.append(o)
    # ---- math-neon ----
    for s in sorted(glob.glob(os.path.join(BP, "lib", "math-neon", "source", "*.c"))):
        o = os.path.join(OUT, "mn_" + os.path.basename(s)[:-2] + ".o")
        if not os.path.exists(o) or os.path.getmtime(s) > os.path.getmtime(o):
            r = run([GCC] + VGL_DEFS + INC + ["-c", s, "-o", o])
            if r.returncode:
                print("MATHNEON FAIL", os.path.basename(s), r.stderr[:400])
                fails += 1
        objs.append(o)
    # ---- vitashark ----
    for s in sorted(glob.glob(os.path.join(BP, "lib", "vitashark", "source", "*.c"))):
        o = os.path.join(OUT, "shark_" + os.path.basename(s)[:-2] + ".o")
        if not os.path.exists(o) or os.path.getmtime(s) > os.path.getmtime(o):
            r = run([GCC] + VGL_DEFS + INC + ["-c", s, "-o", o])
            if r.returncode:
                print("SHARK FAIL", os.path.basename(s), r.stderr[:400])
                fails += 1
        objs.append(o)
    # ---- old extra_gl.c (glIsShader / glGetUniformiv) ----
    s = os.path.join(BP, "source", "reimpl", "extra_gl.c")
    o = os.path.join(OUT, "extra_gl.o")
    r = run([GCC] + VGL_DEFS + INC + ["-c", s, "-o", o])
    if r.returncode:
        print("EXTRA_GL FAIL", r.stderr[:600]); fails += 1
    objs.append(o)
    # ---- main ----
    s = os.path.join(HERE, "main.c")
    o = os.path.join(OUT, "main.o")
    r = run([GCC] + MAIN_DEFS + INC + ["-c", s, "-o", o])
    if r.returncode:
        print("MAIN FAIL", r.stderr[:2000])
        sys.exit(1)
    objs.append(o)
    print("compiled objects:", len(objs), "failed:", fails)
    return objs


LIBS = ["-L", os.path.join(OLD, "m0", "stubs"), "-lSceLibcBridge_stub",
        "-L", os.path.join(OLD, "m0", "build", "zlib"), "-lz",
        "-lSceKernelThreadMgr_stub", "-lSceIofilemgr_stub", "-lSceProcessmgr_stub",
        "-lSceAppMgr_stub", "-lSceSysmodule_stub", "-lSceDisplay_stub", "-lSceCtrl_stub",
        "-lSceRtc_stub", "-lScePower_stub", "-lSceAudio_stub", "-lSceGxm_stub",
        "-lSceCommonDialog_stub", "-lSceTouch_stub", "-lSceVshBridge_stub",
        "-lSceShaccCg_stub", "-lSceSysmem_stub", "-lSceKernelDmacMgr_stub", "-lstdc++"]


def link(objs):
    elf = os.path.join(os.path.dirname(HERE), "catprobe.elf")
    stubs_src = os.path.join(OUT, "stubs_gen.c")
    stubs_obj = os.path.join(OUT, "stubs_gen.o")
    known = []
    use_stubs = False
    for f in (stubs_src, stubs_obj):
        if os.path.exists(f):
            os.remove(f)
    for it in range(8):
        cmd = [GXX, "-Wl,-q", "-o", elf] + objs + ([stubs_obj] if use_stubs else []) + LIBS
        r = run(cmd)
        if r.returncode == 0:
            print("linked", elf, os.path.getsize(elf))
            return elf
        undef = sorted(set(re.findall(r"undefined reference to .([A-Za-z0-9_$.@]+).", r.stderr)))
        new = [n for n in undef if n not in known]
        print("link iter", it, "undefined", len(undef), "new", len(new))
        if not new:
            print(r.stderr[:4000])
            sys.exit(1)
        known += new
        lines = ["/* auto stubs for catprobe: review the list, only noise belongs here */"]
        for n in known:
            if not re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", n):
                continue
            lines.append("void %s(void) { }" % n)
        open(stubs_src, "w", encoding="utf-8").write("\n".join(lines) + "\n")
        rr = run([GCC, "-O1", "-mfloat-abi=softfp"] + INC + ["-c", stubs_src, "-o", stubs_obj])
        if rr.returncode:
            print(rr.stderr[:1000]); sys.exit(1)
        use_stubs = True
    print("link failed")
    sys.exit(1)


def tool(name, args, cwd):
    r = subprocess.run([os.path.join(BIN, name)] + args, capture_output=True, text=True, cwd=cwd)
    if r.returncode:
        print("FAIL", name, r.stdout[:800], r.stderr[:800])
        sys.exit(1)


def pack(elf):
    work = os.path.join(DIST, "stage")
    os.makedirs(work, exist_ok=True)
    shutil.copy2(elf, os.path.join(work, "catprobe.elf"))
    tool("vita-elf-create.exe", ["catprobe.elf", "catprobe.velf"], work)
    tool("vita-make-fself.exe", ["-c", "catprobe.velf", "eboot.bin"], work)
    tool("vita-mksfoex.exe", ["-s", "TITLE_ID=SCPB00001", "SuperCat Probe", "param.sfo"], work)
    # also a second copy under sce_sys for the bubble
    sces = os.path.join(work, "sce_sys")
    os.makedirs(sces, exist_ok=True)
    shutil.copy2(os.path.join(work, "param.sfo"), os.path.join(sces, "param.sfo"))
    vpk_rel = "catprobe.vpk"
    tool("vita-pack-vpk.exe", ["-b", "eboot.bin", "-s", "sce_sys/param.sfo", vpk_rel], work)
    vpk = os.path.join(DL, "catprobe.vpk")
    shutil.copy2(os.path.join(work, vpk_rel), vpk)
    print("vpk:", vpk, os.path.getsize(vpk))
    # copy into workspace dist too
    shutil.copy2(vpk, os.path.join(DIST, "catprobe.vpk"))
    shutil.copy2(os.path.join(work, "eboot.bin"), os.path.join(DIST, "eboot.bin"))


if __name__ == "__main__":
    objs = compile_all()
    elf = link(objs)
    pack(elf)
