import os, sys, glob, subprocess, re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BP = os.path.join(ROOT, "bp", "soloader-boilerplate-master")
VGL_DIR = "vitagl"
TARGET = os.environ.get("SC_TARGET", "vita")   # "vita" or "vita3k"
EMU = (TARGET == "vita3k")   # the variant that renders on this device
SDK = os.path.join(ROOT, "vitasdk", "vitasdk")
BIN = os.path.join(SDK, "bin")
GCC = os.path.join(BIN, "arm-vita-eabi-gcc.exe")
GXX = os.path.join(BIN, "arm-vita-eabi-g++.exe")
AR = os.path.join(BIN, "arm-vita-eabi-ar.exe")
OUT = os.path.join(ROOT, "m0", "build", TARGET)   # per target so flags never mix
os.makedirs(OUT, exist_ok=True)

INC = ["-I", BP, "-I", os.path.join(BP, "source"), "-I", os.path.join(BP, "source", "rawgxm"), "-I", os.path.join(BP, "source", "reimpl"),
       "-I", os.path.join(BP, "lib", "so_util"), "-I", os.path.join(BP, "lib", "falso_jni"),
       "-I", os.path.join(BP, "lib", "fios"), "-I", os.path.join(BP, "lib", "sha1"),
       "-I", os.path.join(BP, "lib", "libc_bridge"),
       "-I", os.path.join(BP, "lib"),
       "-I", os.path.join(ROOT, "kubridge2"),
       "-I", os.path.join(ROOT, "m0", "include"),
       "-I", os.path.join(BP, "lib", "math-neon", "source"),
       "-I", os.path.join(BP, "lib", VGL_DIR, "source"),
       "-I", os.path.join(BP, "lib", VGL_DIR, "source", "shaders"),
       "-I", os.path.join(BP, "lib", "vitashark", "source"),
       "-I", os.path.join(ROOT, "kubridge2"),
       "-I", os.path.join(ROOT, "m0", "include"),
       "-I", os.path.join(BP, "lib", "math-neon", "source"),
       "-I", os.path.join(BP, "lib", "zlib"),
       "-I", os.path.join(SDK, "arm-vita-eabi", "include")]

DEFS = ["-mfloat-abi=softfp", "-O2", "-std=gnu17", "-Wno-implicit-function-declaration", "-Wno-int-conversion", "-Wno-everything",
        "-DDATA_PATH=\"ux0:data/supercat/\"", "-DSO_PATH=\"ux0:data/supercat/libcocos2djs.so\"",
        "-DUSE_SCELIBC_IO", "-DDEBUG_SOLOADER", "-DFALSOJNI_DEBUGLEVEL=2", "-DUSE_GLSL_SHADERS", "-DHAVE_SOFTFP_ABI",
        "-DSKIP_ERROR_HANDLING", "-DLOG_ERRORS=1", "-DSC_HOOKS_OFF=1", "-Wno-incompatible-pointer-types", "-DVGL_GIT_HASH=\"dev\"", "-DATOMIC_VAR_INIT(x)=x", "-DTEXTURES_SPEEDHACK", "-DSAMPLERS_SPEEDHACK", "-DREADBACKS_SPEEDHACK", "-include", os.path.join(SDK, "arm-vita-eabi", "include", "errno.h"), "-include", os.path.join(ROOT, "m0", "include", "sincos_compat.h")]
if EMU:
    DEFS = DEFS + ["-DSC_VITA3K=1", "-DSC_NO_PATCH=1"]

VGL_DEFS = ["-O2", "-std=gnu17", "-fno-strict-aliasing", "-fno-tree-vectorize",
            "-mtune=cortex-a9", "-mfpu=neon", "-DSKIP_SPLASHSCREEN",
            "-mfp16-format=ieee", "-mfloat-abi=softfp", "-DHAVE_SOFTFP_ABI",
            "-DSKIP_ERROR_HANDLING", "-DLOG_ERRORS=1", "-DSC_HOOKS_OFF=1", "-Wno-incompatible-pointer-types",
            "-DVGL_GIT_HASH=\"dev\"", "-DTEXTURES_SPEEDHACK", "-DSAMPLERS_SPEEDHACK", "-DREADBACKS_SPEEDHACK", "-DHAVE_SHADER_CACHE", "-DBUFFERS_SPEEDHACK", "-DCIRCULAR_POOL_SPEEDHACK", "-DINDICES_SPEEDHACK", "-DPRIMITIVES_SPEEDHACK", "-DDRAW_SPEEDHACK", "-DMATH_SPEEDHACK", "-DTEXTURE_UPLOADS_SPEEDHACK"]
if EMU:
    VGL_DEFS += ["-DSC_VITA3K=1"]

SRC = [
    "source/main.c", "source/java.c", "source/patch.c", "source/dynlib.c",
    "source/utils/init.c", "source/utils/logger.c", "source/utils/utils.c",
    "source/utils/dialog.c", "source/utils/settings.c", "source/utils/glutil.c",
    "source/reimpl/bits/_ctype.c", "source/reimpl/errno.c", "source/reimpl/io.c",
    "source/reimpl/log.c", "source/reimpl/mem.c", "source/reimpl/pthr.c", "source/reimpl/vita_fixes.c", "source/reimpl/missing_imports.c",
    "source/reimpl/sys.c", "source/reimpl/time64.c",
    "source/reimpl/controls.c", "source/reimpl/clib_printf.c", "source/reimpl/extra_gl.c", "source/reimpl/gl_trace.c", "source/reimpl/gl_trace_wrap.c",
        *(["source/reimpl/kubridge_fallback.c"] if EMU else []), "source/reimpl/opensles.c",
    "lib/falso_jni/FalsoJNI.c", "lib/falso_jni/FalsoJNI_ImplBridge.c",
    "lib/falso_jni/FalsoJNI_Logger.c", "lib/falso_jni/converter.c",
    "lib/sha1/sha1.c", "lib/vitashark/source/vitashark.c", "lib/fios/fios.c", "lib/so_util/so_util.c",
]
CXX_SRC = ["source/reimpl/asset_manager.cpp", "source/reimpl/term_trace.cpp", "source/rawgxm/Graphics.cpp", "source/rawgxm/Logger.cpp", "source/rawgxm/rawtest.cpp"]


