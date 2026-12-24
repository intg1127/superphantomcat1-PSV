#include "utils/init.h"
#include "utils/glutil.h"

#include <psp2/kernel/threadmgr.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/io/fcntl.h>
#include <string.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/display.h>
#include <psp2/power.h>

#include <falso_jni/FalsoJNI.h>
#include <so_util/so_util.h>
#include <kubridge.h>

#ifndef NDK_PORT
#include "reimpl/controls.h"
#else
#include <falso_ndk/FalsoNDK.h>
#endif

int _newlib_heap_size_user = 160 * 1024 * 1024;

#ifdef USE_SCELIBC_IO
int sceLibcHeapSize = 4 * 1024 * 1024;
#endif

/* Read by vita-elf-create: main thread stack 256KB -> 1MB.
   The JS GC (JS::UnmarkGrayGCThingRecursively) recurses over deep object
   graphs and overflowed the 256KB stack in a level (coredump 03:01). */
unsigned int sceUserMainThreadStackSize = 0x100000;

so_module so_mod;


static void stage_log(const char *msg);
int g_frames;
extern unsigned vgl_swap_count;
extern volatile int g_frames_volatile; /* main-loop frame counter (g_frames is dead: drawScene hook removed) */
extern unsigned g_scene_calls, g_scene_begins;
static void trace_emit(const char *line);
static void mark_step(int step);
static volatile int g_spot;   /* last hook the main thread entered (watchdog samples) */
static int g_log_quiet;       /* A1: after the render loop starts keep only compact summary lines */

/* append "tag<decimal>" to b, returns the new length (A1 compact log lines) */
static int log_add(char *b, int k, const char *tag, unsigned v) {
    while (*tag && k < 350) b[k++] = *tag++;
    char d[12]; int m = 0;
    if (!v) d[m++] = '0';
    while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
    while (m) b[k++] = d[--m];
    return k;
}

static void hexcat(char *b, int *k, unsigned v) {
    const char *h = "0123456789abcdef";
    for (int i = 7; i >= 0; i--) b[(*k)++] = h[(v >> (i * 4)) & 15];
}

static void log_dec(const char *tag, int v) {
    char b[96]; int k = 0;
    const char *t = tag; while (*t && k < 60) b[k++] = *t++;
    b[k++] = '='; b[k++] = ' ';
    char d[12]; int m = 0; unsigned u = (unsigned)v;
    if (!u) d[m++] = '0';
    while (u) { d[m++] = (char)('0' + u % 10); u /= 10; }
    while (m) b[k++] = d[--m];
    b[k] = 0;
    stage_log(b);
}

static void log_hex2(const char *tag, unsigned a, unsigned b) {
    char buf[160]; int k = 0;
    const char *t = tag; while (*t && k < 60) buf[k++] = *t++;
    t = " a="; while (*t) buf[k++] = *t++; hexcat(buf, &k, a);
    t = " b="; while (*t) buf[k++] = *t++; hexcat(buf, &k, b);
    buf[k] = 0;
    stage_log(buf);
}

/* ---- passthrough hooks ------------------------------------------------
 * Every hook below temporarily restores the original instructions at the
 * hook site, calls the real function, then re-applies the branch.  Text is
 * RX, so writes must go through the kubridge kernel memcpy helper.        */

static so_hook hk_init, hk_newrt, hk_newctx, hk_newglob, hk_quota, hk_comp,
               hk_stackbase, hk_numberstate, hk_datetime, hk_compile,
               hk_debugger, hk_runscript, hk_lvisit, hk_ldraw, hk_lupdate,
               hk_atlas, hk_drawscene, hk_addimage, hk_setstring, hk_cxa_throw;

static void h_unpatch(so_hook *h) {
    kuKernelCpuUnrestrictedMemcpy((void *)h->addr, h->orig_instr, sizeof(h->orig_instr));
    kuKernelFlushCaches((void *)h->addr, sizeof(h->orig_instr));
}

static void h_repatch(so_hook *h) {
    kuKernelCpuUnrestrictedMemcpy((void *)h->addr, h->patch_instr, sizeof(h->patch_instr));
    kuKernelFlushCaches((void *)h->addr, sizeof(h->patch_instr));
}

/* after the engine is up, remove the per-frame tracing hooks: every hook hit
   costs two kernel calls (unrestricted memcpy + cache flush) */



static int hk_init_fn(void) {
    int r;
    stage_log("hook: JS_Init enter");
    h_unpatch(&hk_init);
    r = ((int (*)(void)) hk_init.addr)();
    h_repatch(&hk_init);
    log_dec(r ? "hook: JS_Init OK" : "hook: JS_Init FAILED", r);
    return r;
}

/* SpiderMonkey incremental-GC slice timing: the "silent" slow frames live
   inside native_render() (JS execution) with no hook of ours in between,
   so time the GC slices via JS::SetGCSliceCallback. */
static volatile unsigned g_gc_n;
static volatile unsigned long long g_gc_us, g_gc_max_us, g_gc_t0;
static volatile unsigned g_gcf_n;
static volatile unsigned long long g_gcf_us, g_gcf_t0;
static volatile unsigned g_gcf_lr;
static volatile unsigned g_gcf_mode, g_gcf_flag;
static void gc_slice_cb(void *cx, int progress, const void *desc) {
    (void) cx; (void) desc;
    if (progress == 1) {                    /* SLICE_BEGIN */
        g_gc_t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    } else if (progress == 2 && g_gc_t0) {  /* SLICE_END */
        unsigned long long d = (unsigned long long) sceKernelGetProcessTimeWide() - g_gc_t0;
        g_gc_us += d; g_gc_n++;
        if (d > g_gc_max_us) g_gc_max_us = d;
    }
}

/* JS_SetGCCallback: fires for a plain (non-incremental) GC.  The slice
   callback above never fired in the 18:05 run, so time the begin/end form
   as well. */
static void gc_full_cb(void *rt, int status, void *data) {
    (void) data;
    if (status == 0) {
        g_gcf_t0 = (unsigned long long) sceKernelGetProcessTimeWide();
        /* record why this GC was non-incremental: caller offset in the .so,
           gcMode (rt+0x8e8) and incrementalEnabled byte (rt+0x9a0) */
        g_gcf_lr = (unsigned) ((uintptr_t) __builtin_return_address(0) - (uintptr_t) so_mod.load_addr);
        g_gcf_mode = *(volatile unsigned *) ((char *) rt + 0x8e8);
        g_gcf_flag = *(volatile unsigned char *) ((char *) rt + 0x9a0);
    } else if (status == 1 && g_gcf_t0) {
        g_gcf_us += (unsigned long long) sceKernelGetProcessTimeWide() - g_gcf_t0;
        g_gcf_n++;
    }
}

/* ---- incremental-GC activation probe (2026-12-24 23:xx) ------------------
   The 24590 run stored JSGC_MODE=2 / slice budget=4ms and read them back,
   yet every GC was still a stop-the-world full GC (gc slices 0, gcf 222/342ms).
   Static disassembly of libcocos2djs.so (JavaScript-C33.1.1):
     JS::IsIncrementalGCEnabled(rt) @0xd1762c = (*(u32*)(rt+0x8e8)==2) &&
                                                (*(u8*)(rt+0x9a0)!=0)
     JS::DisableIncrementalGC(rt)   @0xd176d4 = *(u8*)(rt+0x9a0)=0
   So we keep the param and re-assert the enable byte if something cleared it,
   logging every state transition. */
static void *g_js_rt;
static unsigned (*g_gc_getp)(void *, int);
static void (*g_gc_setp)(void *, int, unsigned);
static int (*g_gc_inc_en)(void *);
static int g_gc_inc_last = -99, g_gc_mode_last = -99, g_gc_flag_last = -99;
static volatile unsigned g_gc_inc_fixes;

static void gc_inc_fix(void) {
    unsigned mode, flag, mode2, flag2;
    int inc;
    if (!g_js_rt) return;
    mode = *(volatile unsigned *) ((char *) g_js_rt + 0x8e8);
    flag = *(volatile unsigned char *) ((char *) g_js_rt + 0x9a0);
    inc = g_gc_inc_en ? g_gc_inc_en(g_js_rt) : -1;
    if (mode != 2 && g_gc_setp) { g_gc_setp(g_js_rt, 6, 2); g_gc_inc_fixes++; }
    if (flag == 0) { *(volatile unsigned char *) ((char *) g_js_rt + 0x9a0) = 1; g_gc_inc_fixes++; }
    mode2 = *(volatile unsigned *) ((char *) g_js_rt + 0x8e8);
    flag2 = *(volatile unsigned char *) ((char *) g_js_rt + 0x9a0);
    if ((int) mode2 != g_gc_mode_last || (int) flag2 != g_gc_flag_last || inc != g_gc_inc_last) {
        char b[160]; int k = 0;
        const char *t = "vgl: gc inc mode="; while (*t) b[k++] = *t++;
        k = log_add(b, k, "", mode2);
        t = " flag="; while (*t) b[k++] = *t++;
        k = log_add(b, k, "", flag2);
        t = " en="; while (*t) b[k++] = *t++;
        k = log_add(b, k, "", (unsigned) inc);
        t = " fixes="; while (*t) b[k++] = *t++;
        k = log_add(b, k, "", g_gc_inc_fixes);
        b[k] = 0;
        stage_log(b);
        g_gc_inc_last = inc; g_gc_mode_last = (int) mode2; g_gc_flag_last = (int) flag2;
    }
}

static void *hk_newrt_fn(unsigned maxbytes, unsigned maxnursery, void *parent) {
    void *r;
    stage_log("hook: JS_NewRuntime enter");
    h_unpatch(&hk_newrt);
    r = ((void *(*)(unsigned, unsigned, void *)) hk_newrt.addr)(maxbytes, maxnursery, parent);
    h_repatch(&hk_newrt);
    log_hex2(r ? "hook: JS_NewRuntime OK" : "hook: JS_NewRuntime NULL",
             (unsigned)(uintptr_t)r, maxbytes);
    if (r) {
        void *scb = so_symbol(&so_mod,
            "_ZN2JS18SetGCSliceCallbackEP9JSRuntimePFvS1_NS_10GCProgressERKNS_13GCDescriptionEE");
        if (scb)
            ((void (*)(void *, void (*)(void *, int, const void *))) scb)(r, gc_slice_cb);
        log_dec("hook: GC slice cb", scb ? 1 : 0);
        void *gcb = so_symbol(&so_mod,
            "_Z16JS_SetGCCallbackP9JSRuntimePFvS0_10JSGCStatusPvES2_");
        if (gcb)
            ((void (*)(void *, void (*)(void *, int, void *), void *)) gcb)(r, gc_full_cb, NULL);
        log_dec("hook: GC full cb", gcb ? 1 : 0);
        /* switch the runtime to incremental GC (JSGC_MODE=6 -> 2,
           JSGC_SLICE_TIME_BUDGET=9 -> 4ms), read back for the log */
        {
            uintptr_t sp = so_symbol(&so_mod, "_Z17JS_SetGCParameterP9JSRuntime12JSGCParamKeyj");
            uintptr_t gp = so_symbol(&so_mod, "_Z17JS_GetGCParameterP9JSRuntime12JSGCParamKey");
            uintptr_t ie = so_symbol(&so_mod, "_ZN2JS22IsIncrementalGCEnabledEP9JSRuntime");
            log_dec("hook: gc param syms", (int) ((sp ? 1 : 0) | (gp ? 2 : 0) | (ie ? 4 : 0)));
            g_js_rt = r;
            g_gc_setp = (void (*)(void *, int, unsigned)) sp;
            g_gc_getp = (unsigned (*)(void *, int)) gp;
            g_gc_inc_en = (int (*)(void *)) ie;
            if (sp && gp) {
                int m0 = (int) g_gc_getp(r, 6), m1, b1;
                g_gc_setp(r, 6, 2);
                g_gc_setp(r, 9, 4);
                m1 = (int) g_gc_getp(r, 6);
                b1 = (int) g_gc_getp(r, 9);
                log_dec("gc mode before", m0);
                log_dec("gc mode after", m1);
                log_dec("gc slice budget ms", b1);
            }
            log_dec("gc inc enabled", g_gc_inc_en ? g_gc_inc_en(r) : -1);
        }
    }
    return r;
}

static void *hk_newctx_fn(void *rt, unsigned chunk) {
    void *r;
    stage_log("hook: JS_NewContext enter");
    h_unpatch(&hk_newctx);
    r = ((void *(*)(void *, unsigned)) hk_newctx.addr)(rt, chunk);
    h_repatch(&hk_newctx);
    log_hex2(r ? "hook: JS_NewContext OK" : "hook: JS_NewContext NULL",
             (unsigned)(uintptr_t)r, (unsigned)(uintptr_t)rt);
    return r;
}

static void *hk_newglob_fn(void *cx, unsigned char hook_opt) {
    void *r;
    log_hex2("hook: NewGlobalObject enter", (unsigned)(uintptr_t)cx, hook_opt);
    h_unpatch(&hk_newglob);
    r = ((void *(*)(void *, unsigned char)) hk_newglob.addr)(cx, hook_opt);
    h_repatch(&hk_newglob);
    log_hex2(r ? "hook: NewGlobalObject OK" : "hook: NewGlobalObject NULL",
             (unsigned)(uintptr_t)r, (unsigned)(uintptr_t)cx);
    return r;
}

static int hk_quota_fn(void *rt, unsigned size, unsigned sys_quota, unsigned trusted) {
    int r;
    int freeb = sceKernelGetThreadStackFreeSize(sceKernelGetThreadId());
    unsigned cap = (freeb > 0) ? (unsigned)freeb : (256u * 1024u);
    /* Leave a margin so the JS recursion guard trips just above the real
       stack bottom instead of after it. */
    cap = (cap > (64u * 1024u)) ? (cap - (64u * 1024u)) : (cap / 2);
    if (size == 0 || size > cap)
        size = cap;
    log_hex2("hook: SetNativeStackQuota clamped", size, (unsigned)freeb);
    h_unpatch(&hk_quota);
    r = ((int (*)(void *, unsigned, unsigned, unsigned)) hk_quota.addr)
            (rt, size, sys_quota, trusted);
    h_repatch(&hk_quota);
    return r;
}

static int g_scripts;

static void *hk_comp_fn(void *self, const char *path, void *obj, void *cx) {
    g_spot = 4;
    char b[200]; int k = 0;
    const char *t = "hook: compileScript path="; while (*t) b[k++] = *t++;
    if (path) { for (const char *p = path; *p && k < 120; p++) b[k++] = *p; }
    else { b[k++]='N'; b[k++]='U'; b[k++]='L'; b[k++]='L'; }
    t = " obj="; while (*t) b[k++] = *t++; hexcat(b, &k, (unsigned)(uintptr_t)obj);
    t = " cx="; while (*t) b[k++] = *t++; hexcat(b, &k, (unsigned)(uintptr_t)cx);
    b[k] = 0;

    ++g_scripts;
    if ((g_scripts % 10) == 1) {
        /* one readable progress line every ten scripts, so a long .jsc load
           is visibly moving instead of looking like a hang */
        char pb[200]; int q = 0;
        static unsigned long long t0;
        unsigned long long now = (unsigned long long) sceKernelGetProcessTimeWide();
        if (!t0) t0 = now;
        const char *t2 = "progress: scripts="; while (*t2) pb[q++] = *t2++;
        unsigned v = (unsigned) g_scripts; char dd[12]; int n = 0;
        if (!v) dd[n++] = '0';
        while (v) { dd[n++] = (char) ('0' + v % 10); v /= 10; }
        while (n) pb[q++] = dd[--n];
        t2 = " last="; while (*t2) pb[q++] = *t2++;
        t2 = " elapsed="; while (*t2) pb[q++] = *t2++;
        {
            unsigned secs = (unsigned) ((now - t0) / 1000000ull);
            unsigned v2 = secs; char d2[12]; int n2 = 0;
            if (!v2) d2[n2++] = '0';
            while (v2) { d2[n2++] = (char) ('0' + v2 % 10); v2 /= 10; }
            while (n2) pb[q++] = d2[--n2];
            pb[q++] = 's';
        }
        for (int i = 21; b[i] && q < 190; ++i) pb[q++] = b[i];
        pb[q] = 0;
        stage_log(pb);
    }

    void *r;
    mark_step(60);
    h_unpatch(&hk_comp);
    r = ((void *(*)(void *, const char *, void *, void *)) hk_comp.addr)(self, path, obj, cx);
    h_repatch(&hk_comp);
    mark_step(80);
    (void) r;
    return r;
}

/* js::GetNativeStackBase() (text 0xd4fd54) has an Android-only path: when
   gettid() == getpid() it reads /proc/self/maps and, if fopen() fails, does a
   deliberate MOZ_CRASH (null write at 0xd4fe64).  Vita has no /proc, so force
   the pthread_attr_getstack() path instead (nop the branch at 0xd4fd98). */
static void install_hook_at(so_hook *h, uintptr_t a, uintptr_t dst);

#define SB_ANCHOR_OFF   0x1DD0u  /* 0xd4fd54 - 0xd4df84 */
#define SB_BRANCH_OFF   0x1E14u  /* 0xd4fd98 - 0xd4df84 */

static void *hk_stackbase_fn(void) {
    void *r;
    h_unpatch(&hk_stackbase);
    r = ((void *(*)(void)) hk_stackbase.addr)();
    h_repatch(&hk_stackbase);
    log_hex2("hook: GetNativeStackBase", (unsigned)(uintptr_t)r, 0);
    return r;
}


/* Trace the two steps of JSRuntime::init that follow the locale getenv()s. */
static int hk_numberstate_fn(void *rt) {
    int r;
    stage_log("hook: InitRuntimeNumberState enter");
    h_unpatch(&hk_numberstate);
    r = ((int (*)(void *)) hk_numberstate.addr)(rt);
    h_repatch(&hk_numberstate);
    log_dec(r ? "hook: InitRuntimeNumberState OK" : "hook: InitRuntimeNumberState FAILED", r);
    return r;
}

static int hk_datetime_fn(void *self) {
    int r;
    stage_log("hook: DateTimeInfo::init enter");
    h_unpatch(&hk_datetime);
    r = ((int (*)(void *)) hk_datetime.addr)(self);
    h_repatch(&hk_datetime);
    log_dec(r ? "hook: DateTimeInfo::init OK" : "hook: DateTimeInfo::init FAILED", r);
    return r;
}




static void shark_log_cb(const char *msg, shark_log_level level, int line) {
    (void) level;
    char b[300]; int k = 0;
    const char *t = "SHARK: "; while (*t) b[k++] = *t++;
    if (msg) { for (const char *q = msg; *q && k < 280; q++) {
        if (*q == '\n' || *q == '\r') b[k++] = ' ';
        else b[k++] = *q;
    } }
    if (k > 0 && b[k - 1] == ' ') k--;
    b[k] = 0;
    if (k > 7) stage_log(b);
}

/* ------------------------------------------------------------------ */
/* liveness watchdog + trace                                          */
/* ------------------------------------------------------------------ */
/* The vitaGL splash logo keeps spinning whenever we don't present a
   frame, so a crashed and a hung process look identical on screen.
   This thread logs a heartbeat with the last reached trace step, which
   tells us whether we are stuck (or where we died).                  */
int g_cfg_noaudio;
int g_cfg_noblit;
int g_cfg_audio;
int g_cfg_fill;
int g_cfg_clearmag;
int g_cfg_magic;
int g_cfg_alog;
int g_cfg_alog_all;
int g_cfg_dump;
int g_cfg_quad;   /* set from ux0:data/supercat/cfg.txt ("noaudio") */

static void load_cfg(void) {
    char buf[256];
    SceUID fd = sceIoOpen(DATA_PATH "cfg.txt", SCE_O_RDONLY, 0);
    if (fd < 0)
        return;
    int n = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (n <= 0)
        return;
    buf[n] = 0;
    if (strstr(buf, "noaudio"))
        g_cfg_noaudio = 1;
    if (strstr(buf, "noblit"))
        g_cfg_noblit = 1;
    /* "noaudio" contains "audio": only enable audio when noaudio is absent */
    if (!g_cfg_noaudio && strstr(buf, "audio"))
        g_cfg_audio = 1;
    if (strstr(buf, "fill"))
        g_cfg_fill = 1;
    if (strstr(buf, "clearmag"))
        g_cfg_clearmag = 1;
    if (strstr(buf, "magic"))
        g_cfg_magic = 1;
    if (strstr(buf, "alog"))
        g_cfg_alog = 1;
    if (strstr(buf, "alogall"))
        g_cfg_alog_all = 1;
    if (strstr(buf, "quad"))
        g_cfg_quad = 1;
    if (strstr(buf, "dump"))
        g_cfg_dump = 1;
}

static volatile int g_progress;
static volatile int g_ticks;
static volatile int g_spot;                 /* last hook the main thread entered (watchdog samples) */
static unsigned long long g_log_wr_us;     /* time spent in sceIoWrite for log flushes */
static unsigned g_log_wr_n;

/* stutter probes for the deferred save path (read by watchdog / slowframe) */
static volatile unsigned g_sv_enq_n, g_sv_merge_n, g_sv_qfull, g_svw_n;
static volatile unsigned long long g_sv_enq_us, g_svw_us, g_svw_open_us, g_svw_wr_us, g_svw_cl_us;
static volatile unsigned long long g_svw_max_us, g_svw_lat_max_us;

static void mark_step(int step) { g_progress = step; g_ticks++; }

static int watchdog_thread(SceSize args, void *argp) {
    (void) args; (void) argp;
    int last = -1, stuck = 0;
    for (;;) {
        sceKernelDelayThread(2000000);
        char b[384]; int k = 0;
        k = log_add(b, k, "watchdog step=", (unsigned) g_progress);
        if (g_frames || vgl_swap_count) {
            SceKernelFreeMemorySizeInfo fi;
            fi.size = sizeof(fi);
            sceKernelGetFreeMemorySize(&fi);
            k = log_add(b, k, " fr=", (unsigned) g_frames);
            k = log_add(b, k, " swap=", (unsigned) vgl_swap_count);
            k = log_add(b, k, " mem=", (unsigned) (fi.size_user / (1024 * 1024)));
            k = log_add(b, k, " cdram=", (unsigned) (fi.size_cdram / (1024 * 1024)));
            k = log_add(b, k, " scn=", (unsigned) g_scene_calls);
            k = log_add(b, k, " beg=", (unsigned) g_scene_begins);
            k = log_add(b, k, " spot=", (unsigned) g_spot);
            k = log_add(b, k, " logio=", (unsigned) (g_log_wr_us / 1000ull));
            k = log_add(b, k, " logn=", (unsigned) g_log_wr_n);
            k = log_add(b, k, " save=", (unsigned) g_sv_enq_n);
            k = log_add(b, k, " qf=", (unsigned) g_sv_qfull);
            k = log_add(b, k, " swr=", (unsigned) g_svw_n);
            k = log_add(b, k, " swms=", (unsigned) (g_svw_us / 1000ull));
            k = log_add(b, k, " swmax=", (unsigned) (g_svw_max_us / 1000ull));
            k = log_add(b, k, " swlat=", (unsigned) (g_svw_lat_max_us / 1000ull));
            k = log_add(b, k, " gc=", (unsigned) g_gc_n);
            k = log_add(b, k, " gcms=", (unsigned) (g_gc_us / 1000ull));
            k = log_add(b, k, " gcf=", (unsigned) g_gcf_n);
            k = log_add(b, k, " gcfms=", (unsigned) (g_gcf_us / 1000ull));
            k = log_add(b, k, " gclr=", (unsigned) g_gcf_lr);
            k = log_add(b, k, " gcm=", (unsigned) g_gcf_mode);
            k = log_add(b, k, " gcfg=", (unsigned) g_gcf_flag);
        }
        b[k] = 0;
        stage_log(b);

        /* The main thread runs the engine, so a step that never advances for
           60 seconds (30 ticks of the 2s loop) means it is stuck. Force a crash so the Vita writes a
           core dump -- the dump contains every thread's PC, which tells us
           exactly where the main thread is spinning. */
        /* vitaGL's GLSL preprocessor is slow rather than stuck on big
           shaders, so give it a minute before we give up. */
        if (g_ticks == last) {
            ++stuck;
            if (stuck % 5 == 0 && stuck < 30) {
                char m[48]; int q = 0;
                const char *t = "watchdog: waiting, 10s tick "; while (*t) m[q++] = *t++;
                char dd[8]; int n = 0; unsigned w = (unsigned) (stuck / 5);
                if (!w) dd[n++] = '0';
                while (w) { dd[n++] = (char) ('0' + w % 10); w /= 10; }
                while (n) m[q++] = dd[--n];
                m[q] = 0;
                stage_log(m);
            }
            if (stuck >= 30) {
                stage_log("watchdog: main thread stuck 60s, forcing core dump");
                stage_log_flush();
        sc_gl_trace_dump(trace_emit);
                *(volatile unsigned *) 0 = 0;
            }
        } else {
            last = g_ticks;
            stuck = 0;
        }
    }
    return 0;
}

/* Interactive debugger needs sockets and a worker thread; both are stubs
   here, and it is useless on Vita. Skip it entirely. */
static unsigned hk_debugger_fn(void *self, unsigned port) {
    (void) self;
    log_dec("hook: enableDebugger skipped, port=", (int) port);
    mark_step(30);
    return 0;
}

static int hk_runscript_fn(void *self, const char *path) {
    char b[180]; int k = 0;
    const char *t = "hook: runScript path="; while (*t) b[k++] = *t++;
    if (path) { for (const char *q = path; *q && k < 140; q++) b[k++] = *q; }
    else { b[k++]='N'; b[k++]='U'; b[k++]='L'; b[k++]='L'; }
    b[k] = 0;
    stage_log(b);
    mark_step(50);

    h_unpatch(&hk_runscript);
    int r = ((int (*)(void *, const char *)) hk_runscript.addr)(self, path);
    h_repatch(&hk_runscript);
    mark_step(90);
    log_dec("hook: runScript returned", r);
    return r;
}