def run(a):
    return subprocess.run(a, capture_output=True, text=True, errors="replace")


objs = []
fails = 0
for rel in SRC:
    src = os.path.join(BP, rel)
    if not os.path.exists(src):
        print("MISSING", rel); fails += 1; continue
    o = os.path.join(OUT, rel.replace("/", "_")[:-2] + ".o")
    r = run([GCC] + DEFS + INC + ["-c", src, "-o", o])
    if r.returncode:
        print("FAIL", rel)
        open(os.path.join(OUT, "compile_err.txt"), "w", encoding="utf-8").write(r.stderr)
        fails += 1
    else:
        objs.append(o)

print("compiled", len(objs), "failed", fails)

vgl = []
for d in ["source", "source/utils", "source/utils/preprocessor"]:
    for src in glob.glob(os.path.join(BP, "lib", VGL_DIR, d, "*.c")):
        o = os.path.join(OUT, "vgl_" + os.path.basename(src)[:-2] + ".o")
        r = run([GCC] + VGL_DEFS + INC + ["-c", src, "-o", o])
        if r.returncode:
            print("VGL FAIL", os.path.basename(src))
            print(r.stderr[:800])
        else:
            vgl.append(o)
print("vitagl compiled", len(vgl))

# --- math-neon (vitaGL's vector/matrix helpers) -----------------------
# without these, matmul4_neon/normalize3_neon/tanf_neon_hfp were filled by
# the auto-stubs, i.e. every matrix operation returned garbage.
mn = []
for src in glob.glob(os.path.join(BP, "lib", "math-neon", "source", "*.c")):
    o = os.path.join(OUT, "mn_" + os.path.basename(src)[:-2] + ".o")
    r = run([GCC] + VGL_DEFS + INC + ["-c", src, "-o", o])
    if r.returncode:
        print("MATHNEON FAIL", os.path.basename(src))
        print(r.stderr[:600])
        sys.exit(1)
    else:
        mn.append(o)
print("math-neon compiled", len(mn))

# --- vitaGL C++ parts (GLSL preprocessor + texture swizzler) ----------
vgcpp = []
vgl_cpp_srcs = []
for sub in ("source/utils", "source/utils/preprocessor"):
    vgl_cpp_srcs += glob.glob(os.path.join(BP, "lib", VGL_DIR, sub, "*.cpp"))
# The GLSL preprocessor is old hand-written C++ (manual buffers, virtual
# dispatch, exceptions).  Built with -O3 -ffast-math it ends up spinning
# forever inside preprocessor::getTok() on some shaders, so build it
# conservatively.
PP_DEFS = ["-O1", "-fno-strict-aliasing", "-fno-tree-vectorize", "-mtune=cortex-a9",
           "-mfpu=neon", "-mfloat-abi=softfp", "-mfp16-format=ieee",
           "-DHAVE_SOFTFP_ABI", "-DSKIP_ERROR_HANDLING", "-DLOG_ERRORS=1", "-DSC_HOOKS_OFF=1", "-Wno-incompatible-pointer-types", "-DVGL_GIT_HASH=\"dev\""]
if EMU:
    VGL_DEFS += ["-DSC_VITA3K=1"]

for src in vgl_cpp_srcs:
    o = os.path.join(OUT, "vglcpp_" + os.path.basename(src)[:-4] + ".o")
    if os.sep + "preprocessor" + os.sep in src:
        flags = PP_DEFS
    else:
        flags = VGL_DEFS
    r = run([GXX] + flags + INC + ["-std=gnu++17", "-include", os.path.join(SDK, "arm-vita-eabi", "include", "errno.h"), "-c", src, "-o", o])
    if r.returncode:
        print("VGL CXX FAIL", os.path.basename(src))
        print(r.stderr[-2500:])
        sys.exit(1)
    else:
        vg_cpp = o
        vgcpp.append(o)
print("vitagl c++ compiled", len(vgcpp))


# --- C++ sources (asset_manager.cpp etc.) -----------------------------
# NOTE: these used to be declared but never compiled, so AAssetManager_open /
# AAsset_getLength / AAsset_read were filled in by the auto-generated
# `void f(void){}` stubs.  Those return whatever happens to be in r0, which
# made the engine believe every asset opened successfully with a 1-byte body.
cxx_objs = []
for rel in CXX_SRC:
    src = os.path.join(BP, rel)
    if not os.path.exists(src):
        print("CXX MISSING", rel)
        continue
    o = os.path.join(OUT, rel.replace("/", "_")[:-4] + ".o")
    r = run([GXX] + DEFS + INC + ["-std=gnu++17", "-include", os.path.join(SDK, "arm-vita-eabi", "include", "errno.h"), "-c", src, "-o", o])
    if r.returncode:
        print("CXX FAIL", rel)
        print(r.stderr[:1500])
        sys.exit(1)
    else:
        cxx_objs.append(o)
print("cxx compiled", len(cxx_objs))