/* ------------------------------------------------------------------ */
/* first-frame tracing (Label rendering hangs somewhere)               */
/* ------------------------------------------------------------------ */
void vglinit_log(const char *tag, int val) {
    char b[96]; int k = 0;
    const char *t = "vgl: "; while (*t) b[k++] = *t++;
    for (const char *q = tag; *q && k < 70; ++q) b[k++] = *q;
    b[k++] = '=';
    unsigned v = (unsigned) val; char d[12]; int m = 0;
    if (!v) d[m++] = '0';
    while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
    while (m) b[k++] = d[--m];
    b[k] = 0;
    stage_log(b);
}

void sc_gl_trace_dump(void (*emit)(const char *line));

static void trace_emit(const char *line) { stage_log(line); }

void sc_log_line(const char *msg) {
    if (msg && msg[0]) stage_log(msg);
}

void sc_terminate_log(const char *msg) {
    if (msg) stage_log(msg);
}

extern unsigned vgl_degraded_draws;
extern unsigned dsh_draw_count(void);
extern unsigned dsh_draw_verts(void);

#define TRACE_HOOK(name, rettype, arglist, callargs, tag)               \
static rettype name arglist {                                           \
    char tb[64]; int tk = 0;                                            \
    const char *tt = tag; while (*tt) tb[tk++] = *tt;                   \
    tb[tk] = 0;                                                         \
    stage_log(tb);                                                      \
    mark_step(g_progress);                                              \
    h_unpatch(&name##_h);                                               \
    rettype r = ((rettype (*)()) name##_h.addr) callargs;               \
    h_repatch(&name##_h);                                               \
    tt = tag; tk = 0; while (*tt) tb[tk++] = *tt;                       \
    tb[tk++] = ' '; tb[tk++] = 'o'; tb[tk++] = 'k'; tb[tk] = 0;         \
    stage_log(tb);                                                      \
    return r;                                                           \
}

/* Label::visit(Renderer*, const Mat4&, uint32) */
static so_hook hk_lvisit_h;
static int g_labelvisits;

static void hk_lvisit_fn(void *a, void *b, void *c, unsigned d) {
    ++g_labelvisits;
    mark_step(g_progress);
    h_unpatch(&hk_lvisit_h);
    ((void (*)(void *, void *, void *, unsigned)) hk_lvisit_h.addr)(a, b, c, d);
    h_repatch(&hk_lvisit_h);
    if ((g_labelvisits % 200) == 1)
        log_dec("trace: Label::visit count", g_labelvisits);
}

/* Label::draw(Renderer*, const Mat4&, uint32) */
static so_hook hk_ldraw_h;
static void hk_ldraw_fn(void *a, void *b, void *c, unsigned d) {
    mark_step(g_progress);
    h_unpatch(&hk_ldraw_h);
    ((void (*)(void *, void *, void *, unsigned)) hk_ldraw_h.addr)(a, b, c, d);
    h_repatch(&hk_ldraw_h);
}

/* Label::updateContent() -- text layout, font atlas creation */
static so_hook hk_lupdate_h;
static void hk_lupdate_fn(void *a) {
    stage_log("trace: Label::updateContent enter");
    mark_step(g_progress);
    h_unpatch(&hk_lupdate_h);
    ((void (*)(void *)) hk_lupdate_h.addr)(a);
    h_repatch(&hk_lupdate_h);
    stage_log("trace: Label::updateContent exit");
}

/* FontAtlas::prepareLetterDefinitions(const std::u16string&) */
static so_hook hk_atlas_h;
static void hk_atlas_fn(void *a, void *b) {
    stage_log("trace: FontAtlas::prepareLetterDefinitions enter");
    mark_step(g_progress);
    h_unpatch(&hk_atlas_h);
    ((void (*)(void *, void *)) hk_atlas_h.addr)(a, b);
    h_repatch(&hk_atlas_h);
    stage_log("trace: FontAtlas::prepareLetterDefinitions exit");
}

/* Director::mainLoop() -- proves the engine reached its frame pump */
static so_hook hk_mainloop_h;
static unsigned g_mainloops;
static void hk_mainloop_fn(void *a) {
    ++g_mainloops;
    if (g_mainloops == 1)
        stage_log("trace: mainLoop ENTER");
    else if (g_mainloops == 2)
        stage_log("trace: mainLoop 2nd");
    h_unpatch(&hk_mainloop_h);
    ((void (*)(void *)) hk_mainloop_h.addr)(a);
    h_repatch(&hk_mainloop_h);
}

/* cocos2d::GL::useProgram(unsigned) -- engine side program binding */
static so_hook hk_useprog_h;
static unsigned g_useprog;
static void hk_useprog_fn(void *self, unsigned program) {
    ++g_useprog;
    if (g_useprog < 8)
        log_dec("trace: GL::useProgram id", (int) program);
    h_unpatch(&hk_useprog_h);
    ((void (*)(void *, unsigned)) hk_useprog_h.addr)(self, program);
    h_repatch(&hk_useprog_h);
}

/* Director::pause()/resume() -- a paused director stops drawing */
static so_hook hk_pause_h, hk_resume_h;
static unsigned g_pauses, g_resumes;

static void hk_pause_fn(void *a) {
    ++g_pauses;
    log_dec("trace: Director::pause", (int) g_pauses);
    h_unpatch(&hk_pause_h);
    ((void (*)(void *)) hk_pause_h.addr)(a);
    h_repatch(&hk_pause_h);
}

static void hk_resume_fn(void *a) {
    ++g_resumes;
    log_dec("trace: Director::resume", (int) g_resumes);
    h_unpatch(&hk_resume_h);
    ((void (*)(void *)) hk_resume_h.addr)(a);
    h_repatch(&hk_resume_h);
}

/* Director::drawScene() -- frame counter */
static so_hook hk_drawscene_h;
static void drop_hot_hooks(void) {
    if (hk_lvisit_h.addr) h_unpatch(&hk_lvisit_h);
    if (hk_ldraw_h.addr) h_unpatch(&hk_ldraw_h);
    if (hk_lupdate_h.addr) h_unpatch(&hk_lupdate_h);
    if (hk_atlas_h.addr) h_unpatch(&hk_atlas_h);
    if (hk_useprog_h.addr) h_unpatch(&hk_useprog_h);
    if (hk_addimage.addr) h_unpatch(&hk_addimage);
    if (hk_setstring.addr) h_unpatch(&hk_setstring);
}

static unsigned long long g_render_acc; static unsigned g_render_n;
static void hk_drawscene_fn(void *a) {
    ++g_frames;
    static unsigned long long _prof_tend, _prof_acc_ds, _prof_acc_gap;
    static unsigned _prof_n;
    unsigned long long _prof_t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    if (_prof_tend) _prof_acc_gap += _prof_t0 - _prof_tend;
    {
        /* inside the frame, with a valid viewport and an active scene */
        extern int g_cfg_clearmag;
        /* force no depth: if the depth surface is invalid every fragment is
           rejected and the screen stays black without any error */
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_STENCIL_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        {
            static int once;
            if (!once) { once = 1; extern void vglinit_log(const char*, int); vglinit_log("depthtest disabled", 1); }
        }
        if (g_cfg_clearmag) {
            glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    }
    if ((g_frames % 10) == 1) {
        /* report real frame rate: frames drawn over the last 10 */
        static unsigned long long last_us;
        unsigned long long now_us = (unsigned long long) sceKernelGetProcessTimeWide();
        char b[160]; int k = 0;
        const char *t = "trace: frame "; while (*t) b[k++] = *t++;
        unsigned v = (unsigned) g_frames; char d[12]; int m = 0;
        if (!v) d[m++] = '0';
        while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
        while (m) b[k++] = d[--m];
        if (last_us) {
            unsigned long long dt = now_us - last_us;
            unsigned fps10 = dt ? (unsigned) ((10ull * 1000000ull) / dt) : 0;
            t = " fps~"; while (*t) b[k++] = *t++;
            v = fps10; m = 0;
            if (!v) d[m++] = '0';
            while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
            while (m) b[k++] = d[--m];
            b[k++] = '.'; b[k++] = '0';
        }
        {
            static unsigned last_draws;
            unsigned dr = dsh_draw_count();
            unsigned per_frame = (dr - last_draws) / 10;
            last_draws = dr;
            t = " draws/f="; while (*t) b[k++] = *t++;
            v = per_frame; m = 0;
            if (!v) d[m++] = '0';
            while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
            while (m) b[k++] = d[--m];
            t = " skipped="; while (*t) b[k++] = *t++;
            { unsigned v4 = vgl_degraded_draws; int m4 = 0; char d4[12];
              if (!v4) d4[m4++] = '0';
              while (v4) { d4[m4++] = (char)('0' + v4 % 10); v4 /= 10; }
              while (m4) b[k++] = d4[--m4]; }
            t = " swaps/f="; while (*t) b[k++] = *t++;
            {
                static unsigned last_swaps;
                unsigned sw = vgl_swap_count;
                unsigned per = sw - last_swaps;
                last_swaps = sw;
                v = per; m = 0;
                if (!v) d[m++] = '0';
                while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
                while (m) b[k++] = d[--m];
            }
            t = " verts="; while (*t) b[k++] = *t++;
            v = dsh_draw_verts(); m = 0;
            if (!v) d[m++] = '0';
            while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
            while (m) b[k++] = d[--m];
        }
        b[k] = 0;
        last_us = now_us;
        stage_log(b);
    }
    mark_step(g_progress);
    h_unpatch(&hk_drawscene_h);
    unsigned long long _prof_t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    ((void (*)(void *)) hk_drawscene_h.addr)(a);
    h_repatch(&hk_drawscene_h);
    unsigned long long _prof_t2 = (unsigned long long) sceKernelGetProcessTimeWide();
    _prof_acc_ds += _prof_t2 - _prof_t1;
    _prof_tend = _prof_t2;
    if (++_prof_n >= 60) {
        vglinit_log("prof drawscene us", (int) (_prof_acc_ds / 60));
        vglinit_log("prof gap us", (int) (_prof_acc_gap / 60));
        { extern unsigned frame_profiler_cnt, ffp_draw_profiler_cnt, ffp_reload_profiler_cnt, shaders_draw_profiler_cnt, ffp_draw_cnt, shaders_draw_cnt;
          vglinit_log("vglprof frame", (int) frame_profiler_cnt);
          vglinit_log("vglprof ffpdraw", (int) ffp_draw_profiler_cnt);
          vglinit_log("vglprof ffpreload", (int) ffp_reload_profiler_cnt);
          vglinit_log("vglprof shdraw", (int) shaders_draw_profiler_cnt);
          vglinit_log("vglprof ffpcnt", (int) ffp_draw_cnt);
          vglinit_log("vglprof shcnt", (int) shaders_draw_cnt); }
        if (g_render_n) { vglinit_log("prof render us", (int) (g_render_acc / g_render_n)); g_render_acc = 0; g_render_n = 0; }
        _prof_acc_ds = 0; _prof_acc_gap = 0; _prof_n = 0;
    }
}


/* count texture loads so a black screen can be told apart from an empty scene */
static so_hook hk_addimage;
static unsigned g_textures;

static void *hk_addimage_fn(void *self, const void *pathref) {
    mark_step(g_progress);
    h_unpatch(&hk_addimage);
    void *r = ((void *(*)(void *, const void *)) hk_addimage.addr)(self, pathref);
    h_repatch(&hk_addimage);
    ++g_textures;
    if ((g_textures % 20) == 1) {
        char b[180]; int k = 0;
        const char *t = "trace: texture #"; while (*t) b[k++] = *t++;
        unsigned v = g_textures; char d[12]; int m = 0;
        if (!v) d[m++] = '0';
        while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
        while (m) b[k++] = d[--m];
        t = " path="; while (*t) b[k++] = *t++;
        const char *pth = pathref ? *(const char *const *) pathref : 0;
        if (pth) { for (const char *q = pth; *q && k < 170; q++) b[k++] = *q; }
        else { b[k++]='?'; }
        b[k] = 0;
        stage_log(b);
    }
    return r;
}


/* Log the text of every Label the game sets: with broken text rendering this
   is the only way to see what the game is actually trying to display. */
static so_hook hk_setstring;
static so_hook hk_fontcreate;
static so_hook hk_fontttf;
static so_hook hk_renderer_render;

static void hk_setstring_fn(void *self, const void *strref) {
    mark_step(g_progress);
    const char *str = strref ? *(const char *const *) strref : 0;
    if (str && str[0]) {
        char b[200]; int k = 0;
        const char *t = "LABEL: "; while (*t) b[k++] = *t++;
        for (const char *q = str; *q && k < 190; q++) {
            char ch = *q;
            if (ch == '\n' || ch == '\r' || ch == '\t') b[k++] = ' ';
            else b[k++] = ch;
        }
        b[k] = 0;
        stage_log(b);
    }
    h_unpatch(&hk_setstring);
    ((void (*)(void *, const void *)) hk_setstring.addr)(self, strref);
    h_repatch(&hk_setstring);
}


static void hk_renderer_render_fn(void *self) {
    unsigned long long t0 = sceKernelGetProcessTimeWide();
    h_unpatch(&hk_renderer_render);
    ((void (*)(void *)) hk_renderer_render.addr)(self);
    h_repatch(&hk_renderer_render);
    g_render_acc += (unsigned long long) sceKernelGetProcessTimeWide() - t0;
    ++g_render_n;
}

/* switch system-font Labels to TTF before their first layout */
static so_hook hk_ttfswitch;

static void hk_ttfswitch_fn(void *self) {
    g_spot = 1;
    unsigned long long _t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    char *p = (char *) self;
    void *fa = *(void **) (p + 0x290);
    if (!fa) {
        static void (*cfgctor)(void *, const void *, float, const int *, const char *, int, int);
        static void (*setcfg)(void *, const void *);
        static void (*cfgdtor)(void *);
        if (!setcfg) {
            cfgctor = (void (*)(void *, const void *, float, const int *, const char *, int, int)) so_symbol(&so_mod, "_ZN7cocos2d10_ttfConfigC1ERKSsfRKNS_15GlyphCollectionEPKcbi");
            setcfg = (void (*)(void *, const void *)) so_symbol(&so_mod, "_ZN7cocos2d5Label12setTTFConfigERKNS_10_ttfConfigE");
            cfgdtor = (void (*)(void *)) so_symbol(&so_mod, "_ZN7cocos2d10_ttfConfigD1Ev");
        }
        if (cfgctor && setcfg) {
            unsigned char cfg[32]; int glyph = 0;
            float sz = *(float *) (p + 0x284); if (sz <= 0) sz = 12.0f; if (sz >= 36.0f) sz *= 0.45f;
            int outline = 0;
            if (*(int *) (p + 0x31c) == 1) outline = (int) *(float *) (p + 0x320);
            memset(cfg, 0, sizeof(cfg));
            cfgctor(cfg, p + 0x280, sz, &glyph, 0, 0, outline);
            setcfg(self, cfg);
            if (cfgdtor) cfgdtor(cfg);
        }
    }
    unsigned long long _t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    h_unpatch(&hk_ttfswitch);
    ((void (*)(void *)) hk_ttfswitch.addr)(self);
    h_repatch(&hk_ttfswitch);
    { unsigned long long _t2 = (unsigned long long) sceKernelGetProcessTimeWide();
      unsigned _ms = (unsigned) ((_t2 - _t0) / 1000ull);
      /* the 78ms blocks in the 03:32 log were made of sub-30ms updateContent
         calls; >=8ms shows them, split into our TTF-switch part and the
         original updateContent (glyph/atlas work) */
      if (_ms >= 8) {
          vglinit_log("LabelUpd ms", (int) _ms);
          vglinit_log("LabelUpd cfg ms", (int) ((_t1 - _t0) / 1000ull));
          vglinit_log("LabelUpd upd ms", (int) ((_t2 - _t1) / 1000ull));
      }
      if (_ms >= 30) vglinit_log("LabelUpd slow ms", (int) _ms); }

    { static void (*_getstr)(void *, void *); static float (*_getx)(void *); static float (*_gety)(void *); static void (*_setpos)(void *, float, float); /* digit_shift */
      if (!_getstr) { _getstr = (void (*)(void *, void *)) so_symbol(&so_mod, "_ZNK7cocos2d5Label9getStringEv"); _getx = (float (*)(void *)) so_symbol(&so_mod, "_ZNK7cocos2d4Node12getPositionXEv"); _gety = (float (*)(void *)) so_symbol(&so_mod, "_ZNK7cocos2d4Node12getPositionYEv"); _setpos = (void (*)(void *, float, float)) so_symbol(&so_mod, "_ZN7cocos2d4Node11setPositionEff"); }
      if (_getstr && _getx && _gety && _setpos) { char _sb[8]; memset(_sb, 0, 8); _getstr(_sb, self); char *_cs = *(char **) _sb; if (_cs) { int _l = 0, _dig = 1; while (_cs[_l]) { if (_cs[_l] < '0' || _cs[_l] > '9') _dig = 0; _l++; } if (_dig && _l > 0 && _l <= 3) { float _x = _getx(self), _y = _gety(self); static int _dn; if (_dn < 12) { ++_dn; vglinit_log("digitshift x", (int) (_x * 10)); vglinit_log("digitshift y", (int) (_y * 10)); } _setpos(self, _x - 4.0f, _y); } } }
    }
}

static void *hk_fontttf_fn(void *cfg) {
    g_spot = 3;
    const char *s = cfg ? *(const char *const *) cfg : 0;
    { static int _cfglog;
      if (s && _cfglog < 24) {
        ++_cfglog;
        char b[160]; int k = 0;
        const char *t = "FONTCFG: "; while (*t) b[k++] = *t++;
        for (const char *q = s; *q && k < 150; ++q) b[k++] = *q;
        b[k] = 0; stage_log(b);
      } }
    unsigned long long _t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    h_unpatch(&hk_fontttf);
    void *r = ((void *(*)(void *)) hk_fontttf.addr)(cfg);
    h_repatch(&hk_fontttf);
    { unsigned _ms = (unsigned) ((sceKernelGetProcessTimeWide() - _t0) / 1000ull);
      if (_ms >= 2) vglinit_log("FONTCFG ms", (int) _ms); }
    return r;
}

static void *hk_fontcreate_fn(void *self, const void *nameref, float size) {
    g_spot = 2;
    const char *s = nameref ? *(const char *const *) nameref : 0;
    if (s) {
        char b[128]; int k = 0;
        const char *t = "FONT create: "; while (*t) b[k++] = *t++;
        for (const char *q = s; *q && k < 118; ++q) b[k++] = *q;
        b[k] = 0; stage_log(b);
    }
    unsigned long long _t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    h_unpatch(&hk_fontcreate);
    void *r = ((void *(*)(void *, const void *, float)) hk_fontcreate.addr)(self, nameref, size);
    h_repatch(&hk_fontcreate);
    { unsigned _ms = (unsigned) ((sceKernelGetProcessTimeWide() - _t0) / 1000ull);
      if (_ms >= 2) { vglinit_log("FONTcreate ms", (int) _ms); vglinit_log("FONTcreate sz10", (int) (size * 10.0f)); } }
    return r;
}

/* ---- sound effects off, music kept --------------------------------------
   The game plays all sfx through cocos2d::experimental::AudioEngine::play2d
   (vee.Audio uses jsb.AudioEngine).  Small files go through preloadEffect /
   AudioDecoderSLES which fails in this port and makes getAudioPlayer() wait
   its full 2s timeout every time -> stutter.  Keep only music (bgm_*.mp3 and
   outGame_menu_levelSelect.mp3), drop everything else. */
static so_hook hk_ae_play2d, hk_ae_preload;

static int hk_ae_keep_music(const void *pathref)
{
    const char *p = pathref ? *(const char *const *) pathref : 0;
    if (!p) return 0;
    return (strstr(p, "bgm") != 0) || (strstr(p, "levelSelect") != 0);
}

static int hk_ae_play2d_fn(const void *pathref, int loop, float vol, const void *prof)
{
    g_spot = 5;
    if (!hk_ae_keep_music(pathref)) return -1;
    h_unpatch(&hk_ae_play2d);
    int r = ((int (*)(const void *, int, float, const void *)) hk_ae_play2d.addr)(pathref, loop, vol, prof);
    h_repatch(&hk_ae_play2d);
    return r;
}

static void hk_ae_preload_fn(const void *pathref, const void *cb)
{
    if (!hk_ae_keep_music(pathref)) return;
    h_unpatch(&hk_ae_preload);
    ((void (*)(const void *, const void *)) hk_ae_preload.addr)(pathref, cb);
    h_repatch(&hk_ae_preload);
}

/* coarse per-frame probes (same as earlier builds): time Scheduler::update and
   ActionManager::update per 10 s block.  NOTE ActionManager is called from
   inside Scheduler::update (scheduleUpdate<ActionManager>), so act is a subset. */
static so_hook hk_act, hk_schd;
static volatile unsigned long long g_act_us, g_schd_us;
static volatile unsigned g_act_n, g_schd_n;
static void *g_am_self;
static unsigned g_am_ne, g_am_na;     /* element / action count at last AM update */

static void hk_act_fn(void *self, float dt)
{
    g_am_self = self;
    {   /* snapshot element/action counts at the start of this update (cheap:
           ~100-200 list nodes), reported as ne=/na= on slowframe/hit33 */
        void *e = *(void **) ((char *) self + 0x20);
        unsigned elems = 0, acts = 0;
        while (e && elems < 40000) {
            void *arr = *(void **) e;
            unsigned n = arr ? *(unsigned *) arr : 0;
            elems++;
            if (n < 200000) acts += n;
            e = *(void **) ((char *) e + 28);
        }
        g_am_ne = elems; g_am_na = acts;
    }
    h_unpatch(&hk_act);
    unsigned long long t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    ((void (*)(void *, float)) hk_act.addr)(self, dt);
    unsigned long long t2 = (unsigned long long) sceKernelGetProcessTimeWide();
    h_repatch(&hk_act);
    g_act_us += t2 - t1; g_act_n++;
}

static so_hook hk_tts;
static volatile unsigned g_tts_n;

/* ---- per-wrapper attribution for TimerTargetSelector triggers -----------
   Only timers whose selector is JSScheduleWrapper::scheduleFunc are recorded.
   For every distinct wrapper (the timer's target, [self+0x3c]) we keep the
   call count and time, and once per wrapper try to read the JS callback's
   `this` object: JS_GetClass(obj)->name and obj.constructor's function name.
   The top 4 (by time in the current 10 s block) are logged after "prof tts n". */
#define TTS_WR_MAX 32
static struct { void *wr; unsigned n; unsigned long long us;
                unsigned bn; unsigned long long bus;
                char cls[32]; char ctor[48]; unsigned vt; char src[8]; } g_ttsw[TTS_WR_MAX];
static int g_ttsw_n;

static void ttsw_probe(void *wr, int idx)
{
    typedef void (*gthis_t)(void *, void *);
    typedef void *(*obj_t)(const void *);
    typedef void *(*cls_t)(void *);
    typedef void *(*getprop_t)(void *, void *, const char *, void *);
    typedef void *(*fnid_t)(void *);
    typedef char *(*enc_t)(void *, void *);
    static gthis_t p_this; static obj_t p_obj; static cls_t p_cls;
    static getprop_t p_getprop; static fnid_t p_fnid; static enc_t p_enc;
    static void *p_cx; static void *p_getcx; static void *p_inst;
    static void *(*p_pure)(void *);
    if (!p_pure) p_pure = (void *(*)(void *)) so_symbol(&so_mod, "_ZN17JSScheduleWrapper15getPureJSTargetEv");
    if (!p_this) p_this = (gthis_t) so_symbol(&so_mod, "_ZNK17JSCallbackWrapper17getJSCallbackThisEv");
    if (!p_obj) p_obj = (obj_t) so_symbol(&so_mod, "_ZNK2JS5Value14toObjectOrNullEv");
    if (!p_cls) p_cls = (cls_t) so_symbol(&so_mod, "_Z11JS_GetClassP8JSObject");
    if (!p_getprop) p_getprop = (getprop_t) so_symbol(&so_mod, "_Z14JS_GetPropertyP9JSContextN2JS6HandleIP8JSObjectEEPKcNS1_13MutableHandleINS1_5ValueEEE");
    if (!p_fnid) p_fnid = (fnid_t) so_symbol(&so_mod, "_Z16JS_GetFunctionIdP10JSFunction");
    if (!p_enc) p_enc = (enc_t) so_symbol(&so_mod, "_Z15JS_EncodeStringP9JSContextP8JSString");
    if (!p_getcx) p_getcx = (void *) so_symbol(&so_mod, "_ZN13ScriptingCore16getGlobalContextEv");
    if (!p_inst) p_inst = (void *) so_symbol(&so_mod, "_ZN13ScriptingCore11getInstanceEv");
    if (!p_cx && p_getcx && p_inst)
        p_cx = ((void *(*)(void *)) p_getcx)(((void *(*)(void)) p_inst)());
    { static int _once = 0;
      if (!_once) { _once = 1;
          vglinit_log("prof tts sym this", (int) (uintptr_t) p_this);
          vglinit_log("prof tts sym obj", (int) (uintptr_t) p_obj);
          vglinit_log("prof tts sym cls", (int) (uintptr_t) p_cls);
          vglinit_log("prof tts sym pure", (int) (uintptr_t) p_pure);
          vglinit_log("prof tts sym cx", (int) (uintptr_t) p_cx);
      }
    }
    if (!p_this || !p_obj || !p_cls) return;
    {
        unsigned int v[2] = {0, 0};
        void *obj;
        const char *src = "this";
        p_this(v, wr);
        obj = p_obj(v);
        if (!obj && p_pure) {
            void *po = p_pure(wr);
            if ((uintptr_t) po >= 0x81000000u && (uintptr_t) po < 0x90000000u) { obj = po; src = "pure"; }
        }
        { void *ref = *(void **) ((char *) wr + 0x80);
          g_ttsw[idx].vt = ref ? (unsigned) (uintptr_t) (*(void **) ref) : 0; }
        { int i = 0; while (src[i] && i < 7) { g_ttsw[idx].src[i] = src[i]; i++; } g_ttsw[idx].src[i] = 0; }
        if (obj) {
            void *kl = p_cls(obj);
            if (kl) {
                const char *cn = *(const char **) kl;
                if (cn) { int i = 0; while (cn[i] && i < 31) { g_ttsw[idx].cls[i] = cn[i]; i++; } g_ttsw[idx].cls[i] = 0; }
            }
            if (p_getprop && p_fnid && p_enc && p_cx) {
                void *objv = obj;
                unsigned int v2[2] = {0, 0};
                if (p_getprop(p_cx, &objv, "constructor", v2)) {
                    void *ctor = p_obj(v2);
                    if (ctor) {
                        void *sid = p_fnid(ctor);
                        if (sid) {
                            char *s = p_enc(p_cx, sid);
                            if (s) { int i = 0; while (s[i] && i < 47) { g_ttsw[idx].ctor[i] = s[i]; i++; } g_ttsw[idx].ctor[i] = 0; }
                        }
                    }
                }
            }
        }
    }
}

static void ttsw_log(void)
{
    int top[4] = { -1, -1, -1, -1 };
    int i, j, k;
    for (i = 0; i < g_ttsw_n; i++) {
        unsigned long long d = g_ttsw[i].us - g_ttsw[i].bus;
        for (j = 0; j < 4; j++) {
            if (top[j] < 0 || d > (g_ttsw[top[j]].us - g_ttsw[top[j]].bus)) {
                for (k = 3; k > j; --k) top[k] = top[k-1];
                top[j] = i; break;
            }
        }
    }
    for (j = 0; j < 4; j++) {
        char b[208]; int m = 0;
        unsigned v; char d[12]; int q;
        const char *t; const char *s;
        if (top[j] < 0) break;
        i = top[j];
        t = "vgl: prof tts w"; while (*t) b[m++] = *t++;
        b[m++] = (char) ('0' + j);
        t = " us="; while (*t) b[m++] = *t++;
        v = (unsigned) (g_ttsw[i].us - g_ttsw[i].bus);
        q = 0; if (!v) d[q++] = '0'; while (v) { d[q++] = (char) ('0' + v % 10); v /= 10; } while (q) b[m++] = d[--q];
        t = " n="; while (*t) b[m++] = *t++;
        v = g_ttsw[i].n - g_ttsw[i].bn;
        q = 0; if (!v) d[q++] = '0'; while (v) { d[q++] = (char) ('0' + v % 10); v /= 10; } while (q) b[m++] = d[--q];
        t = " cls="; while (*t) b[m++] = *t++;
        s = g_ttsw[i].cls; while (*s && m < 130) b[m++] = *s++;
        t = " ctor="; while (*t) b[m++] = *t++;
        s = g_ttsw[i].ctor; while (*s && m < 148) b[m++] = *s++;
        t = " vt="; while (*t) b[m++] = *t++;
        { const char *hx = "0123456789abcdef"; unsigned vv = g_ttsw[i].vt; int sh;
          b[m++] = '0'; b[m++] = 'x';
          for (sh = 28; sh >= 0; sh -= 4) b[m++] = hx[(vv >> sh) & 15]; }
        t = " src="; while (*t) b[m++] = *t++;
        s = g_ttsw[i].src; while (*s && m < 200) b[m++] = *s++;
        b[m] = 0;
        sc_log_line(b);
        g_ttsw[i].bn = g_ttsw[i].n; g_ttsw[i].bus = g_ttsw[i].us;
    }
}

static void hk_tts_fn(void *self, float dt)
{
    void *wr = 0;
    unsigned sel = *(unsigned *) ((char *) self + 0x40);
    unsigned flg = *(unsigned *) ((char *) self + 0x44);
    if ((flg & 1u) == 0 && sel == (unsigned) ((uintptr_t) so_mod.load_addr + 0x168b424u))
        wr = *(void **) ((char *) self + 0x3c);
    g_tts_n++;
    {
        unsigned long long t1 = (unsigned long long) sceKernelGetProcessTimeWide();
        h_unpatch(&hk_tts);
        ((void (*)(void *, float)) hk_tts.addr)(self, dt);
        h_repatch(&hk_tts);
        if (wr) {
            unsigned long long t2 = (unsigned long long) sceKernelGetProcessTimeWide();
            int i;
            for (i = 0; i < g_ttsw_n; i++) if (g_ttsw[i].wr == wr) break;
            if (i == g_ttsw_n) {
                if (i >= TTS_WR_MAX) return;
                g_ttsw[i].wr = wr; g_ttsw[i].n = 0; g_ttsw[i].us = 0;
                g_ttsw[i].bn = 0; g_ttsw[i].bus = 0;
                g_ttsw[i].cls[0] = 0; g_ttsw[i].ctor[0] = 0;
                g_ttsw_n++;
                ttsw_probe(wr, i);
            }
            g_ttsw[i].n++;
            g_ttsw[i].us += t2 - t1;
        }
    }
}

/* ---- fast replacement for cocos2d::Sequence::update (so+0x1acf0a8) --------
   The CCB timelines are long Sequence trees (DelayTime + CCBSetSpriteFrame
   leaves).  The stock update is a -O0 soft-float build: every node of the walk
   costs ~200 instructions + several __aeabi_* calls + a sendUpdateEventToScript
   call even when no script handler exists.  This is a 1:1 faithful
   re-implementation with VFP float ops and the script check inlined, so the
   tree walk is cheaper without changing animation semantics.
   Offsets: +0x28 _target, +0x34 script event kind, +0x44 _actions[0],
   +0x48 _actions[1], +0x4c _split, +0x50 _last.
   vtable: +0x14 isDone, +0x18 startWithTarget, +0x1c stop, +0x24 update. */
static so_hook hk_seq_upd;
static uintptr_t p_seq_send_ev;
static uintptr_t p_jsb_proxy;   /* _Z20jsb_get_native_proxyPv (unordered_map lookup) */
static unsigned g_seq_ev_call, g_seq_ev_skip;
/* NOTE: field +0x34 is the script engine type ID (ScriptingCore::getScriptType
   returns 2), so it is 2 for EVERY action in this build.  The real "has a
   script update handler" test inside sendActionEventToJSE/handleActionEvent is
   jsb_get_native_proxy(action) != 0.  Check that directly and only forward to
   the stock sendUpdateEventToScript when a JS wrapper actually exists. */
static so_hook hk_sendev;
static volatile unsigned g_su_n, g_su_skip, g_su_proxy;
static volatile unsigned long long g_su_us;
/* fast replacement for ActionInterval::sendUpdateEventToScript (0x1ace308).
   Called by stock ActionInterval::step for EVERY top-level action every frame
   (outside g_seq_top_us, i.e. inside "rest").  Original:
     if (this+0x34 != 2) return 0;
     return sendActionEventToJSE(action, 0, &dt) -> ScriptEngineManager ->
       ScriptingCore::sendEvent (JSAutoCompartment) -> handleActionEvent ->
       jsb_get_native_proxy(action) == 0 ? return 0 : JS dispatch.
   Since no action carries a JS wrapper (prof seq ev call == 0 every run), the
   result is always 0; check the proxy directly and skip the JS event plumbing.
   If a proxy ever exists, fall back to the real function via unpatch/repatch. */
static int fast_send_ev(void *self, float t, void *action)
{
    g_su_n++;
    if (p_jsb_proxy && *(int *) ((char *) self + 0x34) == 2
        && !((void *(*)(void *)) p_jsb_proxy)(action)) {
        g_su_skip++;
        return 0;
    }
    g_su_proxy++;
    if (!p_seq_send_ev) return 0;
    {
        unsigned long long a = (unsigned long long) sceKernelGetProcessTimeWide();
        int r;
        h_unpatch(&hk_sendev);
        r = ((int (*)(void *, float, void *)) p_seq_send_ev)(self, t, action);
        h_repatch(&hk_sendev);
        g_su_us += (unsigned long long) sceKernelGetProcessTimeWide() - a;
        return r;
    }
}
static int seq_send_ev(void *self, float t, void *action)
{
    if (!p_seq_send_ev) return 0;
    if (*(int *) ((char *) self + 0x34) != 2) return 0;
    if (p_jsb_proxy && !((void *(*)(void *)) p_jsb_proxy)(action)) {
        g_seq_ev_skip++;
        return 0;
    }
    g_seq_ev_call++;
    return ((int (*)(void *, float, void *)) p_seq_send_ev)(self, t, action);
}
static inline void seq_vcall_update(void *a, float t)
{
    void **vt = *(void ***) a;
    ((void (*)(void *, float)) vt[9])(a, t);          /* +0x24 update */
}
/* prof seq counters: per 10 s block (600 frames) raw call counts */
static unsigned g_seq_calls, g_seq_isdone, g_seq_donetrue;
static unsigned g_seq_start, g_seq_stop;
static unsigned g_seq_uq, g_seq_ud, g_seq_uc, g_seq_uo;
static unsigned g_seq_isdone_fb, g_seq_start_fb, g_seq_stop_fb, g_seq_leaf_drop;
/* attribution: outermost Sequence::update wall time vs leaf update time.
   g_seq_top_us is now EXACT on every outermost call (2 timestamps per
   top-level sequence), and g_lf_us is the EXACT sum of all leaf updates;
   slowframe/hit33 print their per-frame deltas as top=/rest=/lf= (rest =
   act - top = stock ActionManager loop / ActionInterval::step / hook).
   The per-vtable prof seq leaf table still samples 1 of 4 tops (x4). */
static int g_seq_depth;
static unsigned g_seq_topn;
static int g_seq_sample;
static unsigned long long g_seq_top_us, g_seq_leaf_tot_us;
static unsigned long long g_lf_us;    /* exact leaf-update wall total (all leaves) */
#define SEQ_LEAF_MAX 32
static unsigned g_seq_leaf_vp[SEQ_LEAF_MAX];
static unsigned g_seq_leaf_n[SEQ_LEAF_MAX];
static unsigned long long g_seq_leaf_us[SEQ_LEAF_MAX];
static int g_seq_leaf_c;
/* CallFunc leaf probe (2026-12-24 23:xx): vtable offset 0x24c0308 is
   cocos2d::CallFunc (RTTI in analysis/libcocos2djs.so).  Its update() runs a
   JS callback (~2.4 ms/call in the 942C run); bursts are the prime suspect
   for the 80-174 ms ActionManager slow frames (a= large, g=0, j=0).  Counted
   exactly (no sampling) so slowframe/hit33 can print cf=/cfu= for that
   frame; the CallFunc target's vtable is tallied to resolve the owner class. */
static volatile unsigned g_cf_n;
static volatile unsigned long long g_cf_us;
static unsigned g_cf_tvp[8], g_cf_tn[8]; static int g_cf_tc;
static unsigned g_cfm_n, g_cfm_us;   /* per-frame max within a 10 s block */
static uintptr_t p_isdone_interval, p_isdone_instant;
static uintptr_t p_start_interval, p_start_action, p_stop_action;
static uintptr_t p_start_seq, p_stop_seq, p_start_ease, p_stop_ease;

static inline unsigned long long seq_now(void)
{
    return (unsigned long long) sceKernelGetProcessTimeWide();
}
static inline int seq_is_seq(void *a)
{
    return *(unsigned *) a == (unsigned) (uintptr_t) so_mod.load_addr + 0x24c0db8u;
}
/* Inlined virtuals for the common non-overridden slots (verified against the
   so's -O0 code): ActionInterval::startWithTarget (0x1ace7a8) = Action::
   startWithTarget (+0x24/+0x28 = target) then _elapsed(+0x3c)=0,
   _firstTick(+0x40)=1; Action::startWithTarget (0x1ab4fa8) sets +0x24/+0x28;
   Action::stop (0x1ab4fe4) sets +0x28 = 0.  Any other override (ActionEase,
   CCB actions, Sequence, ...) still goes through the real virtual call. */
/* Inline start/stop for the remaining hot overrides (all verified against the
   so's -O0 code):
   Sequence::startWithTarget (0x1acefb8) = ActionInterval::startWithTarget(self)
   then _split(+0x4c) = actions[0] duration(+0x38) / _duration(+0x38),
   _last(+0x50) = -1 (it does NOT start the child; lazy in update).
   Sequence::stop (0x1acf028) = if (_last != -1) actions[_last]->stop();
   Action::stop (+) .
   ActionEase::startWithTarget (0x1abe054) = ActionInterval::startWithTarget(self)
   then inner(+0x44)->startWithTarget(target).
   ActionEase::stop (0x1abe0b0) = inner(+0x44)->stop(); Action::stop(self). */
static inline void seq_start_fast(void *a, void *target, int depth)
{
    char *c = (char *) a;
    void **vt = *(void ***) a;
    uintptr_t fn = (uintptr_t) vt[6];
    if (fn == p_start_interval) {
        *(void **) (c + 0x28) = target;
        *(void **) (c + 0x24) = target;
        *(float *) (c + 0x3c) = 0.0f;
        *(unsigned char *) (c + 0x40) = 1;
        return;
    }
    if (fn == p_start_action) {
        *(void **) (c + 0x28) = target;
        *(void **) (c + 0x24) = target;
        return;
    }
    if (fn == p_start_seq && depth < 256) {
        void *a0 = *(void **) (c + 0x44);
        float d0 = a0 ? *(float *) ((char *) a0 + 0x38) : 0.0f;
        float dur = *(float *) (c + 0x38);
        *(void **) (c + 0x28) = target;
        *(void **) (c + 0x24) = target;
        *(float *) (c + 0x3c) = 0.0f;
        *(unsigned char *) (c + 0x40) = 1;
        *(float *) (c + 0x4c) = d0 / dur;
        *(int *) (c + 0x50) = -1;
        return;
    }
    if (fn == p_start_ease && depth < 256) {
        *(void **) (c + 0x28) = target;
        *(void **) (c + 0x24) = target;
        *(float *) (c + 0x3c) = 0.0f;
        *(unsigned char *) (c + 0x40) = 1;
        seq_start_fast(*(void **) (c + 0x44), target, depth + 1);
        return;
    }
    g_seq_start_fb++;
    ((void (*)(void *, void *)) fn)(a, target);
}
static inline void seq_stop_fast(void *a, int depth)
{
    char *c = (char *) a;
    void **vt = *(void ***) a;
    uintptr_t fn = (uintptr_t) vt[7];
    if (fn == p_stop_action) {
        *(void **) (c + 0x28) = 0;
        return;
    }
    if (fn == p_stop_seq && depth < 256) {
        int last = *(int *) (c + 0x50);
        if (last != -1) seq_stop_fast(*(void **) (c + 0x44 + 4 * last), depth + 1);
        *(void **) (c + 0x28) = 0;
        return;
    }
    if (fn == p_stop_ease && depth < 256) {
        seq_stop_fast(*(void **) (c + 0x44), depth + 1);
        *(void **) (c + 0x28) = 0;
        return;
    }
    g_seq_stop_fb++;
    ((void (*)(void *)) fn)(a);
}
static inline void seq_vcall_start(void *a, void *target)
{
    seq_start_fast(a, target, 0);
}
static inline void seq_vcall_stop(void *a)
{
    seq_stop_fast(a, 0);
}

static inline void seq_tally_upd(void *act)
{
    unsigned off = *(unsigned *) act - (unsigned) (uintptr_t) so_mod.load_addr;
    if (off == 0x24c0db8u) g_seq_uq++;          /* Sequence (descend) */
    else if (off == 0x24c0788u) g_seq_ud++;     /* DelayTime leaf */
    else if (off == 0x24b4d00u) g_seq_uc++;     /* CCBSetSpriteFrame leaf */
    else g_seq_uo++;
}
/* dt is a single sampled measurement; scaled x4 into block totals. */
static void seq_leaf_time_add(void *act, unsigned long long dt)
{
    unsigned vp = *(unsigned *) act;
    int i;
    dt *= 4;
    g_seq_leaf_tot_us += dt;
    for (i = 0; i < g_seq_leaf_c; i++) if (g_seq_leaf_vp[i] == vp) break;
    if (i == g_seq_leaf_c) {
        if (i < SEQ_LEAF_MAX) {
            g_seq_leaf_vp[i] = vp; g_seq_leaf_n[i] = 0; g_seq_leaf_us[i] = 0; g_seq_leaf_c++;
        } else {
            g_seq_leaf_drop += 4;
            return;
        }
    }
    g_seq_leaf_n[i] += 4;
    g_seq_leaf_us[i] += dt;
}
/* fast isDone: ActionInterval::isDone (+0x14 slot 0x1ace368) = _elapsed(+0x3c)
   >= _duration(+0x38); ActionInstant::isDone (0x1acabcc) = true; anything
   else (unknown override) falls back to the real virtual call. */
static inline int seq_isdone_fast(void *a)
{
    void **vt = *(void ***) a;
    uintptr_t fn = (uintptr_t) vt[5];
    if (fn == p_isdone_interval) {
        float el = *(float *) ((char *) a + 0x3c);
        float dur = *(float *) ((char *) a + 0x38);
        return el >= dur;
    }
    if (fn == p_isdone_instant) return 1;
    g_seq_isdone_fb++;
    return ((int (*)(void *)) fn)(a);
}
static void seq_leaf_log(void)
{
    static unsigned p_n[SEQ_LEAF_MAX];
    static unsigned long long p_us[SEQ_LEAF_MAX];
    unsigned dn[SEQ_LEAF_MAX]; unsigned long long du[SEQ_LEAF_MAX];
    int i, j;
    for (i = 0; i < g_seq_leaf_c; i++) {
        unsigned long long us = g_seq_leaf_us[i];
        unsigned n = g_seq_leaf_n[i];
        du[i] = us >= p_us[i] ? us - p_us[i] : us;
        dn[i] = n >= p_n[i] ? n - p_n[i] : n;
        p_n[i] = n; p_us[i] = us;
    }
    for (j = 0; j < 10; j++) {
        int best = -1;
        for (i = 0; i < g_seq_leaf_c; i++) if (dn[i] && (best < 0 || du[i] > du[best])) best = i;
        if (best < 0) break;
        {
            char b[96]; int m = 0; const char *t; char d[12]; int q; unsigned v;
            unsigned off = g_seq_leaf_vp[best] - (unsigned) (uintptr_t) so_mod.load_addr;
            t = "vgl: prof seq leaf "; while (*t) b[m++] = *t++;
            b[m++] = (char) ('0' + j);
            t = " n="; while (*t) b[m++] = *t++;
            v = dn[best]; q = 0; if (!v) d[q++] = '0'; while (v) { d[q++] = (char) ('0' + v % 10); v /= 10; } while (q) b[m++] = d[--q];
            t = " us="; while (*t) b[m++] = *t++;
            v = (unsigned) du[best]; q = 0; if (!v) d[q++] = '0'; while (v) { d[q++] = (char) ('0' + v % 10); v /= 10; } while (q) b[m++] = d[--q];
            t = " vp=0x"; while (*t) b[m++] = *t++;
            { const char *hx = "0123456789abcdef"; int sh;
              for (sh = 28; sh >= 0; sh -= 4) b[m++] = hx[(off >> sh) & 15]; }
            b[m] = 0;
            sc_log_line(b);
        }
        dn[best] = 0;
    }
}
static void cf_tgt_add(void *act)
{
    void *tg = *(void **) ((char *) act + 0x28);
    unsigned v;
    int i;
    if (!tg) return;
    v = *(unsigned *) tg;
    /* only accept a plausible SO vtable pointer (target node has vptr at 0) */
    if (v < (unsigned) (uintptr_t) so_mod.load_addr + 0x2000000u
        || v > (unsigned) (uintptr_t) so_mod.load_addr + 0x2600000u)
        return;
    for (i = 0; i < g_cf_tc; i++) if (g_cf_tvp[i] == v) { g_cf_tn[i]++; return; }
    if (g_cf_tc < 8) { g_cf_tvp[g_cf_tc] = v; g_cf_tn[g_cf_tc] = 1; g_cf_tc++; }
}
static inline void seq_leaf_upd(void *act, float t, int tally)
{
    unsigned off = *(unsigned *) act - (unsigned) (uintptr_t) so_mod.load_addr;
    if (tally) seq_tally_upd(act);
    /* every leaf update is timed exactly: g_lf_us gives the exact per-frame
       leaf total for slowframe/hit33 attribution, while the sampled
       seq_leaf_time_add (x4) still feeds the per-vtable prof seq leaf table. */
    {
        unsigned long long l0 = seq_now();
        seq_vcall_update(act, t);
        {
            unsigned long long dt = seq_now() - l0;
            g_lf_us += dt;
            if (off == 0x24c0308u) {                   /* CallFunc */
                g_cf_n++; g_cf_us += dt;
                cf_tgt_add(act);
            }
            if (g_seq_sample) seq_leaf_time_add(act, dt);
        }
    }
}
/* ---- decorative CCB timeline throttling --------------------------------
   Pure decorative CCB sprite-frame timelines are top-level Sequences whose
   whole tree contains only DelayTime / CCBSetSpriteFrame leaves (an EaseInOut
   counts only when it directly wraps CCBSetSpriteFrame).  Anything with
   CallFunc / MoveTo / other leaves, any JS-wrapped action (native proxy != 0,
   the real script-event condition), or no CCBSetSpriteFrame at all (plain
   timers / loading waits) is NOT decorative and is stepped untouched every
   frame.  Decorative sequences
   are stepped only on every other rendered frame (g_frames & 1) and always
   on the first (elapsed <= 0) and last (elapsed >= duration) tick so the
   initial and final sprite frame are applied.  The classification is cached
   in a 2-way table keyed by pointer + shape fingerprint. */
#define SEQ_DECOR_SLOTS 512
typedef struct {
    void *root; void *a0; void *a1;
    float dur; float split;
    unsigned char decor;
} seq_decor_ent;
static seq_decor_ent g_seq_decor_tab[SEQ_DECOR_SLOTS * 2];
static unsigned char g_seq_decor_rr[SEQ_DECOR_SLOTS];
static unsigned g_seq_decor_n, g_seq_decor_skip, g_seq_decor_run;
static unsigned g_seq_decor_rej, g_seq_decor_rejp, g_seq_decor_rejl;
static int g_scan_proxy;

static int seq_decor_scan(void *a, int depth, int *has_ccb, int *nodes)
{
    unsigned off;
    if (!a) return 1;
    if (depth > 128 || ++*nodes > 2048) return 0;
    if (p_jsb_proxy && ((void *(*)(void *)) p_jsb_proxy)(a)) { g_scan_proxy = 1; return 0; } /* JS-wrapped node: may carry script events */
    off = *(unsigned *) a - (unsigned) (uintptr_t) so_mod.load_addr;
    if (off == 0x24c0db8u) {                           /* nested Sequence */
        return seq_decor_scan(*(void **) ((char *) a + 0x44), depth + 1, has_ccb, nodes)
            && seq_decor_scan(*(void **) ((char *) a + 0x48), depth + 1, has_ccb, nodes);
    }
    if (off == 0x24c0788u) return 1;                   /* DelayTime */
    if (off == 0x24b4d00u) { (*has_ccb)++; return 1; } /* CCBSetSpriteFrame */
    if (off == 0x24bf970u) {                           /* EaseInOut */
        void *in = *(void **) ((char *) a + 0x44);
        if (in && *(unsigned *) in - (unsigned) (uintptr_t) so_mod.load_addr == 0x24b4d00u) {
            (*has_ccb)++;
            return 1;
        }
        return 0;
    }
    return 0;                                          /* CallFunc, MoveTo, other */
}

static int seq_decor_check(void *root)
{
    char *c = (char *) root;
    unsigned base = (unsigned) (uintptr_t) so_mod.load_addr;
    void *a0 = *(void **) (c + 0x44);
    void *a1 = *(void **) (c + 0x48);
    float dur = *(float *) (c + 0x38);
    float split = *(float *) (c + 0x4c);
    unsigned h = ((unsigned) (uintptr_t) root >> 4) & (SEQ_DECOR_SLOTS - 1u);
    seq_decor_ent *e0 = &g_seq_decor_tab[h * 2];
    seq_decor_ent *e1 = e0 + 1;
    int i, decor;
    if (*(unsigned *) root != base + 0x24c0db8u) return 0;  /* not a Sequence */
    /* (+0x34 is the script engine type ID, ==2 for every action in this JS
       build; it is NOT a per-action script-event flag.  Script events are
       handled via jsb_get_native_proxy checks in seq_decor_scan / seq_send_ev.) */
    for (i = 0; i < 2; i++) {
        seq_decor_ent *e = i ? e1 : e0;
        if (e->root == root && e->a0 == a0 && e->a1 == a1 && e->dur == dur
            && e->split == split)
            return e->decor;
    }
    {
        int has_ccb = 0, nodes = 0, ok;
        g_scan_proxy = 0;
        ok = seq_decor_scan(root, 0, &has_ccb, &nodes);
        decor = ok && has_ccb > 0;
        if (!decor) {
            g_seq_decor_rej++;
            if (g_scan_proxy) g_seq_decor_rejp++;
            else g_seq_decor_rejl++;
        }
    }
    {
        seq_decor_ent *e = g_seq_decor_rr[h] ? e1 : e0;
        g_seq_decor_rr[h] ^= 1;
        e->root = root; e->a0 = a0; e->a1 = a1; e->dur = dur; e->split = split;
        e->decor = (unsigned char) decor;
    }
    return decor;
}

static void fast_seq_update(void *self, float t)
{
    int top = (g_seq_depth == 0);
    int sample = 0;
    unsigned long long t_top = 0;
    int iter = 0;
    if (top) t_top = seq_now();          /* exact on every outermost call */
    if (top && seq_decor_check(self)) {
        float el = *(float *) ((char *) self + 0x3c);
        float dur = *(float *) ((char *) self + 0x38);
        g_seq_decor_n++;
        if (el > 0.0f && el < dur && (g_frames_volatile & 1)) {
            g_seq_decor_skip++;
            g_seq_top_us += seq_now() - t_top;
            g_seq_sample = 0;
            return;
        }
        g_seq_decor_run++;
    }
    if (top) {
        g_seq_topn++;
        sample = ((g_seq_topn & 3u) == 1u);
        g_seq_sample = sample;
    }
    g_seq_depth++;
    for (;;) {
        char *s = (char *) self;
        float split = *(float *) (s + 0x4c);
        int frame;
        float new_t;
        void *a0 = *(void **) (s + 0x44);
        void *a1 = *(void **) (s + 0x48);
        void *target = *(void **) (s + 0x28);
        int last = *(int *) (s + 0x50);
        void *act;
        g_seq_calls++;
        if (split > t) {
            frame = 0;
            new_t = (split == 0.0f) ? 1.0f : (t / split);
        } else {
            frame = 1;
            new_t = (split == 1.0f) ? 1.0f : ((t - split) / (1.0f - split));
        }
        act = frame ? a1 : a0;
        if (frame) {
            if (last == -1) {
                g_seq_start++; seq_vcall_start(a0, target);
                if (!seq_send_ev(self, 1.0f, a0)) seq_leaf_upd(a0, 1.0f, 1);
                g_seq_stop++; seq_vcall_stop(a0);
            } else if (last == 0) {
                if (!seq_send_ev(self, 1.0f, a0)) seq_leaf_upd(a0, 1.0f, 1);
                g_seq_stop++; seq_vcall_stop(a0);
            }
        } else if (last == 1) {
            if (!seq_send_ev(self, 0.0f, a1)) seq_leaf_upd(a1, 0.0f, 1);
            g_seq_stop++; seq_vcall_stop(a1);
        }
        if (last == frame) {
            g_seq_isdone++;
            if (seq_isdone_fast(act)) { g_seq_donetrue++; break; }
        }
        if (last != frame) { g_seq_start++; seq_vcall_start(act, target); }
        if (seq_send_ev(self, new_t, act)) {
            *(int *) (s + 0x50) = frame;
            break;
        }
        /* tail-iterate into a nested Sequence instead of a virtual call back
           into this same function.  Semantics match the stock Sequence::update:
           the child's own update gets the same normalized new_t and writes its
           own _last; parent _last is written before descending (the child never
           reads the parent). */
        if (seq_is_seq(act) && iter < 4096) {
            seq_tally_upd(act);
            *(int *) (s + 0x50) = frame;
            self = act; t = new_t; iter++;
            continue;
        }
        seq_tally_upd(act);
        if (seq_is_seq(act)) {
            seq_vcall_update(act, new_t);          /* depth guard: untimed */
        } else {
            seq_leaf_upd(act, new_t, 0);
        }
        *(int *) (s + 0x50) = frame;
        break;
    }
    g_seq_depth--;
    if (top) {
        g_seq_sample = 0;
        g_seq_top_us += seq_now() - t_top;
    }
}

/* ---- ActionManager walk: element (target) count, action count, top vtable
   classes (vptr offset from the SO base -> map to "vtable for ..." offline).
   cocos2d-x 2.x-style _hashElement list: AM+0x20 head, +0x24 currentTarget,
   element: +0 actions(CCArray: +0 num, +8 objs), +4 target, +8 actionIndex,
   +12 currentAction, +28 next.  Sequence stores _actions[0] at +0x44 and
   _actions[1] at +0x48 (vtable+8 -> 0x24c0db8).  Runs once per 10 s block. */
static void tally_add(unsigned *vp, unsigned *vn, int *vc, unsigned v, int max)
{
    int j;
    if (!v) return;
    for (j = 0; j < *vc; j++) if (vp[j] == v) break;
    if (j == *vc) { if (*vc >= max) return; vp[*vc] = v; vn[*vc] = 0; (*vc)++; }
    vn[j]++;
}

static void tally_log(const char *tag, unsigned *vp, unsigned *vn, int vc, int topn)
{
    int i, j;
    unsigned base = (unsigned) (uintptr_t) so_mod.load_addr;
    for (i = 0; i < topn; i++) {
        int best = -1;
        for (j = 0; j < vc; j++) if (vn[j] && (best < 0 || vn[j] > vn[best])) best = j;
        if (best < 0) break;
        {
            char b[96]; int m = 0;
            const char *t; unsigned v; char d[12]; int q;
            unsigned off = vp[best] - base;
            t = "vgl: "; while (*t) b[m++] = *t++;
            t = tag; while (*t) b[m++] = *t++;
            b[m++] = (char) ('0' + i);
            t = " n="; while (*t) b[m++] = *t++;
            v = vn[best];
            q = 0; if (!v) d[q++] = '0'; while (v) { d[q++] = (char) ('0' + v % 10); v /= 10; } while (q) b[m++] = d[--q];
            t = " vp=0x"; while (*t) b[m++] = *t++;
            { const char *hx = "0123456789abcdef"; int sh;
              for (sh = 28; sh >= 0; sh -= 4) b[m++] = hx[(off >> sh) & 15]; }
            b[m] = 0;
            sc_log_line(b);
        }
        vn[best] = 0;
    }
}

static int g_am_maxd;
static unsigned g_am_leaves;
static void am_walk(void *a, unsigned seqv, unsigned *vp, unsigned *vn, int *vc, int depth)
{
    unsigned v;
    if (!a) return;
    if (depth > 512) return;
    if (depth > g_am_maxd) g_am_maxd = depth;
    v = *(unsigned *) a;
    if (v == seqv) {
        am_walk(*(void **) ((char *) a + 0x44), seqv, vp, vn, vc, depth + 1);
        am_walk(*(void **) ((char *) a + 0x48), seqv, vp, vn, vc, depth + 1);
    } else {
        tally_add(vp, vn, vc, v, 24);
        g_am_leaves++;
    }
}

static void am_stat_log(void)
{
    void *e;
    unsigned elems = 0, acts = 0;
    unsigned vp[24]; unsigned vn[24]; int vc = 0;
    unsigned lvp[24]; unsigned lvn[24]; int lvc = 0;
    unsigned tvp[24]; unsigned tvn[24]; int tvc = 0;
    unsigned seqv = (unsigned) (uintptr_t) so_mod.load_addr + 0x24c0db8u;
    unsigned vis_c = 0, inv_c = 0;
    if (!g_am_self) return;
    g_am_maxd = 0; g_am_leaves = 0;
    e = *(void **) ((char *) g_am_self + 0x20);
    while (e && elems < 40000) {
        void *arr = *(void **) e;
        unsigned n = arr ? *(unsigned *) arr : 0;
        void *objs = arr ? *(void **) ((char *) arr + 8) : 0;
        unsigned idx;
        elems++;
        tally_add(tvp, tvn, &tvc, *(unsigned *) *(void **) ((char *) e + 4), 24);
        { void *tgt = *(void **) ((char *) e + 4);
          if (tgt) { void *vt = *(void **) tgt;
            if (vt) { void *fn = *(void **) ((char *) vt + 0xb4);
              if (fn) { if (((int (*)(void *)) fn)(tgt)) vis_c++; else inv_c++; } } } }
        if (objs && n < 200000) {
            for (idx = 0; idx < n; idx++) {
                void *action = *(void **) ((char *) objs + idx * 4);
                unsigned v = action ? *(unsigned *) action : 0;
                acts++;
                tally_add(vp, vn, &vc, v, 24);
                am_walk(action, seqv, lvp, lvn, &lvc, 0);
            }
        }
        e = *(void **) ((char *) e + 28);
    }
    vglinit_log("prof am elems", (int) elems);
    vglinit_log("prof am acts", (int) acts);
    vglinit_log("prof am vis", (int) vis_c);
    vglinit_log("prof am invis", (int) inv_c);
    vglinit_log("prof am depth", (int) g_am_maxd);
    vglinit_log("prof am leaves", (int) g_am_leaves);
    tally_log("prof am top ", vp, vn, vc, 5);
    tally_log("prof am leaf ", lvp, lvn, lvc, 5);
    tally_log("prof am tgt ", tvp, tvn, tvc, 3);
}

static void hk_schd_fn(void *self, float dt)
{
    h_unpatch(&hk_schd);
    unsigned long long t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    ((void (*)(void *, float)) hk_schd.addr)(self, dt);
    unsigned long long t2 = (unsigned long long) sceKernelGetProcessTimeWide();
    h_repatch(&hk_schd);
    g_schd_us += t2 - t1; g_schd_n++;
}

/* ---- VFP replacements for the soft-float __aeabi_* helpers -------------
   libcocos2djs.so is a soft-float -O0 build (no VFP instruction at all,
   25k+ static bl to __aeabi_* helpers).  These tiny C functions are built
   with -mfloat-abi=softfp (same register ABI) but the compiler emits real
   VFPv3 instructions for them.  Patch the so's helper entry points with
   hook_addr(): every intra-module bl to e.g. __aeabi_dadd now lands here. */
static __attribute__((noinline)) double vf_dadd(double a, double b) { return a + b; }
static __attribute__((noinline)) double vf_dsub(double a, double b) { return a - b; }
static __attribute__((noinline)) double vf_dmul(double a, double b) { return a * b; }
static __attribute__((noinline)) double vf_ddiv(double a, double b) { return a / b; }
static __attribute__((noinline)) int vf_dcmpeq(double a, double b) { return a == b; }
static __attribute__((noinline)) int vf_dcmplt(double a, double b) { return a < b; }
static __attribute__((noinline)) int vf_dcmple(double a, double b) { return a <= b; }
static __attribute__((noinline)) int vf_dcmpgt(double a, double b) { return a > b; }
static __attribute__((noinline)) int vf_dcmpge(double a, double b) { return a >= b; }
static __attribute__((noinline)) int vf_dcmpun(double a, double b) { return a != a || b != b; }
static __attribute__((noinline)) int vf_d2iz(double a) { return (int) a; }
static __attribute__((noinline)) unsigned vf_d2uiz(double a) { return (unsigned) a; }
static __attribute__((noinline)) float vf_d2f(double a) { return (float) a; }
static __attribute__((noinline)) double vf_f2d(float a) { return (double) a; }
static __attribute__((noinline)) double vf_i2d(int a) { return (double) a; }
static __attribute__((noinline)) float vf_fadd(float a, float b) { return a + b; }
static __attribute__((noinline)) float vf_fsub(float a, float b) { return a - b; }
static __attribute__((noinline)) float vf_fmul(float a, float b) { return a * b; }
static __attribute__((noinline)) float vf_fdiv(float a, float b) { return a / b; }
static __attribute__((noinline)) int vf_fcmpeq(float a, float b) { return a == b; }
static __attribute__((noinline)) int vf_fcmplt(float a, float b) { return a < b; }
static __attribute__((noinline)) int vf_fcmple(float a, float b) { return a <= b; }
static __attribute__((noinline)) int vf_fcmpgt(float a, float b) { return a > b; }
static __attribute__((noinline)) int vf_fcmpge(float a, float b) { return a >= b; }
static __attribute__((noinline)) int vf_fcmpun(float a, float b) { return a != a || b != b; }
static __attribute__((noinline)) int vf_f2iz(float a) { return (int) a; }
static __attribute__((noinline)) unsigned vf_f2uiz(float a) { return (unsigned) a; }
static __attribute__((noinline)) float vf_i2f(int a) { return (float) a; }

static void install_vfp_hooks(void)
{
    static const struct { const char *sym; uintptr_t fn; } tab[] = {
        /* NOTE: __aeabi_dsub (0x20373cc) is just `eor r3,r3,#0x80000000` and FALLS INTO
           __aeabi_dadd (0x20373d0 = __adddf3).  They share code - hooking dsub too would
           overwrite dadd's 8-byte patch with the vf_dsub pointer (PC=0 crash).  So only
           dadd is hooked; dsub goes through the same hooked body with the sign flipped. */
        { "__aeabi_dadd", (uintptr_t) vf_dadd },
        { "__aeabi_dmul", (uintptr_t) vf_dmul }, { "__aeabi_ddiv", (uintptr_t) vf_ddiv },
        { "__aeabi_dcmpeq", (uintptr_t) vf_dcmpeq }, { "__aeabi_dcmplt", (uintptr_t) vf_dcmplt },
        { "__aeabi_dcmple", (uintptr_t) vf_dcmple }, { "__aeabi_dcmpgt", (uintptr_t) vf_dcmpgt },
        { "__aeabi_dcmpge", (uintptr_t) vf_dcmpge }, { "__aeabi_dcmpun", (uintptr_t) vf_dcmpun },
        { "__aeabi_d2iz", (uintptr_t) vf_d2iz }, { "__aeabi_d2uiz", (uintptr_t) vf_d2uiz },
        { "__aeabi_d2f", (uintptr_t) vf_d2f }, { "__aeabi_f2d", (uintptr_t) vf_f2d },
        { "__aeabi_i2d", (uintptr_t) vf_i2d },
        /* same as dsub: __aeabi_fsub (0x2037ea8) = eor r1,#0x80000000; falls into fadd */
        { "__aeabi_fadd", (uintptr_t) vf_fadd },
        { "__aeabi_fmul", (uintptr_t) vf_fmul }, { "__aeabi_fdiv", (uintptr_t) vf_fdiv },
        { "__aeabi_fcmpeq", (uintptr_t) vf_fcmpeq }, { "__aeabi_fcmplt", (uintptr_t) vf_fcmplt },
        { "__aeabi_fcmple", (uintptr_t) vf_fcmple }, { "__aeabi_fcmpgt", (uintptr_t) vf_fcmpgt },
        { "__aeabi_fcmpge", (uintptr_t) vf_fcmpge }, { "__aeabi_fcmpun", (uintptr_t) vf_fcmpun },
        { "__aeabi_f2iz", (uintptr_t) vf_f2iz }, { "__aeabi_f2uiz", (uintptr_t) vf_f2uiz },
        { "__aeabi_i2f", (uintptr_t) vf_i2f },
    };
    int ok = 0, miss = 0;
    for (unsigned i = 0; i < sizeof(tab) / sizeof(tab[0]); ++i) {
        uintptr_t a = so_symbol(&so_mod, tab[i].sym);
        if (a) { so_hook h = hook_addr(a, tab[i].fn); (void) h; ok++; }
        else miss++;
    }
    log_dec("vfp hooks ok", ok);
    log_dec("vfp hooks miss", miss);
}

static void vfp_selftest(void)
{
    uintptr_t pd = so_symbol(&so_mod, "__aeabi_dadd");
    uintptr_t pc = so_symbol(&so_mod, "__aeabi_dcmpeq");
    uintptr_t pu = so_symbol(&so_mod, "__aeabi_d2uiz");
    uintptr_t pi = so_symbol(&so_mod, "__aeabi_i2d");
    stage_log("vfp st: begin");
    if (pd) { double x = ((double (*)(double, double)) pd)(1.5, 2.25); unsigned *w = (unsigned *) &x;
              log_hex2("vfp st dadd", w[0], w[1]); }
    if (pc) log_dec("vfp st dcmpeq", ((int (*)(double, double)) pc)(1.0, 1.0));
    { uintptr_t ps = so_symbol(&so_mod, "__aeabi_dsub");
      if (ps) { double z = ((double (*)(double, double)) ps)(1.5, 2.25); unsigned *w = (unsigned *) &z;
                log_hex2("vfp st dsub", w[0], w[1]); } }
    if (pu) log_dec("vfp st d2uiz", (int) ((unsigned (*)(double)) pu)(1.0));
    if (pi) { double y = ((double (*)(int)) pi)(7); unsigned *w = (unsigned *) &y;
              log_hex2("vfp st i2d", w[0], w[1]); }
    stage_log_flush();
    stage_log("vfp st: done");
}

static void vfp_bench(void)
{
    uintptr_t a = so_symbol(&so_mod, "__aeabi_dadd");
    uintptr_t c = so_symbol(&so_mod, "__aeabi_dcmplt");
    if (!a || !c) { stage_log("vfp bench: symbols missing"); return; }
    double (*old_add)(double, double) = (double (*)(double, double)) a;
    double (*new_add)(double, double) = vf_dadd;
    int (*old_lt)(double, double) = (int (*)(double, double)) c;
    int (*new_lt)(double, double) = vf_dcmplt;
    volatile double sink = 0; volatile int isink = 0;
    unsigned long long t0, t1;
    t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    { double acc = 0.5; for (int i = 0; i < 1000000; ++i) acc = old_add(acc, 1.25); sink = acc; }
    t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    log_dec("vfp bench old add ms", (int) ((t1 - t0) / 1000ull));
    t0 = t1;
    { double acc = 0.5; for (int i = 0; i < 1000000; ++i) acc = new_add(acc, 1.25); sink = acc; }
    t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    log_dec("vfp bench new add ms", (int) ((t1 - t0) / 1000ull));
    t0 = t1;
    { int n = 0; double x = 1.0; for (int i = 0; i < 1000000; ++i) { n += old_lt(x, 2.0); x += 0.000001; } isink = n; }
    t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    log_dec("vfp bench old cmp ms", (int) ((t1 - t0) / 1000ull));
    t0 = t1;
    { int n = 0; double x = 1.0; for (int i = 0; i < 1000000; ++i) { n += new_lt(x, 2.0); x += 0.000001; } isink = n; }
    t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    log_dec("vfp bench new cmp ms", (int) ((t1 - t0) / 1000ull));
    (void) sink; (void) isink;
}

/* ------------------------------------------------------------------ */
/* fast texture pack                                                  */
/* m0/gen_fasttex.py packs LZ4-compressed premultiplied RGBA8888      */
/* copies of every PNG into ux0:data/supercat/fasttex.pack.  We hook   */
/* Image::initWithImageFile: on a hit the entry is pread from one open */
/* fd, LZ4-decoded in memory and handed to Image::initWithRawData,     */
/* skipping both the FAT open probe and the software PNG decode.       */
/* Any miss / bad file falls back to the original PNG path unchanged.  */
/* ------------------------------------------------------------------ */
typedef struct __attribute__((packed)) {
    char magic[8];
    unsigned ver, count, index_off, index_size, names_off, names_size, data_off;
} ft_hdr;
typedef struct __attribute__((packed)) {
    unsigned name_off, name_len, data_off, comp_size, raw_size, width, height, reserved;
} ft_ent;

#define FT_PACK_PATH "ux0:data/supercat/fasttex.pack"

static SceUID g_ft_fd = -1;
static int g_ft_state = 0;      /* 0 untried, 1 ready, -1 unavailable */
static unsigned g_ft_count;
static ft_ent *g_ft_ents;
static char *g_ft_names;
static int *g_ft_hash;
static unsigned g_ft_hsize;
static volatile int g_ft_initlock;
static void *g_im_initraw;

static unsigned ft_fnv(const char *s, int len) {
    unsigned h = 2166136261u;
    for (int i = 0; i < len; i++) { h ^= (unsigned char) s[i]; h *= 16777619u; }
    return h;
}

static int ft_init(void) {
    if (g_ft_state) return g_ft_state == 1 ? 0 : -1;
    if (__sync_lock_test_and_set(&g_ft_initlock, 1)) return -1;  /* other thread is initing: fall back */
    if (g_ft_state) { __sync_lock_release(&g_ft_initlock); return g_ft_state == 1 ? 0 : -1; }
    g_ft_state = -1;
    int fd = sceIoOpen(FT_PACK_PATH, SCE_O_RDONLY, 0);
    if (fd < 0) { stage_log("FASTTEX: pack missing"); __sync_lock_release(&g_ft_initlock); return -1; }
    ft_hdr h;
    if (sceIoPread(fd, &h, sizeof h, 0) != (int) sizeof h || memcmp(h.magic, "SCFTEX01", 8) != 0
        || h.ver != 1 || h.count == 0 || h.count > 20000 || h.index_size != h.count * 32u
        || h.names_size == 0 || h.names_size > (4u << 20)) {
        stage_log("FASTTEX: bad header");
        sceIoClose(fd);
        __sync_lock_release(&g_ft_initlock);
        return -1;
    }
    g_ft_ents = (ft_ent *) malloc(h.index_size);
    g_ft_names = (char *) malloc(h.names_size + 1);
    if (!g_ft_ents || !g_ft_names
        || sceIoPread(fd, g_ft_ents, h.index_size, h.index_off) != (int) h.index_size
        || sceIoPread(fd, g_ft_names, h.names_size, h.names_off) != (int) h.names_size) {
        stage_log("FASTTEX: read index FAILED");
        if (g_ft_ents) { free(g_ft_ents); g_ft_ents = 0; }
        if (g_ft_names) { free(g_ft_names); g_ft_names = 0; }
        sceIoClose(fd);
        __sync_lock_release(&g_ft_initlock);
        return -1;
    }
    g_ft_names[h.names_size] = 0;
    g_ft_count = h.count;
    unsigned sz = 16;
    while (sz < g_ft_count * 2u) sz <<= 1;
    g_ft_hsize = sz;
    g_ft_hash = (int *) calloc(sz, sizeof(int));
    if (!g_ft_hash) { stage_log("FASTTEX: hash alloc FAILED"); sceIoClose(fd); __sync_lock_release(&g_ft_initlock); return -1; }
    for (unsigned i = 0; i < g_ft_count; i++) {
        ft_ent *e = &g_ft_ents[i];
        if (e->name_len == 0 || e->name_off + e->name_len > h.names_size) continue;
        unsigned hsh = ft_fnv(g_ft_names + e->name_off, (int) e->name_len) & (sz - 1);
        while (g_ft_hash[hsh]) hsh = (hsh + 1) & (sz - 1);
        g_ft_hash[hsh] = (int) i + 1;
    }
    g_ft_fd = fd;
    g_ft_state = 1;
    { char b[120]; int k = 0; unsigned c = g_ft_count; char d[12]; int m = 0;
      const char *t = "FASTTEX: pack ok count="; while (*t) b[k++] = *t++;
      if (!c) d[m++] = '0';
      while (c) { d[m++] = (char) ('0' + c % 10); c /= 10; }
      while (m) b[k++] = d[--m];
      b[k] = 0; stage_log(b); }
    __sync_lock_release(&g_ft_initlock);
    return 0;
}

static int ft_lookup(const char *rel) {
    int rl = (int) strlen(rel);
    if (rl <= 0 || rl > 240) return 0;
    unsigned hsh = ft_fnv(rel, rl) & (g_ft_hsize - 1);
    while (g_ft_hash[hsh]) {
        int i = g_ft_hash[hsh] - 1;
        ft_ent *e = &g_ft_ents[i];
        if ((int) e->name_len == rl && memcmp(g_ft_names + e->name_off, rel, rl) == 0) return i + 1;
        hsh = (hsh + 1) & (g_ft_hsize - 1);
    }
    /* basename fallback: shortest full path wins (same idea as idx_find) */
    const char *base = strrchr(rel, '/'); base = base ? base + 1 : rel;
    int bl = (int) strlen(base);
    int best = 0;
    for (unsigned i = 0; i < g_ft_count; i++) {
        ft_ent *e = &g_ft_ents[i];
        const char *nm = g_ft_names + e->name_off;
        const char *b2 = strrchr(nm, '/'); b2 = b2 ? b2 + 1 : nm;
        if ((int) strlen(b2) == bl && memcmp(b2, base, bl) == 0) {
            if (!best || e->name_len < g_ft_ents[best - 1].name_len) best = (int) i + 1;
        }
    }
    return best;
}

static int ft_norm(const char *s, char *out, int cap) {
    const char *p = s;
    const char *q = strstr(s, "supercat/");
    if (q) p = q + 9;
    while (*p == '/') p++;
    if (strncmp(p, "assets/", 7) == 0) p += 7;
    while (*p == '/') p++;
    int k = 0;
    while (*p && k < cap - 1) {
        char c = *p++;
        if (c == '\\') c = '/';
        if (c == '/' && k > 0 && out[k - 1] == '/') continue;
        out[k++] = c;
    }
    out[k] = 0;
    return k;
}

static int ft_lz4_dec(const unsigned char *src, int n, unsigned char *dst, int cap) {
    int ip = 0, op = 0;
    while (ip < n) {
        unsigned token = src[ip++];
        int len = (int) (token >> 4);
        if (len == 15) {
            unsigned b;
            do { if (ip >= n) return -1; b = src[ip++]; len += (int) b; } while (b == 255);
        }
        if (op + len > cap || ip + len > n) return -1;
        if (len) { memcpy(dst + op, src + ip, (size_t) len); ip += len; op += len; }
        if (ip >= n) break;
        if (ip + 2 > n) return -1;
        unsigned off = (unsigned) src[ip] | ((unsigned) src[ip + 1] << 8);
        ip += 2;
        int mlen = (int) (token & 15);
        if (mlen == 15) {
            unsigned b;
            do { if (ip >= n) return -1; b = src[ip++]; mlen += (int) b; } while (b == 255);
        }
        mlen += 4;
        if (off == 0 || (int) off > op || op + mlen > cap) return -1;
        if (off >= 8) {
            while (mlen >= 8) { memcpy(dst + op, dst + op - off, 8); op += 8; mlen -= 8; }
        }
        for (int i = 0; i < mlen; i++) { dst[op] = dst[op - off]; op++; }
    }
    return op;
}

static void ft_putnum(char *b, int *k, unsigned v) {
    char d[12]; int m = 0;
    if (!v) d[m++] = '0';
    while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
    while (m) b[(*k)++] = d[--m];
}

static int ft_try(void *self, const char *path) {
    if (!path) return 0;
    int n = (int) strlen(path);
    if (n < 5) return 0;
    if (path[n - 4] != '.' || ((path[n - 3] | 32) != 'p') || ((path[n - 2] | 32) != 'n')
        || ((path[n - 1] | 32) != 'g')) return 0;
    if (ft_init() != 0) return 0;
    char rel[256];
    ft_norm(path, rel, (int) sizeof rel);
    int ei = ft_lookup(rel);
    if (!ei) return 0;
    ft_ent *e = &g_ft_ents[ei - 1];
    if (e->width == 0 || e->height == 0 || e->width > 4096 || e->height > 4096) return 0;
    unsigned long long rs = (unsigned long long) e->width * e->height * 4ull;
    if (rs != e->raw_size || e->comp_size > (16u << 20)) return 0;
    unsigned long long _t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    unsigned char *comp = (unsigned char *) malloc(e->comp_size);
    if (!comp) return 0;
    int got = sceIoPread(g_ft_fd, comp, (SceSize) e->comp_size, (SceOff) e->data_off);
    if (got != (int) e->comp_size) { free(comp); return 0; }
    unsigned long long _t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    unsigned char *raw = (unsigned char *) malloc((size_t) rs);
    if (!raw) { free(comp); return 0; }
    int outn = ft_lz4_dec(comp, (int) e->comp_size, raw, (int) rs);
    free(comp);
    if (outn != (int) rs) { free(raw); return 0; }
    unsigned long long _t2 = (unsigned long long) sceKernelGetProcessTimeWide();
    /* Hand the decoded buffer directly to the Image: write exactly the six
       fields Image::initWithRawData sets (width @40, height @44, dataLen @36,
       data @32, renderFormat=RGBA8888(2) @56, premultipliedAlpha @192) and let
       the Image own our buffer.  The 04:38 log showed initWithRawData's
       malloc+memcpy cost another ~40ms per 1024^2 texture (1.4s in total). */
    int ok = 0;
    { unsigned char *p = (unsigned char *) self;
      if (p && *(void **) (p + 32) == 0) {
          *(int *) (p + 40) = (int) e->width;
          *(int *) (p + 44) = (int) e->height;
          *(unsigned *) (p + 36) = (unsigned) rs;
          *(void **) (p + 32) = raw;
          *(int *) (p + 56) = 2;
          p[192] = 1;
          ok = 1;
      } }
    if (!ok) {
        if (!g_im_initraw)
            g_im_initraw = (void *) so_symbol(&so_mod, "_ZN7cocos2d5Image15initWithRawDataEPKhiiiib");
        if (!g_im_initraw) { free(raw); return 0; }
        ok = ((int (*)(void *, const unsigned char *, int, int, int, int, int)) g_im_initraw)
                 (self, raw, (int) rs, (int) e->width, (int) e->height, 32, 1);
        free(raw);
    }
    if (!ok) return 0;
    unsigned long long _t3 = (unsigned long long) sceKernelGetProcessTimeWide();
    unsigned _ms = (unsigned) ((_t3 - _t0) / 1000ull);
    unsigned _rm = (unsigned) ((_t1 - _t0) / 1000ull);
    unsigned _dm = (unsigned) ((_t2 - _t1) / 1000ull);
    unsigned _im = (unsigned) ((_t3 - _t2) / 1000ull);
    { static int _ftlog;
      if (_ftlog < 16 || _ms >= 12) {
          ++_ftlog;
          char b[220]; int k = 0;
          const char *t = "FASTTEX: ["; while (*t) b[k++] = *t++;
          for (const char *p = rel; *p && k < 170; ++p) b[k++] = *p;
          b[k++] = ']'; b[k++] = ' ';
          ft_putnum(b, &k, e->width); b[k++] = 'x'; ft_putnum(b, &k, e->height);
          b[k++] = ' '; ft_putnum(b, &k, _ms); b[k++] = 'm'; b[k++] = 's';
          const char *tt = " (r="; while (*tt) b[k++] = *tt++;
          ft_putnum(b, &k, _rm);
          tt = " d="; while (*tt) b[k++] = *tt++;
          ft_putnum(b, &k, _dm);
          tt = " i="; while (*tt) b[k++] = *tt++;
          ft_putnum(b, &k, _im);
          b[k++] = ')'; b[k] = 0;
          stage_log(b);
      } }
    return 1;
}

static so_hook hk_imgfile, hk_imgfilets, hk_imgpng, hk_isfile;

static int hk_imgfile_fn(void *self, void *strref) {
    const char *s = strref ? *(const char *const *) strref : 0;
    if (s && ft_try(self, s)) return 1;
    h_unpatch(&hk_imgfile);
    int r = ((int (*)(void *, void *)) hk_imgfile.addr)(self, strref);
    h_repatch(&hk_imgfile);
    return r;
}

static int hk_imgfilets_fn(void *self, void *strref) {
    const char *s = strref ? *(const char *const *) strref : 0;
    if (s && ft_try(self, s)) return 1;
    h_unpatch(&hk_imgfilets);
    int r = ((int (*)(void *, void *)) hk_imgfilets.addr)(self, strref);
    h_repatch(&hk_imgfilets);
    return r;
}

static int hk_imgpng_fn(void *self, const void *data, int len) {
    unsigned long long _t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    h_unpatch(&hk_imgpng);
    int r = ((int (*)(void *, const void *, int)) hk_imgpng.addr)(self, data, len);
    h_repatch(&hk_imgpng);
    unsigned _ms = (unsigned) (((unsigned long long) sceKernelGetProcessTimeWide() - _t0) / 1000ull);
    if (_ms >= 20) vglinit_log("ImagePng ms", (int) _ms);
    return r;
}

extern int sc_asset_known(const char *path);

static int hk_isfile_fn(void *self, void *strref) {
    const char *s = strref ? *(const char *const *) strref : 0;
    if (s && s[0] && sc_asset_known(s)) return 1;
    h_unpatch(&hk_isfile);
    int r = ((int (*)(void *, void *)) hk_isfile.addr)(self, strref);
    h_repatch(&hk_isfile);
    return r;
}

/* ------------------------------------------------------------------ */
/* deferred .o save writes                                             */
/* The 16:04 log showed 210 .o save writes costing 7.1s on the card:    */
/* VeeData.o is rewritten ~every 2s (177x) and each write blocks the    */
/* main thread ~20-40ms in fopen + fclose (jump/vertical-move stutter). */
/* Hook FileUtils::writeDataToFile: copy the bytes into a small queue,  */
/* return true at once; a low-priority thread writes them with sceIo*   */
/* (no SceLibc stdio locks -> no interaction with the main thread).     */
/* The latest bytes per basename are kept in RAM so an immediate .o     */
/* read (AAssetManager_open) sees the new content.                      */
/* ------------------------------------------------------------------ */
#define SQ_N 16
typedef struct sq_slot {
    char path[160];
    unsigned char *data;
    unsigned size;
    int used;
    unsigned long long ts;
} sq_slot;
static sq_slot g_sq[SQ_N];
static volatile int g_sq_lock;
static SceUID g_save_th = -1;
static volatile int g_save_th_state;
static so_hook hk_wdata;
static void *g_data_getbytes, *g_data_getsize;

static void sw_write(const char *path, const unsigned char *data, unsigned size) {
    unsigned long long _t0 = (unsigned long long) sceKernelGetProcessTimeWide();
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    unsigned long long _t1 = (unsigned long long) sceKernelGetProcessTimeWide();
    g_svw_open_us += _t1 - _t0;
    if (fd < 0) return;
    unsigned off = 0;
    while (off < size) {
        int w = sceIoWrite(fd, data + off, size - off);
        if (w <= 0) break;
        off += (unsigned) w;
    }
    unsigned long long _t2 = (unsigned long long) sceKernelGetProcessTimeWide();
    g_svw_wr_us += _t2 - _t1;
    sceIoClose(fd);
    unsigned long long _t3 = (unsigned long long) sceKernelGetProcessTimeWide();
    g_svw_cl_us += _t3 - _t2;
}

static int save_writer_thread(SceSize args, void *argp) {
    (void) args; (void) argp;
    for (;;) {
        sceKernelDelayThread(10000);
        int idx = -1;
        sq_slot job;
        memset(&job, 0, sizeof(job));
        while (__sync_lock_test_and_set(&g_sq_lock, 1)) { }
        for (int i = 0; i < SQ_N; ++i) {
            if (g_sq[i].used) {
                job = g_sq[i];
                g_sq[i].used = 0; g_sq[i].data = 0; g_sq[i].size = 0;
                idx = i;
                break;
            }
        }
        __sync_lock_release(&g_sq_lock);
        if (idx >= 0 && job.data) {
            unsigned long long _w0 = (unsigned long long) sceKernelGetProcessTimeWide();
            if (job.ts && _w0 > job.ts) {
                unsigned long long lat = _w0 - job.ts;
                if (lat > g_svw_lat_max_us) g_svw_lat_max_us = lat;
            }
            sw_write(job.path, job.data, job.size);
            unsigned long long _w1 = (unsigned long long) sceKernelGetProcessTimeWide();
            g_svw_us += _w1 - _w0;
            if (_w1 - _w0 > g_svw_max_us) g_svw_max_us = _w1 - _w0;
            g_svw_n++;
            free(job.data);
        }
    }
    return 0;
}

/* latest saved bytes per basename (read-your-writes for .o) */
#define SV_N 16
static struct { char bn[64]; const unsigned char *data; unsigned size, cap; } g_sv[SV_N];
static int g_sv_next;

static const char *save_bn(const char *path) {
    const char *b = strrchr(path, '/');
    return b ? b + 1 : path;
}

/* called from asset_manager.cpp for .o requests */
int sc_save_latest_bn(const char *bn, const unsigned char **out, unsigned *len) {
    if (!bn || !bn[0]) return 0;
    for (int i = 0; i < SV_N; ++i) {
        if (g_sv[i].data && strcmp(g_sv[i].bn, bn) == 0) {
            if (out) *out = g_sv[i].data;
            if (len) *len = g_sv[i].size;
            return 1;
        }
    }
    return 0;
}

static void save_set_latest(const char *bn, const unsigned char *bytes, unsigned size) {
    int slot = -1;
    for (int i = 0; i < SV_N; ++i)
        if (g_sv[i].data && strcmp(g_sv[i].bn, bn) == 0) { slot = i; break; }
    if (slot >= 0 && g_sv[slot].cap >= size) {
        /* reuse the buffer: this used to malloc a fresh copy on every save (leak) */
        memcpy((void *) g_sv[slot].data, bytes, size);
        g_sv[slot].size = size;
        return;
    }
    unsigned char *cp = (unsigned char *) malloc(size);
    if (!cp) return;
    memcpy(cp, bytes, size);
    if (slot < 0) for (int i = 0; i < SV_N; ++i) if (!g_sv[i].data) { slot = i; break; }
    if (slot < 0) slot = g_sv_next++ % SV_N;
    strncpy(g_sv[slot].bn, bn, sizeof(g_sv[slot].bn) - 1);
    g_sv[slot].bn[sizeof(g_sv[slot].bn) - 1] = 0;
    g_sv[slot].data = cp;   /* old buffer intentionally not freed (a few hundred bytes, avoids UAF) */
    g_sv[slot].size = size;
    g_sv[slot].cap = size;
}

static int save_defer_enqueue(const char *path, const unsigned char *bytes, unsigned size) {
    if (!path || !bytes || size == 0 || size > (1u << 20)) return 0;
    if (g_save_th_state == 0) {
        g_save_th_state = 1;
        /* 0x10000160 starved completely (watchdog savew n=0, merge=142):
           the main loop never yields to a lower-priority thread.  Keep the
           same priority as the main thread (0x10000100). */
        SceUID th = sceKernelCreateThread("savew", save_writer_thread, 0x10000100, 0x4000, 0, 0, NULL);
        if (th >= 0) { sceKernelStartThread(th, 0, NULL); g_save_th = th; }
    }
    unsigned char *cp = (unsigned char *) malloc(size);
    if (!cp) return 0;
    memcpy(cp, bytes, size);
    int slot = -1;
    while (__sync_lock_test_and_set(&g_sq_lock, 1)) { }
    for (int i = 0; i < SQ_N; ++i)
        if (g_sq[i].used && strcmp(g_sq[i].path, path) == 0) { slot = i; break; }
    if (slot < 0) for (int i = 0; i < SQ_N; ++i) if (!g_sq[i].used) { slot = i; break; }
    if (slot < 0) {
        __sync_lock_release(&g_sq_lock);
        free(cp);
        g_sv_qfull++;
        return 0;             /* queue full: caller does the old synchronous write */
    }
    if (g_sq[slot].data) { free(g_sq[slot].data); g_sv_merge_n++; }
    strncpy(g_sq[slot].path, path, sizeof(g_sq[slot].path) - 1);
    g_sq[slot].path[sizeof(g_sq[slot].path) - 1] = 0;
    g_sq[slot].data = cp; g_sq[slot].size = size; g_sq[slot].used = 1;
    g_sq[slot].ts = (unsigned long long) sceKernelGetProcessTimeWide();
    __sync_lock_release(&g_sq_lock);
    save_set_latest(save_bn(path), bytes, size);
    return 1;
}

/* The game's own saves do NOT go through FileUtils::writeDataToFile: the JS
   call chain is vee.Utils.saveObj -> vee.Common.saveToFile ->
   VeeCommon::encryptToFile -> EncryptToFile(data, name, len) which opens
   writablePath+name itself.  (That is why the writeDataToFile hook above
   never fired and the 16:30 log still showed IOSAVE lines.)  Hook
   EncryptToFile too and defer those .o writes the same way. */
static so_hook hk_enctofile;

static int hk_enctofile_fn(void *data, void *name, int len) {
    const char *nm = (const char *) name;
    if (nm && data && len > 0 && len < (1 << 20)) {
        size_t n = strlen(nm);
        if (n > 2 && nm[n - 2] == '.' && nm[n - 1] == 'o') {
            /* The caller passes the PLAINTEXT buffer and EncryptToFile would
               produce the [key][len][200B XOR blocks] file.  We defer the
               write, so do that encryption here ourselves (first version
               queued the plaintext -> corrupt save -> next boot black screen
               / touch handler read garbage). */
            unsigned long long _e0 = (unsigned long long) sceKernelGetProcessTimeWide();
            unsigned char *enc = (unsigned char *) malloc((size_t) len + 5);
            if (enc) {
                static const unsigned char tbl[16] =
                    {'V','E','e','W','o','S','T','u','D','i','O','_','2','0','1','4'};
                unsigned key = 37;
                enc[0] = (unsigned char) key;
                enc[1] = (unsigned char) (len >> 24);
                enc[2] = (unsigned char) (len >> 16);
                enc[3] = (unsigned char) (len >> 8);
                enc[4] = (unsigned char) len;
                const unsigned char *src = (const unsigned char *) data;
                for (int off = 0; off < len; off += 200) {
                    int ch = len - off; if (ch > 200) ch = 200;
                    for (int i = 0; i < ch; ++i)
                        enc[5 + off + i] = (unsigned char) (src[off + i] ^ tbl[(i + (int) key) & 15]);
                }
                char full[200];
                int k = 0;
                const char *pre = "ux0:data/supercat/";
                while (*pre && k < 190) full[k++] = *pre++;
                for (const char *q = nm; *q && k < 195; ++q) full[k++] = *q;
                full[k] = 0;
                int ok = save_defer_enqueue(full, enc, (unsigned) len + 5);
                free(enc);
                if (ok) {
                    g_sv_enq_n++;
                    g_sv_enq_us += (unsigned long long) sceKernelGetProcessTimeWide() - _e0;
                }
                if (ok) return 0;
            }
        }
    }
    h_unpatch(&hk_enctofile);
    int r = ((int (*)(void *, void *, int)) hk_enctofile.addr)(data, name, len);
    h_repatch(&hk_enctofile);
    return r;
}

static int hk_wdata_fn(void *self, void *data, void *strref) {
    const char *path = strref ? *(const char *const *) strref : 0;
    if (path && path[0]) {
        size_t n = strlen(path);
        if (n > 2 && path[n - 2] == '.' && path[n - 1] == 'o' && strstr(path, "supercat")) {
            if (!g_data_getbytes) {
                g_data_getbytes = (void *) so_symbol(&so_mod, "_ZNK7cocos2d4Data8getBytesEv");
                g_data_getsize = (void *) so_symbol(&so_mod, "_ZNK7cocos2d4Data7getSizeEv");
            }
            if (g_data_getbytes && g_data_getsize) {
                const unsigned char *b = ((const unsigned char *(*)(void *)) g_data_getbytes)(data);
                int sz = ((int (*)(void *)) g_data_getsize)(data);
                if (b && sz > 0 && save_defer_enqueue(path, b, (unsigned) sz))
                    return 1;
            }
        }
    }
    h_unpatch(&hk_wdata);
    int r = ((int (*)(void *, void *, void *)) hk_wdata.addr)(self, data, strref);
    h_repatch(&hk_wdata);
    return r;
}

/* ------------------------------------------------------------------ */
/* touch input from the Vita pad                                       */
/* ------------------------------------------------------------------ */
/* The game is a touch-only mobile title, and on Android touches arrive
   through the Java layer.  We synthesize them from the pad instead:
   X / START produce a tap, the left stick drags.                     */
static void (*g_touch_begin)(void *, void *, int, float, float);
static void (*g_ctrl_connected)(void *, void *, void *, int);
static void (*g_ctrl_button)(void *, void *, void *, int, int, int, float, int);
static void (*g_ctrl_axis)(void *, void *, void *, int, int, float, int);
static void *g_ctrl_name;
/* nativeTouchesMove(JNIEnv*, jobject, jintArray ids, jfloatArray xs, jfloatArray ys)
   -- this engine's Android signature takes arrays (unlike begin/end which stay scalar) */
static void (*g_touch_move)(void *, void *, void *, void *, void *);
static void (*g_touch_end)(void *, void *, int, float, float);
static int g_touch_down;
static float g_touch_x = 480.0f, g_touch_y = 272.0f;

#define SC_TOUCH_MAX 4

static int g_touch_active[SC_TOUCH_MAX];
/* tap tracking for the avatar store's touch-select (real touchscreen only) */
static float g_tap_x0[SC_TOUCH_MAX], g_tap_y0[SC_TOUCH_MAX], g_tap_md[SC_TOUCH_MAX];
static unsigned long long g_tap_t0[SC_TOUCH_MAX];
static float g_touch_mx[SC_TOUCH_MAX], g_touch_my[SC_TOUCH_MAX];

/* run a snippet of JS in the engine (used by the avatar-store picker) */
static void eval_js(const char *code) {
    extern JNIEnv jni;
    static void *ev;
    if (!ev) ev = (void *) so_symbol(&so_mod,
        "Java_org_cocos2dx_lib_Cocos2dxJavascriptJavaBridge_evalString");
    if (!ev) return;
    jstring s = jni->NewStringUTF(&jni, code);
    if (s) ((void (*)(void *, void *, jstring)) ev)(&jni, NULL, s);
}

/* call cc.__avTap(x,y) (defined in the unlock eval JS) with the raw screen
   coordinates of a tap (960x544 space; JS divides by 2). */
static void eval_avtap(int x, int y) {
    char b[96]; int k = 0;
    const char *t = "try{cc.__avTap("; while (*t) b[k++] = *t++;
    { int v = x; char d[12]; int m = 0;
      if (!v) d[m++] = '0';
      while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
      while (m) b[k++] = d[--m]; }
    b[k++] = ',';
    { int v = y; char d[12]; int m = 0;
      if (!v) d[m++] = '0';
      while (v) { d[m++] = (char) ('0' + v % 10); v /= 10; }
      while (m) b[k++] = d[--m]; }
    t = ")}catch(e){}"; while (*t) b[k++] = *t++;
    b[k] = 0;
    eval_js(b);
}

/* Avatar store: the game's own grid selector cannot reach the avatar cells
   (it only ever activates btnRestore / btnBuyAll), so we add our own picker:
   while LyAvatarStore is open, SQUARE = next avatar, TRIANGLE = previous. */
/* avatar store picker: JS helpers cc.__avMove(d) / cc.__avConfirm() are
   defined in the unlock eval JS below (branch _rec_probes_left == 3).
   They gate on LyAvatarStore.isShow; D-pad moves through the avatars
   (cell.select(), the game's own select path), SQUARE confirms (closes). */
static void input_poll(void) {
    extern JNIEnv jni;
    static int inited;
    if (!g_touch_begin)
        return;
    if (!inited) {
        int rs = sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
        int rc = sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
        SceTouchData probe;
        int rp = sceTouchPeek(SCE_TOUCH_PORT_FRONT, &probe, 1);
        char b[96]; int k = 0;
        const char *t = "input: init touch="; while (*t) b[k++] = *t++;
        b[k++] = (char) ('0' + (rs < 0 ? 9 : 0));
        t = " ctrl="; while (*t) b[k++] = *t++;
        b[k++] = (char) ('0' + (rc < 0 ? 9 : 0));
        t = " peek="; while (*t) b[k++] = *t++;
        b[k++] = (char) ('0' + (rp < 0 ? 9 : 0));
        t = " reports="; while (*t) b[k++] = *t++;
        b[k++] = (char) ('0' + (probe.reportNum > 9 ? 9 : probe.reportNum));
        b[k] = 0;
        stage_log(b);
        inited = 1;
    }

    /* ---- real front touchscreen (Vita has a capacitive panel) ---- */
    SceTouchData tdata;
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &tdata, 1) >= 0) {
        unsigned seen = 0;
        for (unsigned i = 0; i < tdata.reportNum && i < SC_TOUCH_MAX; ++i) {
            int id = (int) tdata.report[i].id % 4;                 /* stable finger id */
            float x = (float) tdata.report[i].x * 1124.0f / 1920.0f;
            float y = (float) tdata.report[i].y * 637.0f / 1088.0f;
            if (x < 0) x = 0;
            if (y < 0) y = 0;
            if (x > 1123.0f) x = 1123.0f;
            if (y > 636.0f) y = 636.0f;
            if (id < 0) id = 0;
            seen |= 1u << id;
            if (!g_touch_active[id]) {
                g_touch_active[id] = 1;
                g_touch_begin(&jni, NULL, id, x, y);
                log_hex2("input: touch begin", (unsigned) x, (unsigned) y);
                g_tap_x0[id] = x; g_tap_y0[id] = y; g_tap_md[id] = 0;
                g_touch_mx[id] = x; g_touch_my[id] = y;
                g_tap_t0[id] = (unsigned long long) sceKernelGetProcessTimeWide();
            } else {
                float mdx = x - g_touch_mx[id], mdy = y - g_touch_my[id];
                if (mdx < 0) mdx = -mdx;
                if (mdy < 0) mdy = -mdy;
                if (1) {
                g_touch_mx[id] = x; g_touch_my[id] = y;
                static jintArray tids; static jfloatArray txs, tys;
                if (!tids) {
                    tids = jni->NewIntArray(&jni, 4);
                    txs = jni->NewFloatArray(&jni, 4);
                    tys = jni->NewFloatArray(&jni, 4);
                }
                if (tids && txs && tys) {
                    int tid = id; float tx = x, ty = y;
                    jni->SetIntArrayRegion(&jni, tids, 0, 1, &tid);
                    jni->SetFloatArrayRegion(&jni, txs, 0, 1, &tx);
                    jni->SetFloatArrayRegion(&jni, tys, 0, 1, &ty);
                    g_touch_move(&jni, NULL, tids, txs, tys);
                    { float ddx = x - g_tap_x0[id], ddy = y - g_tap_y0[id];
                      if (ddx < 0) ddx = -ddx;
                      if (ddy < 0) ddy = -ddy;
                      if (ddx + ddy > g_tap_md[id]) g_tap_md[id] = ddx + ddy; }
                }
                }
            }
        }
        for (int id = 0; id < SC_TOUCH_MAX; ++id) {
            if (g_touch_active[id] && !(seen & (1u << id))) {
                g_touch_active[id] = 0;
                g_touch_end(&jni, NULL, id, g_touch_mx[id], g_touch_my[id]);
                stage_log("input: touch end");
            }
        }
    }

    /* ---- gamepad: consume ALL buffered samples so presses during a long
       frame are not lost (peek only shows the current instant) ---- */
    static SceCtrlData prev_pad;
    static int pad_inited;
    {
        SceCtrlData pads[1];
        int np = sceCtrlPeekBufferPositive(0, pads, 1);
        if (np < 0) np = 0;
        if (!pad_inited) { pad_inited = 1; if (np > 0) prev_pad = pads[0]; }
        for (int pi = 0; pi < np; ++pi) {
            SceCtrlData pad = pads[pi];

        /* synthetic centre tap removed: it collided with the gamepad selector (killed the
           vee.Controller _onA on the first press and clicked the centre LevelCell). */
        if (pad.buttons != prev_pad.buttons) {
            char pb[64]; int pk = 0;
            const char *pt = "input: pad buttons="; while (*pt) pb[pk++] = *pt++;
            unsigned pv = pad.buttons; char pd[12]; int pm = 0;
            if (!pv) pd[pm++] = '0';
            while (pv) { pd[pm++] = (char) ('0' + pv % 10); pv /= 10; }
            while (pm) pb[pk++] = pd[--pm];
            pb[pk] = 0;
            stage_log(pb);
        }
        if (g_ctrl_button && g_ctrl_name && pad.buttons != prev_pad.buttons) {
            /* L (LEFT_SHOULDER=1015) is mapped by the game to the "buy moon
               world" button on the level-select screen — the IAP flow hangs on
               this port and leaves no way out, so L is not forwarded at all.
               (In game it was the old REC-record button, which is also dead.) */
            static const unsigned bm_mask[12] = { SCE_CTRL_CIRCLE, SCE_CTRL_CROSS, SCE_CTRL_SQUARE, SCE_CTRL_TRIANGLE,
                                                  SCE_CTRL_UP, SCE_CTRL_DOWN, SCE_CTRL_LEFT, SCE_CTRL_RIGHT,
                                                  0u, SCE_CTRL_RTRIGGER, SCE_CTRL_START, SCE_CTRL_SELECT };
            static const int bm_code[12] = { 1004, 1005, 1014, 1008, 1010, 1011, 1012, 1013, 1015, 1016, 1021, 1022 };
            unsigned diff = pad.buttons ^ prev_pad.buttons;
            for (int i = 0; i < 12; ++i)
                if (diff & bm_mask[i]) {
                    g_ctrl_button(&jni, NULL, g_ctrl_name, 0, bm_code[i], (pad.buttons & bm_mask[i]) ? 1 : 0, 0.0f, 0);
                    
                }
            /* avatar store: DOWN = next avatar, UP = previous (one at a time).
               LEFT/RIGHT are left to the game itself (pageToLeft / pageToRight). */
            unsigned newp = pad.buttons & diff;
            if (newp & SCE_CTRL_DOWN) eval_js("try{cc.__G(0,1)}catch(e){}");
            else if (newp & SCE_CTRL_UP) eval_js("try{cc.__G(0,-1)}catch(e){}");
            else if (newp & SCE_CTRL_LEFT) eval_js("try{cc.__G(-1,0)}catch(e){}");
            else if (newp & SCE_CTRL_RIGHT) eval_js("try{cc.__G(1,0)}catch(e){}");
            else if (newp & (SCE_CTRL_CROSS | SCE_CTRL_SQUARE)) eval_js("try{cc.__O()}catch(e){}");
            else if (newp & SCE_CTRL_CIRCLE) eval_js("try{cc.__Pk()}catch(e){}");
        }
        prev_pad = pad;
        }
    }
}


/* ------------------------------------------------------------------ */
/* audio self test: drive our own OpenSLES implementation directly      */
/* ------------------------------------------------------------------ */
extern int sc_slCreateEngine(void **pEngine, unsigned numOptions, const void *options,
                             unsigned numInterfaces, const void **ids, const int *required);
extern const void *sc_SL_IID_ENGINE;
extern const void *sc_SL_IID_PLAY;
extern const void *sc_SL_IID_ANDROIDSIMPLEBUFFERQUEUE;

typedef struct { int (*Realize)(void *, int); int (*Resume)(void *, int);
                 int (*GetState)(void *, uint32_t *);
                 int (*GetInterface)(void *, const void *, void **);
                 void (*Destroy)(void *); } sc_obj_vt;
typedef struct { void *f[15]; } sc_eng_vt;      /* only CreateAudioPlayer is used */
typedef struct { void *f[13]; } sc_play_vt;
typedef struct { void *f[8]; } sc_bq_vt;

static void audio_selftest(void) {
    void *eng = 0, *mix = 0, *player = 0;
    void *eng_itf = 0, *play_itf = 0, *bq_itf = 0;
    int r = sc_slCreateEngine(&eng, 0, 0, 0, 0, 0);
    log_dec("audio: slCreateEngine", r);
    if (r || !eng) return;

    const sc_obj_vt *ov = (const sc_obj_vt *) *(void **) eng;
    r = ov->Realize(eng, 0);
    log_dec("audio: engine realize", r);
    r = ov->GetInterface(eng, sc_SL_IID_ENGINE, &eng_itf);
    log_dec("audio: get engine itf", r);
    if (r || !eng_itf) return;

    const sc_eng_vt *ev = (const sc_eng_vt *) *(void **) eng_itf;
    /* CreateOutputMix is slot 7, CreateAudioPlayer slot 2 */
    int (*create_mix)(void *, void **, unsigned, const void **, const int *) = (void *) ev->f[7];
    int (*create_player)(void *, void **, const void *, const void *, unsigned,
                         const void **, const int *) = (void *) ev->f[2];
    r = create_mix(eng_itf, &mix, 0, 0, 0);
    log_dec("audio: create output mix", r);
    if (mix) ((const sc_obj_vt *) *(void **) mix)->Realize(mix, 0);

    r = create_player(eng_itf, &player, 0, 0, 0, 0, 0);
    log_dec("audio: create player", r);
    if (r || !player) return;

    const sc_obj_vt *pv = (const sc_obj_vt *) *(void **) player;
    pv->Realize(player, 0);
    r = pv->GetInterface(player, sc_SL_IID_PLAY, &play_itf);
    log_dec("audio: get play itf", r);
    r = pv->GetInterface(player, sc_SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &bq_itf);
    log_dec("audio: get bq itf", r);
    if (!play_itf || !bq_itf) return;

    const sc_bq_vt *bq = (const sc_bq_vt *) *(void **) bq_itf;
    const sc_play_vt *pl = (const sc_play_vt *) *(void **) play_itf;
    int (*enqueue)(void *, const void *, uint32_t) = (void *) bq->f[0];
    int (*set_state)(void *, uint32_t) = (void *) pl->f[0];

    /* two seconds of 440 Hz, 44100 Hz stereo 16-bit */
    static short tone[44100 * 2 * 2];
    for (int i = 0; i < 44100 * 2; ++i) {
        short v = (short) ((i % 100) < 50 ? 8000 : -8000);   /* square-ish, audible */
        tone[i * 2 + 0] = v;
        tone[i * 2 + 1] = v;
    }
    r = enqueue(bq_itf, tone, sizeof(tone));
    log_dec("audio: enqueue", r);
    r = set_state(play_itf, 3);                              /* SL_PLAYSTATE_PLAYING */
    log_dec("audio: play", r);
    stage_log("audio: self test done (expect a tone)");
}


/* ------------------------------------------------------------------ */
/* GL self test: can any shader program be patched in this process?    */
/* ------------------------------------------------------------------ */
static void gl_selftest(void) {
    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    log_dec("gltest: create vs", (int) vs);
    const char *vsrc = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
    glShaderSource(vs, 1, &vsrc, NULL);
    glCompileShader(vs);
    log_dec("gltest: compile vs err", (int) glGetError());

    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    const char *fsrc = "void main() { gl_FragColor = vec4(1.0, 0.5, 0.0, 1.0); }\n";
    glShaderSource(fs, 1, &fsrc, NULL);
    glCompileShader(fs);
    log_dec("gltest: compile fs err", (int) glGetError());

    GLuint pr = glCreateProgram();
    glAttachShader(pr, vs);
    glAttachShader(pr, fs);
    glBindAttribLocation(pr, 0, "p");
    glLinkProgram(pr);
    log_dec("gltest: link err", (int) glGetError());
    log_dec("gltest: program", (int) pr);
    stage_log("gltest: done");
}


/* Log every C++ exception thrown inside the engine: the game aborts in
   __verbose_terminate_handler and this is the only way to see what escaped. */
static so_hook hk_cxa_throw;

static void hk_cxa_throw_fn(void *ex, void *tinfo, void (*dest)(void *)) {
    mark_step(g_progress);
    const char *name = tinfo ? ((const char **) tinfo)[1] : "?";
    char b[200]; int k = 0;
    const char *t = "THROWN: "; while (*t) b[k++] = *t++;
    for (const char *q = name; q && *q && k < 190; ++q)
        b[k++] = *q;
    b[k] = 0;
    stage_log(b);
    stage_log_flush();

    h_unpatch(&hk_cxa_throw);
    ((void (*)(void *, void *, void (*)(void *))) hk_cxa_throw.addr)(ex, tinfo, dest);
    /* __cxa_throw never returns; keep the repatch as a safeguard only. */
    h_repatch(&hk_cxa_throw);
}

/* js::Compile(cx, obj, options, chars, length, rval) -- logs what source the
   engine is actually trying to compile (the file read path has been suspect). */
static int hk_compile_fn(void *cx, const void *obj, const void *opts,
                         const char *chars, unsigned length, void *out) {
    char b[220]; int k = 0, i;
    const char *t = "hook: JS::Compile len="; while (*t) b[k++] = *t++;
    unsigned v = length; char d[12]; int m = 0;
    if (!v) d[m++] = '0';
    while (v) { d[m++] = (char)('0' + v % 10); v /= 10; }
    while (m) b[k++] = d[--m];
    t = " src="; while (*t) b[k++] = *t++;
    if (!chars) {
        b[k++]='N'; b[k++]='U'; b[k++]='L'; b[k++]='L';
    } else {
        for (i = 0; i < 24 && i < (int) length; ++i) {
            char c = chars[i];
            b[k++] = (c >= 32 && c < 127) ? c : '.';
        }
    }
    b[k] = 0;
    mark_step(70);
    stage_log(b);

    h_unpatch(&hk_compile);
    int r = ((int (*)(void *, const void *, const void *, const char *, unsigned, void *))
                hk_compile.addr)(cx, obj, opts, chars, length, out);
    h_repatch(&hk_compile);
    log_dec(r ? "hook: JS::Compile OK" : "hook: JS::Compile FAILED", r);
    return r;
}

static void install_stack_base_hook(void) {
    uintptr_t anchor = so_symbol(&so_mod,
        "_ZN2JS13ForOfIterator4nextENS_13MutableHandleINS_5ValueEEEPb");
    if (!anchor) { stage_log("patch: stack-base anchor MISSING"); return; }

    install_hook_at(&hk_stackbase, anchor + SB_ANCHOR_OFF, (uintptr_t)hk_stackbase_fn);

    unsigned *branch = (unsigned *)(anchor + SB_BRANCH_OFF);
    const unsigned nop = 0xE1A00000u;
    if (*branch != 0x0A00000Cu) {
        log_hex2("patch: stack-probe branch mismatch", *branch, 0);
        return;
    }
    kuKernelCpuUnrestrictedMemcpy(branch, &nop, 4);
    kuKernelFlushCaches(branch, 4);
    stage_log("patch: JS stack probe forced to pthread path");

    /* InitRuntimeNumberState (text 0xd5194c) and the Date/Time cache init
       (text 0xde0b30) run right after the locale getenv()s. */
    install_hook_at(&hk_numberstate, anchor + 0x39C8u, (uintptr_t)hk_numberstate_fn);
    uintptr_t dtanchor = so_symbol(&so_mod,
        "_ZN2JS25DeflateStringToUTF8BufferEP12JSFlatStringN7mozilla9RangedPtrIcEE");
    if (dtanchor)
        install_hook_at(&hk_datetime, dtanchor + 0x590u, (uintptr_t)hk_datetime_fn);
    else
        stage_log("hook: datetime anchor MISSING");
}

static void install_hook_at(so_hook *h, uintptr_t a, uintptr_t dst) {
    if (!a) { stage_log("hook: MISSING address"); return; }
    *h = hook_addr(a, dst);
    log_hex2("hook: installed", (unsigned)a, (unsigned)dst);
}

/* Follow a `b <target>` thunk (JS_NewContext is a 4-byte `b js::NewContext`).
   We must not hook the thunk itself: 8 bytes there would clobber the first
   instruction of JS_DestroyContext right behind it. */
static uintptr_t follow_arm_branch(uintptr_t a) {
    unsigned w = *(volatile unsigned *)a;
    if ((w & 0xFF000000u) == 0xEA000000u) {
        int imm = (int)(w & 0xFFFFFFu);
        if (imm & 0x800000)
            imm -= 0x1000000;
        return (uintptr_t)((int)a + 8 + (imm << 2));
    }
    return 0;
}

static void install_hook(so_hook *h, const char *sym, uintptr_t dst) {
    uintptr_t a = so_symbol(&so_mod, sym);
    if (!a) {
        char b[200]; int k = 0;
        const char *t = "hook: MISSING symbol "; while (*t) b[k++] = *t++;
        for (const char *p = sym; *p && k < 150; p++) b[k++] = *p;
        b[k] = 0;
        stage_log(b);
        return;
    }
    *h = hook_addr(a, dst);
    log_hex2("hook: installed", (unsigned)a, (unsigned)(uintptr_t)dst);
}

/* Turn off IonMonkey/Baseline: the JS JIT needs executable memory (our mmap
   returns plain heap) and ARM icache maintenance, neither of which exists on
   this platform.  Both are enabled by ScriptingCore::createGlobalContext()
   with `mov r1, #1` right before setIon()/setBaseline(); patch, don't call. */
/* Baseline JIT needs executable memory (see reimpl/mem.c mmap_exec) and
   icache maintenance.  SpiderMonkey's ARM cacheFlush uses the Linux private
   syscall `svc 0` with r7=0xf0002 -- on Vita that is a random SCE syscall,
   so NOP the three svc sites and route AutoFlushICache::flush (0xbc356c)
   to kuKernelFlushCaches.  Every flushed range is also appended to
   ux0:data/jitdump.bin (first 4 MB) so the generated code can be disassembled. */
/* Pure icache hooks: NO file IO and NO logging inside (an sceIoOpen issued from
   the flush hook hung the main thread inside JS::Compile of a 79 KB script).
   Counters are printed from the 10 s prof block on the main loop instead. */
static volatile unsigned g_jitflush_n, g_jitflush_big, g_jitdtor_n;
static volatile unsigned long long g_jitflush_bytes, g_jitdtor_bytes;

static void jit_afc_flush_fn(uintptr_t start, uintptr_t len) {
    if (start && len) {
        kuKernelFlushCaches((void *) start, (SceSize) len);
        g_jitflush_n++;
        g_jitflush_bytes += len;
        if (len >= 256) g_jitflush_big++;
    }
}

/* ~AutoFlushICache(): fields are start(+0), stop(+4), inhibit(+12).  The original
   did `if (!inhibit && start) cacheFlush(start, stop-start)` via svc 0 (we NOPed
   that svc) and then restored the TLS prev_ pointer.  So flush here and still call
   the original body to do the TLS restore. */
static so_hook hk_afc_dtor;
static void jit_afc_dtor_fn(void *self)
{
    uintptr_t start = *(uintptr_t *) self;
    uintptr_t stop  = *(uintptr_t *) ((char *) self + 4);
    unsigned char inhibit = *((unsigned char *) self + 12);
    if (!inhibit && start && stop > start) {
        kuKernelFlushCaches((void *) start, (SceSize) (stop - start));
        g_jitdtor_n++;
        g_jitdtor_bytes += (unsigned long long) (stop - start);
    }
    h_unpatch(&hk_afc_dtor);
    ((void (*)(void *)) hk_afc_dtor.addr)(self);
    h_repatch(&hk_afc_dtor);
}

static void install_jit_icache_fix(void) {
    uintptr_t b = (uintptr_t) so_mod.load_addr;
    unsigned *s1 = (unsigned *) (b + 0xbc35b8u);
    unsigned *s2 = (unsigned *) (b + 0xbc35f4u);
    unsigned *s3 = (unsigned *) (b + 0xbc36b8u);
    const unsigned svc0 = 0xEF000000u, nop = 0xE320F000u;
    if (*s1 == svc0 && *s2 == svc0 && *s3 == svc0) {
        kuKernelCpuUnrestrictedMemcpy(s1, &nop, 4);
        kuKernelCpuUnrestrictedMemcpy(s2, &nop, 4);
        kuKernelCpuUnrestrictedMemcpy(s3, &nop, 4);
        kuKernelFlushCaches(s1, 4);
        kuKernelFlushCaches(s2, 4);
        kuKernelFlushCaches(s3, 4);
        stage_log("patch: JS JIT icache svc NOPed");
    } else {
        log_hex2("patch: jit svc mismatch", *s1, *s2);
    }
    {
        so_hook h = hook_addr(b + 0xbc356cu, (uintptr_t) jit_afc_flush_fn);
        (void) h;
    }
    install_hook_at(&hk_afc_dtor, b + 0xbc366cu, (uintptr_t) jit_afc_dtor_fn);
    stage_log("patch: JIT icache flush + dtor hooked");
}

static void disable_js_jit(void) {
    uintptr_t cgc = so_symbol(&so_mod, "_ZN13ScriptingCore19createGlobalContextEv");
    if (!cgc) { stage_log("patch: createGlobalContext MISSING"); return; }
    const unsigned off_ion = 0x166b4a0 - 0x166b340;
    const unsigned off_baseline = 0x166b4c0 - 0x166b340;
    const unsigned mov_r1_1 = 0xE3A01001u, mov_r1_0 = 0xE3A01000u;
    unsigned *p1 = (unsigned *)(cgc + off_ion);
    unsigned *p2 = (unsigned *)(cgc + off_baseline);
    if (*p1 != mov_r1_1 || *p2 != mov_r1_1) {
        log_hex2("patch: JIT pattern mismatch", *p1, *p2);
        return;
    }
    kuKernelCpuUnrestrictedMemcpy(p1, &mov_r1_0, 4);
    kuKernelFlushCaches(p1, 4);
    /* Baseline (p2) stays enabled (Ion ON measured no better -> back to Baseline-only). */
    stage_log("patch: JS JIT Ion OFF / Baseline ON");
}



static void mem_log(const char *tag) {
    SceKernelFreeMemorySizeInfo info;
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) == 0) {
        char buf[128]; int n = 0;
        const char *p1 = tag; while (*p1 && n < 60) buf[n++] = *p1++;
        buf[n++] = ' '; buf[n++] = 'f'; buf[n++] = 'r'; buf[n++] = 'e'; buf[n++] = 'e'; buf[n++] = '=';
        unsigned v = info.size_user / 1024; char d[12]; int m = 0;
        if (!v) d[m++] = '0';
        while (v) { d[m++] = (char)('0' + v % 10); v /= 10; }
        while (m) buf[n++] = d[--m];
        buf[n++] = 'K'; buf[n++] = '\n'; buf[n] = 0;
        stage_log(buf);
    }
}

/* One persistent descriptor plus a bounded spin lock: opening/closing the file
   for every line made the FAT driver deadlock when several engine threads were
   logging at the same time. */
static SceUID g_log_fd = -1;
static volatile int g_log_busy;
static unsigned g_log_lines;

/* Buffered, timestamped log: every line goes "<us_since_boot> <msg>\n" into a
   16KB buffer and is flushed on size / 2s.  A 4KB/200ms rule made the card
   pay ~20ms per flush 891 times in one session (17s total, ~2s of the load
   screens alone); bigger batches and a longer timer cut most of that. */
static char g_log_buf[16384];
static unsigned g_log_len;
static unsigned long long g_log_last_flush;

static void stage_log_flush_locked(void)
{
    if (g_log_len && g_log_fd >= 0) {
        unsigned long long _tw = (unsigned long long) sceKernelGetProcessTimeWide();
        sceIoWrite(g_log_fd, g_log_buf, g_log_len);
        g_log_wr_us += (unsigned long long) sceKernelGetProcessTimeWide() - _tw;
        ++g_log_wr_n;
        g_log_len = 0;
    }
    g_log_last_flush = (unsigned long long) sceKernelGetProcessTimeWide();
}

/* Any thread may call this at critical points (fatal / watchdog dump). */
void stage_log_flush(void)
{
    if (__sync_lock_test_and_set(&g_log_busy, 1))
        return;
    stage_log_flush_locked();
    __sync_lock_release(&g_log_busy);
}

/* A1: after boot only a few compact summary lines are worth the card write
   (the run-2026 log was 162 KB / 100 s -> 1710 ms of synchronous sceIoWrite). */
static int log_quiet_keep(const char *m)
{
    if (!strncmp(m, "vgl: ", 5)) {
        const char *t = m + 5;
        if (!strncmp(t, "prof frame us", 13) || !strncmp(t, "prof render us", 14)
            || !strncmp(t, "prof f33 n", 10) || !strncmp(t, "prof f50 n", 10)
            || !strncmp(t, "gc inc ", 7)
            || !strncmp(t, "prof f20 n", 10) || !strncmp(t, "slowframe us", 12)
            || !strncmp(t, "hit33 us", 8) || !strncmp(t, "gc scene ms", 11)
            || !strncmp(t, "prof act", 8) || !strncmp(t, "prof sch", 8)
            || !strncmp(t, "prof tts", 8) || !strncmp(t, "prof am", 7)
            || !strncmp(t, "prof seq", 8) || !strncmp(t, "prof cf", 7)
            || !strncmp(t, "prof su", 7)
            || !strncmp(t, "jit ", 4)
            || !strncmp(t, "prof draw", 9) || !strncmp(t, "prof verts", 10))
            return 1;
        return 0;
    }
    if (!strncmp(m, "trace: frame", 12)) return 1;
    if (!strncmp(m, "watchdog", 8)) return 1;
    if (!strncmp(m, "stage:", 6)) return 1;
    if (!strncmp(m, "FASTTEX", 7)) return 1;
    return 0;
}

static void stage_log(const char *msg)
{
    if (g_log_fd < 0) {
        g_log_fd = sceIoOpen("ux0:data/soloader.log",
                             SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
        if (g_log_fd < 0)
            return;
        g_log_len = 0;
        g_log_last_flush = (unsigned long long) sceKernelGetProcessTimeWide();
    }
    if (g_log_quiet && !log_quiet_keep(msg))
        return;
    if (++g_log_lines > 30000)
        return;

    unsigned spins = 0;
    while (__sync_lock_test_and_set(&g_log_busy, 1)) {
        if (++spins > 2000000)   /* some thread wedged: drop instead of blocking */
            return;
    }

    unsigned long long now = (unsigned long long) sceKernelGetProcessTimeWide();
    unsigned ms = (unsigned) (now / 1000ull);
    char line[512];
    int k = 0;
    char d[16]; int m = 0;
    if (!ms) d[m++] = '0';
    while (ms && m < 15) { d[m++] = (char) ('0' + ms % 10); ms /= 10; }
    while (m) line[k++] = d[--m];
    line[k++] = ' ';
    for (const char *q = msg; *q && k < (int) sizeof(line) - 2; ++q)
        line[k++] = *q;
    line[k++] = '\n';

    if (g_log_len + (unsigned) k > sizeof(g_log_buf))
        stage_log_flush_locked();
    if ((unsigned) k <= sizeof(g_log_buf)) {
        memcpy(g_log_buf + g_log_len, line, k);
        g_log_len += (unsigned) k;
    } else {
        sceIoWrite(g_log_fd, line, k);
    }
    if (g_log_len >= sizeof(g_log_buf) - 600 || now - g_log_last_flush > 5000000ull)
        stage_log_flush_locked();
    __sync_lock_release(&g_log_busy);
}

extern JNIEnv jni;





/* ------------------------------------------------------------------ */
/* GXM/GL self test mode:                                              */
/*   ux0:data/supercat/testmode.txt exists -> skip the game entirely,  */
/*   initialise GL, clear the screen magenta and swap frames.          */
/*   Running this in Vita3K tells us whether our GL usage itself is    */
/*   wrong, or whether the hardware driver is the difference.          */
/* ------------------------------------------------------------------ */
static int run_gl_selftest(void) {
    SceUID fd = sceIoOpen(DATA_PATH "testmode.txt", SCE_O_RDONLY, 0);
    if (fd < 0)
        return 0;
    sceIoClose(fd);

    stage_log("selftest: start");
    gl_init();
    stage_log("selftest: gl_init done");

    for (int i = 0; i < 1500; ++i) {
        glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        gl_swap();
        sceKernelDelayThread(16000);
    }

    stage_log("selftest: finished");
    sceKernelExitProcess(0);
    return 1;
}

volatile int g_frames_volatile = 0;

static SceUID g_splash_uid = -1;
static int g_splash_rc = -1;

static void show_boot_splash(void) {
    const int w = 960, h = 544;
    SceUID uid = sceKernelAllocMemBlock("bootsplash", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, w * h * 4 + 65536, NULL);
    if (uid < 0) uid = sceKernelAllocMemBlock("bootsplash", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, w * h * 4 + 65536, NULL);
    if (uid < 0) { g_splash_rc = -2; return; }
    g_splash_uid = uid;
    void *base = NULL;
    if (sceKernelGetMemBlockBase(uid, &base) < 0) return;
    unsigned int addr = ((unsigned int) base + 4095u) & ~4095u;
    SceUID fd = sceIoOpen(DATA_PATH "boot.rgba", SCE_O_RDONLY, 0);
    if (fd < 0) return;
    char *p = (char *) addr;
    int total = w * h * 4, got = 0;
    while (got < total) { int r = sceIoRead(fd, p + got, total - got); if (r <= 0) break; got += r; }
    sceIoClose(fd);
    SceDisplayFrameBuf fb;
    memset(&fb, 0, sizeof(fb));
    fb.size = sizeof(fb);
    fb.base = (void *) addr;
    fb.pitch = w;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = w;
    fb.height = h;
    g_splash_rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
}

/* Self-heal plaintext .o saves.  The game's save format is
   DecryptFromFile's: [key byte][len 4B big-endian] then 200-byte blocks XORed
   with "VEeWoSTuDiO_2014"[(i+key)&15].  If a raw-JSON file ever ends up in
   VeeData.o/sulavPiv.o (happened 2026-12-23 16:43: DecryptFromFile turned it
   into garbage, main.js failed and the next boot was a black screen), wrap it
   back into the encrypted format before the engine reads it. */
static void fix_plain_save(const char *path) {
    static const unsigned char tbl[16] = {'V','E','e','W','o','S','T','u','D','i','O','_','2','0','1','4'};
    /* static buffers: this runs before soloader_init_all (no malloc dependency) */
    static unsigned char buf[65536];
    static unsigned char out[65536 + 5];
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return;
    int sz = (int) sceIoLseek(fd, 0, SCE_SEEK_END);
    if (sz < 3 || sz > 65536) { sceIoClose(fd); return; }
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    int rd = (int) sceIoRead(fd, buf, (SceSize) sz);
    sceIoClose(fd);
    if (rd != sz || buf[0] != '{') return;
    unsigned key = 37;
    out[0] = (unsigned char) key;
    out[1] = (unsigned char) (sz >> 24); out[2] = (unsigned char) (sz >> 16);
    out[3] = (unsigned char) (sz >> 8);  out[4] = (unsigned char) sz;
    for (int off = 0; off < sz; off += 200) {
        int ch = sz - off; if (ch > 200) ch = 200;
        for (int i = 0; i < ch; ++i)
            out[5 + off + i] = (unsigned char) (buf[off + i] ^ tbl[(i + (int) key) & 15]);
    }
    SceUID wf = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (wf >= 0) {
        sceIoWrite(wf, out, (SceSize) (sz + 5));
        sceIoClose(wf);
        stage_log("fixplain: re-encrypted plaintext save");
    }
}

int main() {
    show_boot_splash();
    {
        SceUID fd = sceIoOpen("ux0:data/soloader_boot.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (fd >= 0) { const char m[] = "main() entered\n"; sceIoWrite(fd, m, sizeof(m) - 1); sceIoClose(fd); }
    }
    {
        /* fresh log per run */
        SceUID fd = sceIoOpen("ux0:data/soloader.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (fd >= 0) { const char m[] = "==== run start ====\n"; sceIoWrite(fd, m, sizeof(m) - 1); sceIoClose(fd); }
    }
    {
        SceUID fd = sceIoOpen("ux0:data/soloader.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
        if (fd >= 0) { const char m[] = "stage: before init\n"; sceIoWrite(fd, m, sizeof(m) - 1); sceIoClose(fd); }
    }
    load_cfg();
    /* Raise the SoC clocks to the factory maximum.  The default profile is
       333 MHz CPU; 444/222/222/166 is the highest the user-facing power API
       allows (same values PSVshell etc. set).  Log before/after so the log
       shows whether the clock actually changed. */
    {
        int a0 = scePowerGetArmClockFrequency();
        int b0 = scePowerGetBusClockFrequency();
        int g0 = scePowerGetGpuClockFrequency();
        int x0 = scePowerGetGpuXbarClockFrequency();
        int ra = scePowerSetArmClockFrequency(444);
        int rb = scePowerSetBusClockFrequency(222);
        int rg = scePowerSetGpuClockFrequency(222);
        int rx = scePowerSetGpuXbarClockFrequency(166);
        log_dec("clock arm before", a0);
        log_dec("clock bus before", b0);
        log_dec("clock gpu before", g0);
        log_dec("clock xbar before", x0);
        log_dec("clock arm set rc", ra);
        log_dec("clock bus set rc", rb);
        log_dec("clock gpu set rc", rg);
        log_dec("clock xbar set rc", rx);
        log_dec("clock arm after", scePowerGetArmClockFrequency());
        log_dec("clock bus after", scePowerGetBusClockFrequency());
        log_dec("clock gpu after", scePowerGetGpuClockFrequency());
        log_dec("clock xbar after", scePowerGetGpuXbarClockFrequency());
    }
    log_dec("boot splash uid", g_splash_uid);
    log_dec("boot splash rc", g_splash_rc);
    {
        SceUID rf = sceIoOpen(DATA_PATH "rawtest.txt", SCE_O_RDONLY, 0);
        if (rf >= 0) {
            sceIoClose(rf);
            extern int rawtest_run(void);
            rawtest_run();
            sceKernelExitProcess(0);
            return 0;
        }
    }
    if (run_gl_selftest())
        return 0;

    mem_log("stage: before init");
    fix_plain_save("ux0:data/supercat/VeeData.o");
    fix_plain_save("ux0:data/supercat/sulavPiv.o");
    soloader_init_all();
    {
        SceUID th = sceKernelCreateThread("watchdog", watchdog_thread,
                                          0x10000100, 0x2000, 0, 0, NULL);
        if (th >= 0) sceKernelStartThread(th, 0, NULL);
        stage_log(th >= 0 ? "stage: watchdog started" : "stage: watchdog FAILED");
    }
    {
        void *tp = malloc(32 * 1024 * 1024);
        stage_log(tp ? "probe: malloc 32MB OK" : "probe: malloc 32MB FAILED");
        if (tp) free(tp);
    }
    {
        int freeb = sceKernelGetThreadStackFreeSize(sceKernelGetThreadId());
        log_dec("probe: main thread stack free (bytes)", freeb);
    }

    {
        jclass c = jni->FindClass(&jni, "org/cocos2dx/lib/Cocos2dxHelper");
        stage_log(c ? "probe: FindClass OK" : "probe: FindClass NULL");
        if (c) {
            jmethodID m = jni->GetStaticMethodID(&jni, c, "getCocos2dxWritablePath", "()Ljava/lang/String;");
            stage_log(m ? "probe: GetStaticMethodID OK" : "probe: GetStaticMethodID NULL");
            if (m) {
                jobject o = jni->CallStaticObjectMethod(&jni, c, m);
                stage_log(o ? "probe: CallStaticObjectMethod OK" : "probe: CallStaticObjectMethod NULL");
            }
        }
    }

    {
        SceUID fd = sceIoOpen("ux0:data/soloader.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
        if (fd >= 0) { const char m[] = "stage: after init\n"; sceIoWrite(fd, m, sizeof(m) - 1); sceIoClose(fd); }
    }

    {
        /* IMPORTANT: bind assets BEFORE JNI_OnLoad, because cocos_android_app_init
           runs from there and may already read script/assets. */
        void (*setmgr0)(void *) = (void *)so_symbol(&so_mod,
            "_ZN7cocos2d16FileUtilsAndroid15setassetmanagerEP13AAssetManager");
        stage_log(setmgr0 ? "stage: EARLY setassetmanager" : "stage: EARLY setassetmanager MISSING");
        if (setmgr0) setmgr0((void *)1);

        stage_log("stage: EARLY bind done");
    }

    {
        /* SpiderMonkey bootstrap instrumentation + JIT off. */
        install_hook(&hk_init, "_Z7JS_Initv", (uintptr_t)hk_init_fn);
        install_hook(&hk_newrt, "_Z13JS_NewRuntimejjP9JSRuntime", (uintptr_t)hk_newrt_fn);
        {
            uintptr_t thunk = so_symbol(&so_mod, "_Z13JS_NewContextP9JSRuntimej");
            uintptr_t impl = thunk ? follow_arm_branch(thunk) : 0;
            stage_log(impl ? "hook: JS_NewContext thunk followed"
                           : "hook: JS_NewContext thunk NOT followed");
            install_hook_at(&hk_newctx, impl, (uintptr_t)hk_newctx_fn);
        }
        install_hook(&hk_newglob, "_Z15NewGlobalObjectP9JSContextb", (uintptr_t)hk_newglob_fn);
        install_hook(&hk_quota, "_Z22JS_SetNativeStackQuotaP9JSRuntimejjj", (uintptr_t)hk_quota_fn);
#ifndef SC_HOOKS_OFF
        /* the compile hook rewrites engine code around every script compile;
           it is diagnostics only and a bad signature here corrupts the stack */
        install_hook(&hk_comp,
            "_ZN13ScriptingCore13compileScriptEPKcN2JS6HandleIP8JSObjectEEP9JSContext",
            (uintptr_t)hk_comp_fn);
#endif
        install_hook(&hk_compile,
            "_ZN2JS7CompileEP9JSContextNS_6HandleIP8JSObjectEERKNS_22ReadOnlyCompileOptionsEPKcjNS_13MutableHandleIP8JSScriptEE",
            (uintptr_t)hk_compile_fn);
        install_hook(&hk_debugger, "_ZN13ScriptingCore14enableDebuggerEj",
                     (uintptr_t)hk_debugger_fn);
        install_hook(&hk_runscript, "_ZN13ScriptingCore9runScriptEPKc",
                     (uintptr_t)hk_runscript_fn);
//        install_hook_at(&hk_lvisit_h, so_symbol(&so_mod, "_ZN7cocos2d5Label5visitEPNS_8RendererERKNS_4Mat4Ej"), (uintptr_t)hk_lvisit_fn);
//        install_hook_at(&hk_ldraw_h, so_symbol(&so_mod, "_ZN7cocos2d5Label4drawEPNS_8RendererERKNS_4Mat4Ej"), (uintptr_t)hk_ldraw_fn);
//        install_hook_at(&hk_lupdate_h, so_symbol(&so_mod, "_ZN7cocos2d5Label13updateContentEv"), (uintptr_t)hk_lupdate_fn);
//        install_hook_at(&hk_atlas_h, so_symbol(&so_mod, "_ZN7cocos2d9FontAtlas24prepareLetterDefinitionsERKSbIDsSt11char_traitsIDsESaIDsEE"), (uintptr_t)hk_atlas_fn);
        //install_hook_at(&hk_drawscene_h, so_symbol(&so_mod, "_ZN7cocos2d8Director9drawSceneEv"), (uintptr_t)hk_drawscene_fn);
//    install_hook_at(&hk_mainloop_h, so_symbol(&so_mod, "_ZN7cocos2d8Director8mainLoopEv"), (uintptr_t)hk_mainloop_fn);
//    install_hook_at(&hk_useprog_h, so_symbol(&so_mod, "_ZN7cocos2d2GL10useProgramEj"), (uintptr_t)hk_useprog_fn);
    install_hook_at(&hk_pause_h, so_symbol(&so_mod, "_ZN7cocos2d8Director5pauseEv"), (uintptr_t)hk_pause_fn);
    install_hook_at(&hk_resume_h, so_symbol(&so_mod, "_ZN7cocos2d8Director6resumeEv"), (uintptr_t)hk_resume_fn);
#if 0 /* disabled: per-call unpatch/repatch too expensive */
        install_hook(&hk_addimage,
            "_ZN7cocos2d12TextureCache8addImageERKSs",
            (uintptr_t)hk_addimage_fn);
#endif
        g_touch_begin = (void *) so_symbol(&so_mod, "_ZN7cocos2d6Device27createTextBitmapShadowStrokeE");
        (void) g_touch_begin;
        g_touch_begin = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesBegin");
        g_touch_move  = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesMove");
        g_touch_end   = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesEnd");
        stage_log(g_touch_begin ? "stage: touch input wired" : "stage: touch input MISSING");
        g_ctrl_connected = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_GameControllerAdapter_nativeControllerConnected");
        g_ctrl_button = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_GameControllerAdapter_nativeControllerButtonEvent");
        g_ctrl_axis = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_GameControllerAdapter_nativeControllerAxisEvent");
        stage_log(g_ctrl_button ? "stage: controller input wired" : "stage: controller input MISSING");
        install_hook(&hk_cxa_throw, "__cxa_throw", (uintptr_t)hk_cxa_throw_fn);
#if 0 /* disabled: per-call unpatch/repatch too expensive */
        install_hook(&hk_setstring, "_ZN7cocos2d5Label9setStringERKSs",
                     (uintptr_t)hk_setstring_fn);
#endif
    install_hook(&hk_fontcreate, "_ZN7cocos2d12FontFreeType16createFontObjectERKSsf", (uintptr_t)hk_fontcreate_fn);
    install_hook(&hk_fontttf, "_ZN7cocos2d14FontAtlasCache15getFontAtlasTTFEPKNS_10_ttfConfigE", (uintptr_t)hk_fontttf_fn);
    install_hook(&hk_ttfswitch, "_ZN7cocos2d5Label13updateContentEv", (uintptr_t)hk_ttfswitch_fn);
    install_hook(&hk_ae_play2d, "_ZN7cocos2d12experimental11AudioEngine6play2dERKSsbfPKNS0_12AudioProfileE", (uintptr_t)hk_ae_play2d_fn);
    install_hook(&hk_ae_preload, "_ZN7cocos2d12experimental11AudioEngine7preloadERKSsSt8functionIFvbEE", (uintptr_t)hk_ae_preload_fn);
    vfp_bench();
    stage_log_flush();
    install_vfp_hooks();
    vfp_selftest();
    install_hook(&hk_imgfile, "_ZN7cocos2d5Image17initWithImageFileERKSs", (uintptr_t)hk_imgfile_fn);
    install_hook(&hk_act, "_ZN7cocos2d13ActionManager6updateEf", (uintptr_t)hk_act_fn);
    install_hook(&hk_schd, "_ZN7cocos2d9Scheduler6updateEf", (uintptr_t)hk_schd_fn);
    install_hook(&hk_tts, "_ZN7cocos2d19TimerTargetSelector7triggerEf", (uintptr_t)hk_tts_fn);
    p_seq_send_ev = so_symbol(&so_mod, "_ZN7cocos2d14ActionInterval23sendUpdateEventToScriptEfPNS_6ActionE");
    p_jsb_proxy = so_symbol(&so_mod, "_Z20jsb_get_native_proxyPv");
    install_hook(&hk_sendev, "_ZN7cocos2d14ActionInterval23sendUpdateEventToScriptEfPNS_6ActionE", (uintptr_t)fast_send_ev);
    install_hook(&hk_seq_upd, "_ZN7cocos2d8Sequence6updateEf", (uintptr_t)fast_seq_update);
    p_start_interval = (uintptr_t) so_mod.load_addr + 0x1ace7a8u; /* ActionInterval::startWithTarget */
    p_start_action   = (uintptr_t) so_mod.load_addr + 0x1ab4fa8u; /* Action::startWithTarget */
    p_stop_action    = (uintptr_t) so_mod.load_addr + 0x1ab4fe4u; /* Action::stop */
    p_isdone_interval = (uintptr_t) so_mod.load_addr + 0x1ace368u; /* ActionInterval::isDone */
    p_isdone_instant  = (uintptr_t) so_mod.load_addr + 0x1acabccu; /* ActionInstant::isDone */
    p_start_seq       = (uintptr_t) so_mod.load_addr + 0x1acefb8u; /* Sequence::startWithTarget */
    p_stop_seq        = (uintptr_t) so_mod.load_addr + 0x1acf028u; /* Sequence::stop */
    p_start_ease      = (uintptr_t) so_mod.load_addr + 0x1abe054u; /* ActionEase::startWithTarget */
    p_stop_ease       = (uintptr_t) so_mod.load_addr + 0x1abe0b0u; /* ActionEase::stop */
    install_hook(&hk_imgfilets, "_ZN7cocos2d5Image27initWithImageFileThreadSafeERKSs", (uintptr_t)hk_imgfilets_fn);
    install_hook(&hk_imgpng, "_ZN7cocos2d5Image15initWithPngDataEPKhi", (uintptr_t)hk_imgpng_fn);
    install_hook(&hk_isfile, "_ZNK7cocos2d16FileUtilsAndroid19isFileExistInternalERKSs", (uintptr_t)hk_isfile_fn);
    install_hook(&hk_wdata, "_ZN7cocos2d9FileUtils15writeDataToFileERKNS_4DataERKSs", (uintptr_t)hk_wdata_fn);
    install_hook(&hk_enctofile, "_Z13EncryptToFilePKcS0_i", (uintptr_t)hk_enctofile_fn);
    //install_hook(&hk_renderer_render, "_ZN7cocos2d8Renderer6renderEv", (uintptr_t)hk_renderer_render_fn);
    #ifndef SC_NO_PATCH
    {
        extern int jit_exec_selftest(void);
        int _jr = jit_exec_selftest();
        log_dec("jit selftest", _jr);
    }
    install_jit_icache_fix();
    disable_js_jit();
#endif
    #ifndef SC_NO_PATCH
    install_stack_base_hook();
#endif
    }

    int (*JNI_OnLoad)(void *jvm) = (void *)so_symbol(&so_mod, "JNI_OnLoad");
    stage_log("stage: call JNI_OnLoad");
    JNI_OnLoad(&jvm);
    stage_log("stage: JNI_OnLoad returned");

    /* bring the runtime shader compiler up BEFORE vitaGL initialises: the
       built-in programs are patched during vglInit and that fails when the
       compiler is not online yet (shader patcher creation then reports
       INVALID_POINTER on this firmware). */
    {
        extern GLboolean is_shark_online;
        int sk = shark_init(NULL);
        if (sk < 0) sk = shark_init("ur0:data/external/libshacccg.suprx");
        if (sk < 0) sk = shark_init("ur0:data/libshacccg.suprx");
        log_dec("stage: shark before gl_init", sk);
        if (sk >= 0) is_shark_online = GL_TRUE;
    }
    stage_log("stage: gl_init enter");
    gl_init();
    stage_log("stage: gl_init OK");
    gl_selftest();
    /* audio_selftest(); -- tone confirmed the audio path works */

    {
        /* viteGL calls this in vglInit; call again to log whether the runtime
           shader compiler (libshacccg.suprx) could actually be loaded. */
        int sr = shark_init(NULL);
        shark_install_log_cb(shark_log_cb);
        shark_set_warnings_level(4);
        log_dec(sr >= 0 ? "stage: shader compiler OK" : "stage: shader compiler FAILED", sr);
    }

#ifndef NDK_PORT
    {
        /* bind the fake AAssetManager (our reimpl reads ux0:data/supercat/assets) */
        {
            void (*setmgr)(void *) = (void *)so_symbol(&so_mod,
                "_ZN7cocos2d16FileUtilsAndroid15setassetmanagerEP13AAssetManager");
            stage_log(setmgr ? "stage: setassetmanager found" : "stage: setassetmanager MISSING");
            if (setmgr) setmgr((void *)1);
        }

        void (*set_ctx)(void *, void *, void *, void *) =
            (void *)so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxHelper_nativeSetContext");
        stage_log(set_ctx ? "stage: call nativeSetContext" : "stage: nativeSetContext MISSING");
        if (set_ctx) set_ctx(&jni, NULL, (void *)0x42424242, (void *)0x42424343);
        stage_log("stage: nativeSetContext returned");

        {
            /* nativeSetContext() sets FileUtilsAndroid's asset manager from the
               Java object; re-bind ours afterwards so it can't end up NULL. */
            void (*setmgr2)(void *) = (void *)so_symbol(&so_mod,
                "_ZN7cocos2d16FileUtilsAndroid15setassetmanagerEP13AAssetManager");
            if (setmgr2) setmgr2((void *)1);
            stage_log("stage: re-bound asset manager");
        }

        mem_log("stage: before nativeSetApkPath");
        void (*set_apk)(void *, void *, const char *) =
            (void *)so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxHelper_nativeSetApkPath");
        stage_log(set_apk ? "stage: call nativeSetApkPath" : "stage: nativeSetApkPath MISSING");
        if (set_apk) {
            jstring js = jni->NewStringUTF(&jni, DATA_PATH);
            stage_log(js ? "stage: jstring created" : "stage: jstring FAILED");
            set_apk(&jni, NULL, js);
            stage_log("stage: nativeSetApkPath returned");
        }

        mem_log("stage: before nativeInit");
        void (*native_init)(void *, void *, int, int) =
            (void *)so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit");
        stage_log(native_init ? "stage: call nativeInit" : "stage: nativeInit MISSING");
        if (native_init) native_init(&jni, NULL, 960, 544);
        if (g_ctrl_connected) {
            g_ctrl_name = jni->NewStringUTF(&jni, "Xbox Wireless Controller");
            g_ctrl_connected(&jni, NULL, g_ctrl_name, 0);
            stage_log("stage: controller connected event sent");
        }

        void (*native_render)(void *, void *) =
            (void *)so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender");
        stage_log(native_render ? "stage: enter render loop" : "stage: nativeRender MISSING");
        stage_log_flush();
        g_log_quiet = 1;   /* A1: from here on only compact summary lines reach the card */

        if (native_render) {
            int last_frame_seen = -1;
            unsigned long long last_frame_ms = 0;
            while (1) {
                gc_inc_fix();
                /* if the engine stops producing frames (GPU hang or a stuck
                   thread), exit by ourselves instead of freezing the console */
                extern volatile int g_frames_volatile;
                unsigned long long now_ms = (unsigned long long) sceKernelGetProcessTimeWide() / 1000ull;
                if (g_frames_volatile != last_frame_seen) {
                    last_frame_seen = g_frames_volatile;
                    last_frame_ms = now_ms;
                } else if (last_frame_ms && now_ms - last_frame_ms > 4000) {
                    stage_log("watchdog_frame_exit");
                    sceKernelExitProcess(0);
                }
                { static unsigned long long _ai, _ad; static unsigned _an;
                  unsigned long long _a0 = (unsigned long long) sceKernelGetProcessTimeWide();
                  input_poll();
                  unsigned long long _a1 = (unsigned long long) sceKernelGetProcessTimeWide();
                  { extern int g_cfg_clearmag;
                    glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); glDisable(GL_CULL_FACE);
                    glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST);
                    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                    if (g_cfg_clearmag) { glClearColor(1.0f, 0.0f, 1.0f, 1.0f); glClear(GL_COLOR_BUFFER_BIT); }
                  }
                  unsigned long long _a2 = (unsigned long long) sceKernelGetProcessTimeWide();
                  _ai += _a1 - _a0; _ad += _a2 - _a1;
                  if (++_an >= 60) { vglinit_log("prof input us", (int)(_ai/60)); vglinit_log("prof gldis us", (int)(_ad/60)); _ai=0; _ad=0; _an=0; }
                }
                { unsigned long long _pt0 = (unsigned long long) sceKernelGetProcessTimeWide();
                unsigned _s0 = g_sv_enq_n; unsigned _w0 = g_svw_n;
                unsigned long long _wu0 = g_svw_us;
                unsigned _g0 = g_gc_n; unsigned long long _gu0 = g_gc_us;
                unsigned _d0 = dsh_draw_count();
                unsigned long long _act0 = g_act_us, _sch0 = g_schd_us;
                unsigned _tts0 = g_tts_n, _gcf0 = g_gcf_n, _jit0 = g_jitflush_n;
                unsigned _cf0 = g_cf_n; unsigned long long _cfu0 = g_cf_us;
                unsigned long long _top0 = g_seq_top_us, _lf0 = g_lf_us;
                native_render(&jni, NULL);
                unsigned long long _pt1 = (unsigned long long) sceKernelGetProcessTimeWide();
                { static unsigned long long _pa_r, _pa_f, _plast; static unsigned _pn, _c20, _c33, _c50;
                  if (_plast) _pa_f += _pt0 - _plast;
                  _pa_r += _pt1 - _pt0; _plast = _pt1;
                  { unsigned long long _dt = _pt1 - _pt0;
                    if (_dt > 20000ull) _c20++;
                    if (_dt > 33000ull) _c33++;
                    if (_dt > 50000ull) _c50++; }
                  if ((_pt1 - _pt0) > 33000ull) {
                      char _fb[224]; int _fk = 0;
                      const char *_ft = ((_pt1 - _pt0) > 100000ull)
                                        ? "vgl: slowframe us=" : "vgl: hit33 us=";
                      while (*_ft) _fb[_fk++] = *_ft++;
                      _fk = log_add(_fb, _fk, "", (unsigned) (_pt1 - _pt0));
                      _fk = log_add(_fb, _fk, " a=", (unsigned) (g_act_us - _act0));
                      _fk = log_add(_fb, _fk, " s=", (unsigned) (g_schd_us - _sch0));
                      _fk = log_add(_fb, _fk, " t=", (unsigned) (g_tts_n - _tts0));
                      _fk = log_add(_fb, _fk, " g=", (unsigned) (g_gcf_n - _gcf0));
                      _fk = log_add(_fb, _fk, " j=", (unsigned) (g_jitflush_n - _jit0));
                      _fk = log_add(_fb, _fk, " cf=", (unsigned) (g_cf_n - _cf0));
                      _fk = log_add(_fb, _fk, " cfu=", (unsigned) (g_cf_us - _cfu0));
                      {
                          unsigned long long _dtop = g_seq_top_us - _top0;
                          unsigned long long _dact = g_act_us - _act0;
                          _fk = log_add(_fb, _fk, " top=", (unsigned) _dtop);
                          _fk = log_add(_fb, _fk, " rest=", (unsigned) (_dact > _dtop ? _dact - _dtop : 0));
                          _fk = log_add(_fb, _fk, " lf=", (unsigned) (g_lf_us - _lf0));
                          _fk = log_add(_fb, _fk, " ne=", (unsigned) g_am_ne);
                          _fk = log_add(_fb, _fk, " na=", (unsigned) g_am_na);
                      }
                      _fb[_fk] = 0;
                      stage_log(_fb);
                  }
                  { unsigned _cfd = g_cf_n - _cf0;
                    unsigned long long _cfud = g_cf_us - _cfu0;
                    if (_cfd > g_cfm_n) g_cfm_n = _cfd;
                    if (_cfud > g_cfm_us) g_cfm_us = (unsigned) _cfud; }
                  if (++_pn >= 60) {
                      /* A1: report every 10th 60-frame block (once per ~10 s) */
                      static unsigned long long _rsum, _fsum; static unsigned _c20s, _c33s, _c50s, _blk;
                      _rsum += _pa_r; _fsum += _pa_f; _c20s += _c20; _c33s += _c33; _c50s += _c50;
                      _pa_r = 0; _pa_f = 0; _pn = 0; _c20 = 0; _c33 = 0; _c50 = 0;
                      if (++_blk >= 10) {
                          unsigned nf = 60u * _blk;
                          vglinit_log("prof frame us", (int) ((_rsum + _fsum) / nf));
                          vglinit_log("prof render us", (int) (_rsum / nf));
                          vglinit_log("prof f33 n", (int) _c33s);
                          vglinit_log("prof f50 n", (int) _c50s);
                          vglinit_log("prof f20 n", (int) _c20s);
                          { static unsigned long long _au0, _su0; static unsigned _an0, _sn0;
                            vglinit_log("prof act us", (int) ((g_act_us - _au0) / nf));
                            vglinit_log("prof sch us", (int) ((g_schd_us - _su0) / nf));
                            vglinit_log("prof act n", (int) (g_act_n - _an0));
                            vglinit_log("prof sch n", (int) (g_schd_n - _sn0));
                            { static unsigned _tt0;
                              vglinit_log("prof tts n", (int) (g_tts_n - _tt0));
                              _tt0 = g_tts_n; }
                            ttsw_log();
                            { static unsigned p_c, p_i, p_d, p_st, p_sp, p_uq, p_ud, p_uc, p_uo;
                              vglinit_log("prof seq calls", (int) (g_seq_calls - p_c)); p_c = g_seq_calls;
                              vglinit_log("prof seq isdone", (int) (g_seq_isdone - p_i)); p_i = g_seq_isdone;
                              vglinit_log("prof seq done", (int) (g_seq_donetrue - p_d)); p_d = g_seq_donetrue;
                              vglinit_log("prof seq start", (int) (g_seq_start - p_st)); p_st = g_seq_start;
                              vglinit_log("prof seq stop", (int) (g_seq_stop - p_sp)); p_sp = g_seq_stop;
                              vglinit_log("prof seq upd seq", (int) (g_seq_uq - p_uq)); p_uq = g_seq_uq;
                              vglinit_log("prof seq upd delay", (int) (g_seq_ud - p_ud)); p_ud = g_seq_ud;
                              vglinit_log("prof seq upd ccb", (int) (g_seq_uc - p_uc)); p_uc = g_seq_uc;
                              vglinit_log("prof seq upd other", (int) (g_seq_uo - p_uo)); p_uo = g_seq_uo; }
                            { static unsigned p_if, p_sf, p_ef, p_ld;
                              vglinit_log("prof seq isdone fb", (int) (g_seq_isdone_fb - p_if)); p_if = g_seq_isdone_fb;
                              vglinit_log("prof seq start fb", (int) (g_seq_start_fb - p_sf)); p_sf = g_seq_start_fb;
                              vglinit_log("prof seq stop fb", (int) (g_seq_stop_fb - p_ef)); p_ef = g_seq_stop_fb;
                              vglinit_log("prof seq leaf drop", (int) (g_seq_leaf_drop - p_ld)); p_ld = g_seq_leaf_drop; }
                            { static unsigned p_dn, p_ds, p_dr, p_rj, p_rp, p_rl;
                              vglinit_log("prof seq decor n", (int) (g_seq_decor_n - p_dn)); p_dn = g_seq_decor_n;
                              vglinit_log("prof seq decor skip", (int) (g_seq_decor_skip - p_ds)); p_ds = g_seq_decor_skip;
                              vglinit_log("prof seq decor run", (int) (g_seq_decor_run - p_dr)); p_dr = g_seq_decor_run;
                              vglinit_log("prof seq decor rej", (int) (g_seq_decor_rej - p_rj)); p_rj = g_seq_decor_rej;
                              vglinit_log("prof seq decor rejp", (int) (g_seq_decor_rejp - p_rp)); p_rp = g_seq_decor_rejp;
                              vglinit_log("prof seq decor rejl", (int) (g_seq_decor_rejl - p_rl)); p_rl = g_seq_decor_rejl; }
                            { static unsigned p_evc, p_evs;
                              vglinit_log("prof seq ev call", (int) (g_seq_ev_call - p_evc)); p_evc = g_seq_ev_call;
                              vglinit_log("prof seq ev skip", (int) (g_seq_ev_skip - p_evs)); p_evs = g_seq_ev_skip; }
                            { static unsigned p_sun, p_sus, p_sup; static unsigned long long p_suu;
                              vglinit_log("prof su n", (int) (g_su_n - p_sun)); p_sun = g_su_n;
                              vglinit_log("prof su skip", (int) (g_su_skip - p_sus)); p_sus = g_su_skip;
                              vglinit_log("prof su proxy", (int) (g_su_proxy - p_sup)); p_sup = g_su_proxy;
                              vglinit_log("prof su us", (int) ((g_su_us - p_suu) / nf)); p_suu = g_su_us; }
                            { static unsigned long long p_top, p_lf;
                              vglinit_log("prof seq top us", (int) ((g_seq_top_us - p_top) / nf)); p_top = g_seq_top_us;
                              vglinit_log("prof seq leaf us", (int) ((g_seq_leaf_tot_us - p_lf) / nf)); p_lf = g_seq_leaf_tot_us;
                              seq_leaf_log(); }
                            { static unsigned p_cf; static unsigned long long p_cfu; static int p_ci;
                              vglinit_log("prof cf n", (int) (g_cf_n - p_cf)); p_cf = g_cf_n;
                              vglinit_log("prof cf us", (int) ((g_cf_us - p_cfu) / nf)); p_cfu = g_cf_us;
                              vglinit_log("prof cf max n", (int) g_cfm_n);
                              vglinit_log("prof cf max us", (int) g_cfm_us);
                              tally_log("prof cf tgt ", g_cf_tvp, g_cf_tn, g_cf_tc, 5);
                              for (p_ci = 0; p_ci < g_cf_tc; p_ci++) g_cf_tn[p_ci] = 0;
                              g_cfm_n = 0; g_cfm_us = 0; }
                            { static unsigned long long p_tt, p_tl, p_ta;
                              unsigned long long dtop = g_seq_top_us - p_tt; p_tt = g_seq_top_us;
                              unsigned long long dlf = g_lf_us - p_tl; p_tl = g_lf_us;
                              unsigned long long dact = g_act_us - p_ta; p_ta = g_act_us;
                              vglinit_log("prof act top us", (int) (dtop / nf));
                              vglinit_log("prof act lf us", (int) (dlf / nf));
                              vglinit_log("prof act rest us", (int) ((dact > dtop ? dact - dtop : 0) / nf)); }
                            am_stat_log();
                            _au0 = g_act_us; _su0 = g_schd_us; _an0 = g_act_n; _sn0 = g_schd_n; }
                          vglinit_log("jit afc n", (int) g_jitflush_n);
                          vglinit_log("jit afc big", (int) g_jitflush_big);
                          vglinit_log("jit afc kb", (int) (g_jitflush_bytes >> 10));
                          vglinit_log("jit dtor n", (int) g_jitdtor_n);
                          vglinit_log("jit dtor kb", (int) (g_jitdtor_bytes >> 10));
                          { static unsigned _dl0, _vv0;
                            unsigned dnow = dsh_draw_count(); unsigned vnow = dsh_draw_verts();
                            vglinit_log("prof draw n", (int) ((dnow - _dl0) / nf));
                            vglinit_log("prof verts n", (int) ((vnow - _vv0) / nf));
                            _dl0 = dnow; _vv0 = vnow; }
                          _rsum = 0; _fsum = 0; _c20s = 0; _c33s = 0; _c50s = 0; _blk = 0;
                      }
                  }
                }
                }
                { static unsigned long long _fps_last;
                  if ((g_frames_volatile % 10) == 1) {
                      unsigned long long _ft = (unsigned long long) sceKernelGetProcessTimeWide();
                      if (_fps_last) { unsigned long long _dt = _ft - _fps_last; int _fps = _dt ? (int) (10000000ull / _dt) : 0;
                        }
                      _fps_last = _ft;
                  }
                }
                { unsigned long long _st0 = (unsigned long long) sceKernelGetProcessTimeWide();
                gl_swap();
                { static unsigned long long _sa; static unsigned _sn; _sa += (unsigned long long) sceKernelGetProcessTimeWide() - _st0; if (++_sn >= 60) { vglinit_log("prof swap us", (int) (_sa / 60)); _sa = 0; _sn = 0; } }
                }
                g_frames_volatile++;
                mark_step(g_progress); /* keep watchdog alive after drawScene hook removal */
                if (0) { static void *_ev_rm; /* hintRef poll DISABLED */
                  if ((g_frames_volatile % 30) == 0) {
                      if (!_ev_rm) _ev_rm = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxJavascriptJavaBridge_evalString");
                      if (_ev_rm) {
                          jstring _js = jni->NewStringUTF(&jni, "try{var r=cc.__hintRef;if(r&&r.sp&&cc.director.getRunningScene()!==r.s){r.sp.removeFromParent();r.sp=null;}}catch(e){}");
                          ((void (*)(void *, void *, jstring)) _ev_rm)(&jni, NULL, _js);
                      }
                  }
                }
                /* Hide the Android screen-record (REC) button: the game's VeeRecordButton
                   widget calls vee.Utils.recordScreen (Android MediaRecorder) which kills
                   this port.  The full-tree JS walk is expensive (evalString can take
                   hundreds of ms), so it is driven from C++ here: Director::getInstance()
                   -> getRunningScene() is two trivial calls per frame, and the JS only runs
                   when the running-scene pointer changes (plus 3 follow-up probes in case
                   the scene attaches its UI a little later).  The JS matches the label
                   text 'REC' (node name ccblbRec is only a CCB member-var name, and
                   btnTouch exists on other buttons too), walks 3 levels up, and also
                   neutralises vee.Utils.recordScreen/stopRecordScreen.  Hit info is
                   written to ux0:data/recnode.txt for the next run's log check. */
                {
                    static void *_ev_rec;
                    static void *_dir_inst, *_dir_scene;
                    static void *_rec_last_scene;
                    static int _rec_probe_at;
                    static int _rec_probes_left;
                    if (!_ev_rec) _ev_rec = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxJavascriptJavaBridge_evalString");
                    if (!_dir_inst) _dir_inst = (void *) so_symbol(&so_mod, "_ZN7cocos2d8Director11getInstanceEv");
                    if (!_dir_scene) _dir_scene = (void *) so_symbol(&so_mod, "_ZN7cocos2d8Director15getRunningSceneEv");
                    void *_scene = 0;
                    if (_dir_inst && _dir_scene) {
                        void *_d = ((void *(*)(void)) _dir_inst)();
                        if (_d) _scene = ((void *(*)(void *)) _dir_scene)(_d);
                    }
                    if (_scene && _scene != _rec_last_scene) {
                        _rec_last_scene = _scene;
                        _rec_probe_at = (int) g_frames_volatile;
                        _rec_probes_left = 4;
                    }
                    if (_ev_rec && _rec_probes_left > 0 && (int) g_frames_volatile >= _rec_probe_at) {
                        --_rec_probes_left;
                        { static const int _gap[4] = { 0, 45, 30, 15 };
                          _rec_probe_at = (int) g_frames_volatile + _gap[_rec_probes_left]; }
                        jstring _js = jni->NewStringUTF(&jni,
                            "(function(){try{if(typeof vee!=='undefined'&&vee.Utils){vee.Utils.recordScreen=function(){};vee.Utils.stopRecordScreen=function(){};}}catch(e){}try{var s=cc.director.getRunningScene();if(!s)return;var q=[s],k=0,h=0,L='';while(q.length&&k<4000){var o=q.pop();k++;try{if(!o)continue;var cl='',nm='',st='',cn='';try{cl=(o.getClassName&&o.getClassName())||'';}catch(e){}try{nm=(o.getName&&o.getName())||'';}catch(e){}try{st=(o.getString&&o.getString())||'';}catch(e){}try{cn=(o.constructor&&o.constructor.name)||'';}catch(e){}var dir=(cl==='VeeRecordButton'||nm==='ccblbRec'||cn==='VeeRecordButton');var lab=(st==='REC');if(dir||lab){h++;if(h<=12)L+='#'+h+' '+cl+'/'+nm+'/'+st;var p=o,n=dir?1:3;for(var d=0;d<n&&p;d++){if(d>0&&h<=12){try{L+=' >'+((p.getClassName&&p.getClassName())||'')+'/'+((p.getName&&p.getName())||'');}catch(e){}}try{p.setVisible(false);}catch(e){}try{p.setTouchEnabled(false);}catch(e){}try{p.setEnabled(false);}catch(e){}try{p=p.getParent?p.getParent():null;}catch(e){p=null;}}if(h<=12)L+=' | ';}var c=null;try{c=o.getChildren?o.getChildren():null;}catch(e){}if(c)for(var i=0;i<c.length;i++)q.push(c[i]);}catch(e){}}try{jsb.fileUtils.writeStringToFile('scene='+((s.getName&&s.getName())||'')+' nodes='+k+' hits='+h+'\\n'+L,'ux0:data/recnode.txt');}catch(e){}}catch(e){}})();");
                        ((void (*)(void *, void *, jstring)) _ev_rec)(&jni, NULL, _js);
                        /* once per scene: unlock all avatars (set the protected VIP
                           values the avatar store checks: avatarPurchased(idx) ==
                           VIPValues.getValue('avatar_'+idx)).  Idempotent; guarded by
                           cc.__unlockAllDone, writes ux0:data/unlock.txt for the log. */
                        if (_rec_probes_left == 3) {
                            jstring _ju = jni->NewStringUTF(&jni,
                                "(function(){try{if(typeof cc!=='undefined'&&!cc.__unlockAllDone){if(typeof vee!=='undefined'&&vee.VIPValues&&typeof game!=='undefined'&&game.AvatarData){var pd=null;try{pd=game.AvatarData.getProductData();}catch(e){}var n=pd?pd.length:0;if(n>0){var v=vee.VIPValues;for(var i=0;i<n;i++){try{v.setValue('avatar_'+i,1);}catch(e){}}if(!cc.__avMove){cc.__avMove=function(d){try{if(typeof LyAvatarStore==='undefined'||!LyAvatarStore.getInstance||LyAvatarStore.isShow!==true)return;var st=LyAvatarStore.getInstance();if(!st)return;var pd=game.AvatarData.getProductData();var n=pd?pd.length:0;if(!(n>0))return;var cur=vee.VIPValues.getValue('currentAvatar');if(typeof cur!=='number'||cur<0||cur>=n)cur=0;var nx=(cur+d+n)%n;var cell=null;try{if(st.arrCell)for(var i=0;i<st.arrCell.length;i++){var c=st.arrCell[i];if(c&&c.idx==nx){cell=c;break;}}}catch(e){}var ok=0;try{if(cell&&typeof cell.select==='function'){cell.select();ok=1;}}catch(e){}if(!ok)game.AvatarData.avatarSelected(nx);var pgd='';try{var pc=st.pagingCtl;if(pc&&typeof pc.getTotalPageCount==='function'&&typeof pc.getCurrentPageNum==='function'&&typeof pc.setPage==='function'){var P=pc.getTotalPageCount();if(P>0){var per=Math.ceil(n/P);var tp=Math.floor(nx/per);if(tp>=P)tp=P-1;var cp=pc.getCurrentPageNum();if(cp!==tp)pc.setPage(tp,true);pgd=' P='+P+' cp='+cp+' tp='+tp+' per='+per;}}else pgd=' noPc';}catch(e){pgd=' pgErr='+e;}var bk='';try{bk=vee.VIPValues.getValue('currentAvatar');}catch(e){}cc.__avN=(cc.__avN||0)+1;cc.__avLog=(cc.__avLog||'')+' |'+cc.__avN+':'+d+' '+cur+'>'+nx+' bk='+bk+' c='+(cell?'y':'n')+' ok='+ok+pgd;try{jsb.fileUtils.writeStringToFile(cc.__avLog.slice(-1400),'ux0:data/avatar.txt');}catch(e){}}catch(e){try{jsb.fileUtils.writeStringToFile('move err '+e,'ux0:data/avatar.txt');}catch(e2){}}};cc.__avConfirm=function(){try{if(typeof LyAvatarStore==='undefined'||!LyAvatarStore.getInstance||LyAvatarStore.isShow!==true)return;var st=LyAvatarStore.getInstance();if(!st)return;var cur='';try{cur=vee.VIPValues.getValue('currentAvatar');}catch(e){}cc.__avN=(cc.__avN||0)+1;cc.__avLog=(cc.__avLog||'')+' |'+cc.__avN+':confirm '+cur;try{jsb.fileUtils.writeStringToFile(cc.__avLog.slice(-1400),'ux0:data/avatar.txt');}catch(e){}try{if(st.onClose)st.onClose();else if(st.hide)st.hide();}catch(e){}}catch(e){}};}"
    "if(!cc.__Q){cc.__Q=1;cc.__A=function(){return typeof LyAvatarStore!=='undefined'&&LyAvatarStore.isShow===true;};cc.__H=function(){try{if(!cc.__N)return;var i=cc.__C0,W=cc.winSize.width,H=cc.winSize.height,k=W/960;cc.__B.setPosition((i%5+.5)*W/5-75*k,H*(1-(Math.floor(i/5)+.5)/3)-75*k);}catch(e){}};cc.__Show=function(){try{if(cc.__N)return 1;if(!cc.__A())return 0;var sc=cc.director.getRunningScene();if(!sc)return 0;var W=cc.winSize.width,H=cc.winSize.height,k=W/960;var n=new cc.Node();n.setAnchorPoint(0,0);n.setPosition(0,0);var bg=new cc.LayerColor(cc.color(0,0,30,255),W,H);bg.setAnchorPoint(0,0);bg.setPosition(0,0);n.addChild(bg,0);var cur=vee.VIPValues.getValue('currentAvatar');if(typeof cur!=='number'||cur<0||cur>14)cur=0;cc.__C0=cur;var bx=new cc.LayerColor(cc.color(255,220,0,170),150*k,150*k);bx.setAnchorPoint(0,0);n.addChild(bx,1);cc.__B=bx;for(var i=0;i<15;i++){var x=((i%5)+.5)*W/5,y=H*(1-(Math.floor(i/5)+.5)/3);var d=null;try{d=game.AvatarData.getAvatarData(i);}catch(e){}var pn=d?d.picName:null;if(pn){try{var sp=new cc.Sprite(pn);var w=sp.getContentSize().width||1,h=sp.getContentSize().height||1;sp.setScale(Math.min(140*k/w,140*k/h));sp.setPosition(x,y);n.addChild(sp,2);}catch(e){}}}sc.addChild(n,99999);cc.__N=n;cc.__H();try{var s3=LyAvatarStore.getInstance();if(s3&&s3.rootNode)s3.rootNode.setVisible(false);}catch(e){}return 1;}catch(e){return 0;}};cc.__X=function(){try{if(cc.__N){cc.__N.removeFromParent();cc.__N=null;cc.__B=null;}}catch(e){}};cc.__G=function(dx,dy){try{if(!cc.__A()){cc.__X();return;}if(!cc.__Show())return;var i=cc.__C0;if(dx<0)i=(i%5===0)?i+4:i-1;else if(dx>0)i=(i%5===4)?i-4:i+1;else if(dy<0)i=(i<5)?i+10:i-5;else if(dy>0)i=(i>=10)?i-10:i+5;cc.__C0=i;cc.__H();}catch(e){}};cc.__Pk=function(){try{if(!cc.__A()||!cc.__N)return;var st=LyAvatarStore.getInstance();game.AvatarData.avatarSelected(cc.__C0);cc.__X();try{if(st.onClose)st.onClose();else if(st.hide)st.hide();}catch(e){}}catch(e){}};try{if(!cc.__T0){cc.__T0=1;cc.__T=function(){try{var c=(game.Data&&game.Data.oLvSelectCtl),pc=c&&c.pagingCtl;if(pc&&pc.onGestureTap&&!pc.__w){pc.__w=1;var f=pc.onGestureTap;pc.onGestureTap=function(g,d){try{var q=g.getLastPointInWorld();if(c.isSelectingLevel){var ch=c.ccbLevelCells.children;for(var i=0;i<ch.length;i++){var k=ch[i].controller;if(k){var bb=k.btnSelect?k.btnSelect.getBoundingBoxToWorld():k.rootNode.getBoundingBoxToWorld();if(cc.rectContainsPoint(bb,q)){k.onSelect();return;}}}}else if(q.x>280&&q.x<844&&d<50){c.showCategoryLevels();return;}cc.__cl=(cc.__cl||'')+' G '+q.x+','+q.y+' d '+d+' sl '+(c.isSelectingLevel?1:0);jsb.fileUtils.writeStringToFile(cc.__cl.slice(-3000),'ux0:data/cclog.txt');}catch(e){}return f.apply(this,arguments);};}if(cc.__A()){if(!cc.__N)cc.__Show();try{var s=LyAvatarStore.getInstance();if(s&&s.rootNode&&s.rootNode.isVisible)s.rootNode.setVisible(false);}catch(e){}}else if(cc.__N)cc.__X();}catch(e){}};cc.__TT=cc.__TT||{};cc.director.getScheduler().schedule(cc.__T,cc.__TT,0.05,1e9,0,false);}}catch(e){}try{if(typeof VeeQuitBox!=='undefined'&&VeeQuitBox.show&&!VeeQuitBox.__nq){VeeQuitBox.__nq=1;VeeQuitBox.show=function(){};}}catch(e){}try{var D=game.Data;D.isEnergyUnlimited=function(){return 1;};D.costEnergy=function(){return 1;};}catch(e){}}cc.__unlockAllDone=1;try{jsb.fileUtils.writeStringToFile('unlock ok n='+n+' qb='+(typeof VeeQuitBox),'ux0:data/unlock.txt');}catch(e){}}}}}catch(e){try{jsb.fileUtils.writeStringToFile('unlock err '+e,'ux0:data/unlock.txt');}catch(e2){}}})();");
                            if (_ju) ((void (*)(void *, void *, jstring)) _ev_rec)(&jni, NULL, _ju);
                            {
                                                                jstring _jl = jni->NewStringUTF(&jni,
                                    "cc.__clw=1;");
                                if (_jl) ((void (*)(void *, void *, jstring)) _ev_rec)(&jni, NULL, _jl);
                            }
                            {
                                /* Keep-build: only the two effect classes that gave the coin-stutter win
                                   are neutered (EfxGetCoin = coin-collect star burst, EfxDust = jump/run dust).
                                   The blanket Efx* disable was reverted: it broke the bounce-block and the
                                   jump wind-up pose. */
                                jstring _jn = jni->NewStringUTF(&jni,
                                    "(function(){var r='';try{if(typeof EfxGetCoin!=='undefined'&&EfxGetCoin.show){EfxGetCoin.show=function(){};r+='g';}}catch(e){r+='e1';}try{if(typeof EfxDust!=='undefined'&&EfxDust.show){EfxDust.show=function(){};r+='d';}}catch(e){r+='e2';}try{jsb.fileUtils.writeStringToFile(r,'ux0:data/noefx.txt');}catch(e){}})();");
                                if (_jn) ((void (*)(void *, void *, jstring)) _ev_rec)(&jni, NULL, _jn);
                            }
                        }
                    }
                }
                if (g_frames_volatile == 3 && g_splash_uid >= 0) { sceKernelFreeMemBlock(g_splash_uid); g_splash_uid = -1; }

                if (g_frames_volatile == 30 || g_frames_volatile == 120 || g_frames_volatile == 300) { if (g_ctrl_connected && g_ctrl_name) g_ctrl_connected(&jni, NULL, g_ctrl_name, 0); } /* re-send controller connected */

                if (g_frames_volatile == 120) {
                    void *ev = (void *) so_symbol(&so_mod, "Java_org_cocos2dx_lib_Cocos2dxJavascriptJavaBridge_evalString");
                    if (ev) {
                        stage_log("eval: ev found");
                        jstring js = jni->NewStringUTF(&jni, "try { var _s=cc.director.getRunningScene(); if(_s){ var _sp=null; try{_sp=(function(){throw 1;})();}catch(e){} if(!_sp){try{_sp=(function(){throw 1;})();}catch(e){}} if(_sp){_sp.setPosition(cc.winSize.width/2, 60); _s.addChild(_sp, 99999); cc.__hintRef={s:_s,sp:_sp}; cc.director.getScheduler().schedule(function(){ try { if (_sp && cc.director.getRunningScene() !== _s) { _sp.removeFromParent(); _sp = null; } } catch(e) {} }, 0, 0.25, false);} } } catch(e) {} var _t=''; try { _t+='K:'+JSON.stringify(vee.KeyCode); } catch(e) { _t+='Ke:'+e; } try { cc.sys.localStorage.setItem('kcdump', _t); _t+=' LS'; } catch(e) { _t+=' LSe:'+e; } try { var _f=cc.fileUtils||jsb.fileUtils; _f.writeStringToFile(_t, 'ux0:data/kc.txt'); _t+=' F1'; } catch(e) { _t+=' F1e:'+e; } try { jsb.fileUtils.writeStringToFile(_t, 'ux0:data/kc2.txt'); } catch(e) {} try { _t += ' vee=' + (typeof vee) + ' keys=' + (typeof vee !== 'undefined' ? Object.keys(vee).join('|') : ''); if (typeof vee !== 'undefined' && vee.Controller) { _t += ' ck=' + Object.keys(vee.Controller).join('|'); } } catch(e) {} try { cc.sys.localStorage.setItem('kcdump2', _t); } catch(e) {} try { var _f2 = cc.fileUtils || jsb.fileUtils; _f2.writeStringToFile(_t, 'ux0:data/kc.txt'); } catch(e) {}");
                        stage_log("eval: calling");
                        ((void (*)(void *, void *, jstring)) ev)(&jni, NULL, js);
                        stage_log("eval: returned");
                    }
                }
                /* hot-hook removal caused crash: disabled */
            }
        }
    }
#else
    // Build a fake ANativeActivity that the game's onCreate will receive
    ANativeActivity *activity = malloc(sizeof(ANativeActivity));
    activity->callbacks = malloc(sizeof(ANativeActivityCallbacks));
    activity->env = &jni; // from FalsoJNI
    activity->vm = &jvm;  // from FalsoJNI
    activity->clazz = (jclass)0x42424242;
    activity->internalDataPath = DATA_PATH "assets/";
    activity->externalDataPath = DATA_PATH "assets/";
    activity->sdkVersion = 14;
    activity->instance = NULL;

    // Drive the activity lifecycle
    int (*ANativeActivity_onCreate)(ANativeActivity *, void *, size_t) =
        (void *)so_symbol(&so_mod, "ANativeActivity_onCreate");
    ANativeActivity_onCreate(activity, NULL, 0);

    activity->callbacks->onStart(activity);
    activity->callbacks->onResume(activity);

    // Wire up input and the native window
    AInputQueue *aInputQueue = AInputQueue_create();
    activity->callbacks->onInputQueueCreated(activity, aInputQueue);

    ANativeWindow *aNativeWindow = ANativeWindow_create();
    activity->callbacks->onNativeWindowCreated(activity, aNativeWindow);

    activity->callbacks->onWindowFocusChanged(activity, 1);
#endif

    sceKernelExitDeleteThread(0);
}

#ifndef NDK_PORT
void controls_handler_key(int32_t keycode, ControlsAction action) {
    // Call into the .so here
}

void controls_handler_touch(int32_t id, float x, float y, ControlsAction action) {
    // Call into the .so here
}

void controls_handler_analog(ControlsStickId which, float x, float y, ControlsAction action) {
    // Call into the .so here
}
#endif
