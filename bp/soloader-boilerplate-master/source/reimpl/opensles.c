/*
 * opensles.c -- minimal OpenSLES on top of sceAudioOut.
 *
 * cocos2d-x's AudioEngineImpl only imports slCreateEngine(); everything else is
 * reached through the SL interface vtables, so we implement just enough of them
 * for an Android-style PCM buffer-queue player and feed sceAudioOut.
 */

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#include <malloc.h>

#include <psp2/audioout.h>
#include <psp2/sysmodule.h>
#include <psp2/kernel/threadmgr.h>

#include "opensles.h"

extern void vglinit_log(const char *tag, int val);

#define SL_OK 0u
#define SL_ERR_FEATURE 9u
#define SL_ERR_PARAM 6u
#define SL_ERR_MEM 4u

#define SL_STATE_UNREALIZED 0u
#define SL_STATE_REALIZED 1u

#define SL_STOPPED 1u
#define SL_PAUSED 2u
#define SL_PLAYING 3u

#define RING_SIZE (64 * 1024)
#define RING_MASK (RING_SIZE - 1)
#define MAX_CHUNKS 64

struct sl_iid { int unused; };
static struct sl_iid iid_engine, iid_play, iid_bq, iid_abq, iid_vol, iid_seek, iid_pf, iid_meta;

const void *sc_SL_IID_ENGINE = &iid_engine;
const void *sc_SL_IID_PLAY = &iid_play;
const void *sc_SL_IID_BUFFERQUEUE = &iid_bq;
const void *sc_SL_IID_ANDROIDSIMPLEBUFFERQUEUE = &iid_abq;
const void *sc_SL_IID_VOLUME = &iid_vol;
const void *sc_SL_IID_SEEK = &iid_seek;
const void *sc_SL_IID_PREFETCHSTATUS = &iid_pf;
const void *sc_SL_IID_METADATAEXTRACTION = &iid_meta;

typedef struct {
    int fd;
    unsigned char ring[RING_SIZE];
    volatile unsigned wpos, rpos;
    unsigned chunk_len[MAX_CHUNKS];
    volatile unsigned chunk_head, chunk_tail;
    void (*cb)(void *, void *);
    void *cb_iface;
    void *cb_user;
    unsigned resample_phase;   /* 0..159, 44100 -> 48000 */
    volatile int playing;
    volatile int running;
    volatile SceUID thread;
    int uri_mode;
    char uri_name[128];
    int afd;
    unsigned aoff, alen;
} sl_player;

typedef struct { const void *vtbl; void *obj; } sl_itf;

typedef struct sl_object {
    const void *vtbl;             /* must stay first */
    uint32_t state;
    int kind;                     /* 0 engine, 1 mix, 2 player */
    sl_player *player;
    sl_itf itf_engine;
    sl_itf itf_play;
    sl_itf itf_bq;
    sl_itf itf_vol;
    sl_itf itf_seek;
    sl_itf itf_pf;
} sl_object;

/* ---------------- destroyed-object tombstones ----------------
 * OpenSLES clients may call interface methods after Destroy (the engine does
 * this with play_get).  Instead of leaking every player we remember recently
 * destroyed objects (and the addresses of their embedded interface holders)
 * and reject any late call before it dereferences freed memory. */
#define MAX_TOMBSTONES 256
static uintptr_t sl_tombstones[MAX_TOMBSTONES];
static unsigned sl_tombstone_next;

static void tombstone_add(const void *o) {
    uintptr_t v = (uintptr_t) o;
    if (!v) return;
    sl_tombstones[sl_tombstone_next] = v;
    sl_tombstone_next = (sl_tombstone_next + 1) & (MAX_TOMBSTONES - 1);
}

static void tombstone_remove(const void *o) {
    uintptr_t v = (uintptr_t) o;
    if (!v) return;
    for (unsigned i = 0; i < MAX_TOMBSTONES; ++i) {
        if (sl_tombstones[i] == v) sl_tombstones[i] = 0;
    }
}

static int is_tombstoned(const void *self) {
    uintptr_t v = (uintptr_t) self;
    if (!v) return 0;
    for (unsigned i = 0; i < MAX_TOMBSTONES; ++i) {
        uintptr_t t = sl_tombstones[i];
        if (!t) continue;
        if (v == t ||
            v == t + offsetof(sl_object, itf_engine) ||
            v == t + offsetof(sl_object, itf_play) ||
            v == t + offsetof(sl_object, itf_bq) ||
            v == t + offsetof(sl_object, itf_vol) ||
            v == t + offsetof(sl_object, itf_seek) ||
            v == t + offsetof(sl_object, itf_pf))
            return 1;
    }
    return 0;
}

/* ---------------- vtables ---------------- */
typedef struct {
    int (*Realize)(void *, int);
    int (*Resume)(void *, int);
    int (*GetState)(void *, uint32_t *);
    int (*GetInterface)(void *, const void *, void **);
    void (*Destroy)(void *);
} VtblObject;

typedef struct {
    int (*CreateLEDDevice)(void *, void **, unsigned, const void **, const int *);
    int (*CreateVibraDevice)(void *, void **, unsigned, const void **, const int *);
    int (*CreateAudioPlayer)(void *, void **, const void *, const void *, unsigned, const void **, const int *);
    int (*CreateAudioRecorder)(void *, void **, const void *, const void *, unsigned, const void **, const int *);
    int (*CreateMidiPlayer)(void *, void **, const void *, const void *, unsigned, const void **, const int *);
    int (*CreateListener)(void *, void **, unsigned, const void **, const int *);
    int (*Create3DGroup)(void *, void **, unsigned, const void **, const int *);
    int (*CreateOutputMix)(void *, void **, unsigned, const void **, const int *);
    int (*CreateMetadataExtractor)(void *, void **, const void *, unsigned, const void **, const int *);
    int (*CreateExtensionObject)(void *, void **);
    unsigned (*QueryNumSupportedInterfaces)(void *, const void *);
    int (*QuerySupportedInterfaces)(void *, const void *, unsigned, const void **);
    unsigned (*QueryNumSupportedExtensions)(void *);
    int (*QuerySupportedExtension)(void *, unsigned, const void **);
    int (*IsExtensionSupported)(void *, const void *, int *);
} VtblEngine;

typedef struct {
    int (*SetPlayState)(void *, uint32_t);
    int (*GetPlayState)(void *, uint32_t *);
    int (*GetDuration)(void *, uint32_t *);
    int (*GetPosition)(void *, uint32_t *);
    int (*RegisterCallback)(void *, void *, void *);
    int (*SetCallbackEventsMask)(void *, uint32_t);
    int (*GetCallbackEventsMask)(void *, uint32_t *);
    int (*SetMarkerPosition)(void *, uint32_t);
    int (*ClearMarkerPosition)(void *);
    int (*GetMarkerPosition)(void *, uint32_t *);
    int (*SetPositionUpdatePeriod)(void *, uint32_t);
    int (*GetPositionUpdatePeriod)(void *, uint32_t *);
    int (*SetPosition)(void *, uint32_t);
} VtblPlay;

typedef struct {
    int (*Enqueue)(void *, const void *, uint32_t);
    int (*Clear)(void *);
    int (*GetState)(void *, uint32_t *);
    int (*RegisterCallback)(void *, void *, void *);
    int (*SetCallbackEventsMask)(void *, uint32_t);
    int (*GetCallbackEventsMask)(void *, uint32_t *);
    int (*SetFillLevel)(void *, uint32_t);
    int (*GetFillLevel)(void *, uint32_t *);
} VtblBq;

typedef struct {
    int (*SetVolumeLevel)(void *, int32_t);
    int (*GetVolumeLevel)(void *, int32_t *);
    int (*GetMaxVolumeLevel)(void *, int32_t *);
    int (*SetMute)(void *, int);
    int (*GetMute)(void *, int *);
    int (*EnableStereoPosition)(void *, int);
    int (*IsEnabledStereoPosition)(void *, int *);
    int (*SetStereoPosition)(void *, int);
    int (*GetStereoPosition)(void *, int *);
} VtblVolume;

typedef struct {
    int (*SetLoop)(void *, int);
    int (*SetLoopCount)(void *, int);
    int (*SetPosition)(void *, uint32_t);
    int (*GetPosition)(void *, uint32_t *);
    int (*GetDuration)(void *, uint32_t *);
} VtblSeek;

typedef struct {
    int (*GetPrefetchStatus)(void *, uint32_t *);
    int (*GetFillLevel)(void *, uint32_t *);
    int (*RegisterCallback)(void *, void *, void *);
    int (*SetCallbackEventsMask)(void *, uint32_t);
    int (*GetCallbackEventsMask)(void *, uint32_t *);
    int (*SetFillLevelUpdatePeriod)(void *, uint32_t);
    int (*GetFillLevelUpdatePeriod)(void *, uint32_t *);
    int (*SetFillLevel)(void *, uint32_t);
} VtblPrefetch;

/* ---------------- forward declarations ---------------- */
static int obj_Realize(void *s, int a);
static int obj_Resume(void *s, int a);
static int obj_GetState(void *s, uint32_t *st);
static int obj_GetInterface(void *s, const void *iid, void **itf);
static void obj_Destroy(void *s);
static int eng_CreateOutputMix(void *s, void **mix, unsigned n, const void **ids, const int *req);
static int eng_CreateAudioPlayer(void *s, void **pl, const void *src, const void *sink,
                                 unsigned n, const void **ids, const int *req);
static int eng_led(void *s, void **o, unsigned n, const void **i, const int *r) { (void)s;(void)o;(void)n;(void)i;(void)r; return SL_ERR_FEATURE; }
static int eng_meta(void *s, void **o, const void *src, unsigned n, const void **i, const int *r) { (void)s;(void)o;(void)src;(void)n;(void)i;(void)r; return SL_ERR_FEATURE; }
static unsigned eng_qnum(void *s, const void *o) { (void)s;(void)o; return 0; }
static int eng_qsup(void *s, const void *o, unsigned i, const void **iid) { (void)s;(void)o;(void)i;(void)iid; return SL_ERR_FEATURE; }
static int eng_isext(void *s, const void *n, int *sup) { (void)s;(void)n; if (sup) *sup = 0; return SL_OK; }
static int eng_ext(void *s, void **o) { (void)s;(void)o; return SL_ERR_FEATURE; }
static unsigned eng_qext(void *s) { (void)s; return 0; }
static int eng_dual(void *s, void **o, const void *a, const void *b, unsigned n, const void **i, const int *r) { (void)s;(void)o;(void)a;(void)b;(void)n;(void)i;(void)r; return SL_ERR_FEATURE; }
static int eng_qsupx(void *s, unsigned i, const void **n) { (void)s;(void)i;(void)n; return SL_ERR_FEATURE; }

static int play_set(void *s, uint32_t st);
static int play_get(void *s, uint32_t *st);
static int play_cb(void *s, void *cb, void *u) { (void)s;(void)cb;(void)u; return SL_OK; }
static int play_u32(void *s, uint32_t v) { (void)s;(void)v; return SL_OK; }
static int play_none(void *s) { (void)s; return SL_OK; }
static int play_ptr(void *s, uint32_t *v) { (void)s; if (v) *v = 0; return SL_OK; }
static int play_u32p(void *s, uint32_t v) { (void)s;(void)v; return SL_OK; }

static int bq_enqueue(void *s, const void *buf, uint32_t size);
static int bq_clear(void *s);
static int bq_state(void *s, uint32_t *st) { (void)s; if (st) *st = 0; return SL_OK; }
static int bq_regcb(void *s, void *cb, void *u);
static int bq_u32(void *s, uint32_t v) { (void)s;(void)v; return SL_OK; }
static int bq_zero(void *s, uint32_t *v) { (void)s; if (v) *v = 0; return SL_OK; }

static int vol_set(void *s, int32_t v) { (void)s;(void)v; return SL_OK; }
static int vol_get(void *s, int32_t *v) { (void)s; if (v) *v = 0; return SL_OK; }
static int vol_seti(void *s, int v) { (void)s;(void)v; return SL_OK; }
static int vol_geti(void *s, int *v) { (void)s; if (v) *v = 0; return SL_OK; }

static int seek_seti(void *s, int v) { (void)s;(void)v; return SL_OK; }
static int seek_setu(void *s, uint32_t v) { (void)s;(void)v; return SL_OK; }
static int seek_getu(void *s, uint32_t *v) { (void)s; if (v) *v = 0; return SL_OK; }

static int pf_status(void *s, uint32_t *st) { (void)s; if (st) *st = 2; return SL_OK; }
static int pf_level(void *s, uint32_t *l) { (void)s; if (l) *l = 1000; return SL_OK; }
static int pf_reg(void *s, void *cb, void *u) { (void)s;(void)cb;(void)u; return SL_OK; }
static int pf_u32(void *s, uint32_t v) { (void)s;(void)v; return SL_OK; }
static int pf_zero(void *s, uint32_t *v) { (void)s; if (v) *v = 0; return SL_OK; }

static const VtblObject obj_vtbl = { obj_Realize, obj_Resume, obj_GetState, obj_GetInterface, obj_Destroy };

static const VtblEngine engine_vtbl = {
    eng_led, eng_led, eng_CreateAudioPlayer, eng_dual, eng_dual, eng_led, eng_led,
    eng_CreateOutputMix, eng_meta, eng_ext, eng_qnum, eng_qsup, eng_qext, eng_qsupx,
    eng_isext
};

static const VtblPlay play_vtbl = {
    play_set, play_get, play_ptr, play_ptr, play_cb, play_u32, play_ptr,
    play_u32p, play_none, play_ptr, play_u32p, play_ptr, play_u32p
};

static const VtblBq bq_vtbl = {
    bq_enqueue, bq_clear, bq_state, bq_regcb, bq_u32, bq_zero, bq_u32, bq_zero
};

static const VtblVolume volume_vtbl = {
    vol_set, vol_get, vol_get, vol_seti, vol_geti, vol_seti, vol_geti, vol_seti, vol_geti
};

static const VtblSeek seek_vtbl = { seek_seti, seek_seti, seek_setu, seek_getu, seek_getu };

static const VtblPrefetch prefetch_vtbl = {
    pf_status, pf_level, pf_reg, pf_u32, pf_zero, pf_u32, pf_zero, pf_u32
};

static int is_known_itf_vtbl(const void *vt) {
    return vt == (const void *) &engine_vtbl ||
           vt == (const void *) &play_vtbl ||
           vt == (const void *) &bq_vtbl ||
           vt == (const void *) &volume_vtbl ||
           vt == (const void *) &seek_vtbl ||
           vt == (const void *) &prefetch_vtbl;
}

/* Resolve either an object handle (which equals &o->vtbl because vtbl is the
   first member) or an interface holder (&o->itf_xxx) to the sl_object.
   Returns NULL for small/garbage pointers and for destroyed objects. */
static sl_object *obj_of(void *self) {
    if ((uintptr_t) self < 0x10000u) return NULL;
    if (is_tombstoned(self)) return NULL;
    const void *vt = *(const void * const *) self;
    if (vt == (const void *) &obj_vtbl) {
        return (sl_object *) self;
    }
    if (!is_known_itf_vtbl(vt)) return NULL;
    sl_object *o = (sl_object *) ((const sl_itf *) self)->obj;
    if ((uintptr_t) o < 0x10000u) return NULL;
    if (is_tombstoned(o)) return NULL;
    return o;
}

/* ---------------- audio thread ---------------- */
static int audio_thread(SceSize args, void *argp) {
    sl_player *p = *(sl_player **) argp;
    (void) args;
    const int block = 1024;
    int16_t *buf = (int16_t *) malloc(block * 2 * sizeof(int16_t));
    if (!buf) { p->playing = 0; p->thread = -1; sceKernelExitDeleteThread(0); return 0; }

    while (p->running) {
        if (!p->playing || p->wpos == p->rpos) {
            sceKernelDelayThread(2000);
            continue;
        }
        for (int i = 0; i < block * 2; ++i) {
            if (p->rpos != p->wpos) {
                int lo = p->ring[p->rpos & RING_MASK];
                int hi = p->ring[(p->rpos + 1) & RING_MASK];
                buf[i] = (int16_t) (lo | (hi << 8));
                p->rpos += 2;
                if (p->chunk_head != p->chunk_tail) {
                    unsigned idx = p->chunk_head & (MAX_CHUNKS - 1);
                    if (p->chunk_len[idx] >= 2) p->chunk_len[idx] -= 2;
                    if (p->chunk_len[idx] == 0) {
                        p->chunk_head++;
                        if (p->cb) p->cb(p->cb_iface, p->cb_user);
                    }
                }
            } else {
                buf[i] = 0;
            }
        }
        if (p->fd >= 0) sceAudioOutOutput(p->fd, buf);
    }
    free(buf);
    p->playing = 0;
    p->thread = -1;   /* no sl_player access after this point */
    sceKernelExitDeleteThread(0);
    return 0;
}

/* ---------------- object methods ---------------- */
static int obj_Realize(void *s, int async) {
    (void) async;
    sl_object *o = obj_of(s);
    if (!o) return SL_ERR_PARAM;
    o->state = SL_STATE_REALIZED;
    return SL_OK;
}
static int obj_Resume(void *s, int async) { (void) s; (void) async; return SL_OK; }
static int obj_GetState(void *s, uint32_t *st) {
    if (!st) return SL_ERR_PARAM;
    sl_object *o = obj_of(s);
    if (!o) return SL_ERR_PARAM;
    *st = o->state;
    return SL_OK;
}
static int obj_GetInterface(void *s, const void *iid, void **itf) {
    if (!itf) return SL_ERR_PARAM;
    *itf = 0;
    sl_object *o = obj_of(s);
    if (!o) return SL_ERR_PARAM;
    { static int _n; if (_n < 24) { _n++; extern void vglinit_log(const char*,int); vglinit_log("getif kind", (int) o->kind); vglinit_log("getif iid", (int) (uintptr_t) iid); } }
    if (o->kind == 0 && iid == sc_SL_IID_ENGINE) { *itf = (void *) &o->itf_engine; return SL_OK; }
    if (o->kind == 2) {
        if (iid == sc_SL_IID_PLAY) { *itf = (void *) &o->itf_play; { static int _m; if (_m < 8) { ++_m; extern void vglinit_log(const char*,int); vglinit_log("getif play ptr", (int)(uintptr_t) &o->itf_play); } } return SL_OK; }
        if (iid == sc_SL_IID_ANDROIDSIMPLEBUFFERQUEUE || iid == sc_SL_IID_BUFFERQUEUE) { *itf = (void *) &o->itf_bq; return SL_OK; }
        if (iid == sc_SL_IID_VOLUME) { *itf = (void *) &o->itf_vol; return SL_OK; }
        if (iid == sc_SL_IID_SEEK) { *itf = (void *) &o->itf_seek; return SL_OK; }
        if (iid == sc_SL_IID_PREFETCHSTATUS) { *itf = (void *) &o->itf_pf; return SL_OK; }
    }
    return SL_ERR_FEATURE;
}
static void obj_Destroy(void *s) {
    sl_object *o = obj_of(s);
    if (!o) return;
    if (o->kind == 2 && o->player) {
        sl_player *p = o->player;
        p->running = 0;
        p->playing = 0;
        SceUID th = p->thread;
        if (th > 0) {
            /* Audio threads exit through sceKernelExitDeleteThread(), which
               removes their UID itself; just wait for them to be gone. */
            sceKernelWaitThreadEnd(th, NULL, NULL);
        }
        p->thread = -1;
        if (p->fd >= 0) {
            sceAudioOutReleasePort(p->fd);
            p->fd = -1;
        }
        free(p);
        o->player = NULL;
    }
    vglinit_log("obj destroy", (int)(uintptr_t) o);
    /* Remember the object (and its embedded interface holders) so late calls
       through stale OpenSLES pointers are rejected by obj_of(). */
    tombstone_add(o);
    free(o);
}

/* ---------------- engine methods ---------------- */
static int eng_CreateOutputMix(void *s, void **mix, unsigned n, const void **ids, const int *req) {
    (void) s; (void) n; (void) ids; (void) req;
    sl_object *o = (sl_object *) calloc(1, sizeof(sl_object));
    if (!o) return SL_ERR_MEM;
    tombstone_remove(o);
    o->vtbl = &obj_vtbl;
    o->kind = 1;
    *mix = (void *) &o->vtbl;
    return SL_OK;
}

extern int g_cfg_noaudio;

/* Open the sceAudioOut port only when a player really starts playing.
   Previously every AudioPlayer opened one at creation time; the engine
   creates hundreds of AudioDecoder players, exhausting the port table and
   making every later OpenPort fail (no sound) while each failure cost time. */
static void open_audio_port(sl_player *p)
{
    static const struct { int type, len, rate; } combos[] = {
        { SCE_AUDIO_OUT_PORT_TYPE_MAIN, 1024, 48000 },
        { SCE_AUDIO_OUT_PORT_TYPE_MAIN, 2048, 48000 },
        { SCE_AUDIO_OUT_PORT_TYPE_MAIN, 512,  48000 },
        { SCE_AUDIO_OUT_PORT_TYPE_BGM,  1024, 48000 },
        { SCE_AUDIO_OUT_PORT_TYPE_MAIN, 1024, 22050 },
    };
    for (unsigned i = 0; i < sizeof(combos) / sizeof(combos[0]); ++i) {
        int fd = sceAudioOutOpenPort(combos[i].type, combos[i].len, combos[i].rate,
                                     SCE_AUDIO_OUT_MODE_STEREO);
        char tag[32]; int k = 0;
        const char *t = "port try "; while (*t) tag[k++] = *t++;
        tag[k++] = (char) ('0' + (int) i);
        tag[k] = 0;
        vglinit_log(tag, fd);
        if (fd >= 0) { p->fd = fd; break; }
    }
    if (p->fd < 0) p->fd = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, 1024, 44100,
                                               SCE_AUDIO_OUT_MODE_STEREO);
    if (p->fd >= 0) {
        int vol[2] = { 32767, 32767 };
        sceAudioOutSetVolume(p->fd, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    }
    vglinit_log("audio port fd", p->fd);
}

static int eng_CreateAudioPlayer(void *s, void **out, const void *src, const void *sink,
                                 unsigned n, const void **ids, const int *req) {
    (void) s; (void) src; (void) sink; (void) n; (void) ids; (void) req;
    /* Audio creation is off unless ux0:data/supercat/cfg.txt says "audio":
       the engine blocks forever when a player is created but its buffer
       callbacks never line up with our OpenSLES emulation. */
    {
        extern int g_cfg_audio;
        if (!g_cfg_audio || g_cfg_noaudio) {
            /* Hand back a silent but valid player: returning an error made the
               engine keep using the (never created) object and crash a few
               frames later. */
            sl_object *so = (sl_object *) calloc(1, sizeof(sl_object));
            sl_player *sp = (sl_player *) calloc(1, sizeof(sl_player));
            if (!so || !sp) { free(so); free(sp); return SL_ERR_MEM; }
            tombstone_remove(so);
            so->vtbl = (const void *) &obj_vtbl;
            so->state = SL_STATE_REALIZED;
            sp->fd = -1;
            sp->running = 0;
            sp->thread = -1;
            so->player = sp;
            so->kind = 2;
            so->itf_play.vtbl = &play_vtbl; so->itf_play.obj = so;
            so->itf_bq.vtbl = &bq_vtbl; so->itf_bq.obj = so;
            so->itf_vol.vtbl = &volume_vtbl; so->itf_vol.obj = so;
            so->itf_seek.vtbl = &seek_vtbl; so->itf_seek.obj = so;
            so->itf_pf.vtbl = &prefetch_vtbl; so->itf_pf.obj = so;
            *out = so;
            vglinit_log("audio silent player", 1);
            return SL_OK;
        }
    }
    sl_object *o = (sl_object *) calloc(1, sizeof(sl_object));
    sl_player *p = (sl_player *) calloc(1, sizeof(sl_player));
    if (!o || !p) { free(o); free(p); return SL_ERR_MEM; }
    tombstone_remove(o);
    if (src) {
        void **ds = (void **) src;
        if (ds[0]) {
            unsigned *loc = (unsigned *) ds[0];
            vglinit_log("audio locator", (int) loc[0]);
            /* SL_DATALOCATOR_ANDROIDFD = 0x800007BC
               SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE = 0x800007BD
               The buffer-queue locator's loc[1] is the queue depth (e.g. 2),
               NOT a file descriptor.  Treating it as an fd "worked" (dup(2)
               returned 3) but lseek/read on it failed -> that player's PCM
               stream never reached sceAudioOut and the BGM path crashed. */
            if (loc[0] == 0x800007BCu && loc[1] > 0x10000u && loc[1] < 0x90000000u) {
                /* URI-style locator: keep only the basename, AAsset opens it */
                const char *u = (const char *) loc[1];
                const char *bn = strrchr(u, '/'); bn = bn ? bn + 1 : u;
                int k = 0; while (bn[k] && k < 120) { p->uri_name[k] = bn[k]; ++k; }
                p->uri_name[k] = 0;
                p->uri_mode = 1;
                vglinit_log("audio uri len", (int) strlen(u));
            }
            if (!p->uri_mode) {
                /* 23:00 rollback state: raw fd + loc[4] length (was audible).
                   This also catches the buffer-queue locator (loc[1]=2) and lets
                   its uri thread fail fast - same as the version that had sound. */
                unsigned aoff = loc[2];
                unsigned alen = loc[4];
                if (aoff > 16u * 1024u * 1024u) aoff = 0;
                if (alen > 16u * 1024u * 1024u) alen = 0;
                p->uri_mode = 1;
                p->afd = (int) loc[1];
                p->aoff = aoff;
                p->alen = alen;
                vglinit_log("audio afd", p->afd);
                vglinit_log("audio afd len", (int) p->alen);
                vglinit_log("audio afd off", (int) p->aoff);
            }
        }
    }

    vglinit_log("audio module", sceSysmoduleLoadModule(SCE_SYSMODULE_AUDIOCODEC));
    vglinit_log("audio out init", sceAudioOutInit());
    /* port is opened lazily in play_set() (see open_audio_port) */
    p->fd = -1;
    p->playing = 0;
    p->running = 1;
    p->thread = -1;

    o->vtbl = &obj_vtbl;
    o->kind = 2;
    o->player = p;
    o->itf_play.vtbl = &play_vtbl; o->itf_play.obj = o;
    o->itf_bq.vtbl = &bq_vtbl;     o->itf_bq.obj = o;
    o->itf_vol.vtbl = &volume_vtbl; o->itf_vol.obj = o;
    o->itf_seek.vtbl = &seek_vtbl; o->itf_seek.obj = o;
    o->itf_pf.vtbl = &prefetch_vtbl; o->itf_pf.obj = o;
    *out = (void *) &o->vtbl;
    return SL_OK;
}

static int uri_audio_thread(SceSize args, void *argp);
static int play_set(void *s, uint32_t st) {
    { extern void vglinit_log(const char*,int); vglinit_log("play_set", (int) st); }
    sl_object *o = obj_of(s);
    if (!o || !o->player) return SL_ERR_PARAM;
    sl_player *p = o->player;
    if (st == SL_PLAYING) {
        p->playing = 1;
        if (p->fd < 0) open_audio_port(p);
        if (p->thread <= 0 && p->fd >= 0) {
            SceUID th;
            if (p->uri_mode) {
                th = sceKernelCreateThread("sl_uri", uri_audio_thread, 0x10000100,
                                           0x10000, 0, 0, NULL);
                vglinit_log("uri audio thread", th);
            } else {
                th = sceKernelCreateThread("sl_audio", audio_thread, 0x10000100,
                                           0x8000, 0, 0, NULL);
                vglinit_log("audio thread", th);
            }
            p->thread = th;
            if (th >= 0) {
                int sr = sceKernelStartThread(th, sizeof(p), &p);
                vglinit_log(p->uri_mode ? "uri audio start" : "audio thread start", sr);
                if (sr < 0) {
                    /* The thread never ran: release its UID ourselves. */
                    sceKernelDeleteThread(th);
                    p->thread = -1;
                    p->playing = 0;
                }
            }
        }
    } else {
        p->playing = 0;
    }
    return SL_OK;
}

static int play_get(void *s, uint32_t *st) {
    { static int _n; if (_n < 20) { ++_n; extern void vglinit_log(const char*,int); vglinit_log("play_get self", (int)(uintptr_t) s); } }
    sl_object *o = obj_of(s);
    if ((uintptr_t) st < 0x10000u || !o || !o->player) return SL_ERR_PARAM;
    *st = o->player->playing ? SL_PLAYING : SL_STOPPED;
    return SL_OK;
}

static int bq_enqueue(void *s, const void *buf, uint32_t size) {
    sl_object *o = obj_of(s);
    if (!o || !o->player || !buf) return SL_ERR_PARAM;
    sl_player *p = o->player;
     { static int _n; if (_n < 8) { _n++; extern void vglinit_log(const char*, int); vglinit_log("bq enqueue", (int) size); vglinit_log("bq playing", (int) p->playing); } }
   unsigned avail = RING_SIZE - (p->wpos - p->rpos);
    if (size > avail) size = avail & ~1u;
    /* the port runs at 48000 Hz while the engine feeds 44100 Hz: resample with a
       carried phase so chunk boundaries stay continuous */
    const int16_t *src = (const int16_t *) buf;
    unsigned frames = size / 4;                /* stereo 16-bit frames */
    unsigned in = 0;
    while (in + 1 < frames) {
        int a0 = src[in * 2 + 0], a1 = src[in * 2 + 1];
        int b0 = src[(in + 1) * 2 + 0], b1 = src[(in + 1) * 2 + 1];
        unsigned frac = p->resample_phase;
        int16_t o0 = (int16_t) (a0 + ((b0 - a0) * (int) frac) / 160);
        int16_t o1 = (int16_t) (a1 + ((b1 - a1) * (int) frac) / 160);
        p->ring[p->wpos & RING_MASK] = (unsigned char) (o0 & 0xFF);
        p->ring[(p->wpos + 1) & RING_MASK] = (unsigned char) ((o0 >> 8) & 0xFF);
        p->wpos += 2;
        p->ring[p->wpos & RING_MASK] = (unsigned char) (o1 & 0xFF);
        p->ring[(p->wpos + 1) & RING_MASK] = (unsigned char) ((o1 >> 8) & 0xFF);
        p->wpos += 2;
        p->resample_phase += 147;
        while (p->resample_phase >= 160) { p->resample_phase -= 160; ++in; }
        if (p->wpos - p->rpos > RING_SIZE - 8) break;
    }
    if (p->chunk_head - p->chunk_tail < MAX_CHUNKS) {
        p->chunk_len[p->chunk_head & (MAX_CHUNKS - 1)] = (size > 0) ? size : 2;
        p->chunk_head++;
    }
    return SL_OK;
}

static int bq_clear(void *s) {
    sl_object *o = obj_of(s);
    if (!o || !o->player) return SL_ERR_PARAM;
    o->player->rpos = o->player->wpos;
    o->player->chunk_head = o->player->chunk_tail = 0;
    return SL_OK;
}

static int bq_regcb(void *s, void *cb, void *u) {
    sl_object *o = obj_of(s);
    if (!o || !o->player) return SL_ERR_PARAM;
    { extern void vglinit_log(const char*,int); vglinit_log("bq regcb", cb != 0); }
    o->player->cb_iface = s;
    o->player->cb = (void (*)(void *, void *)) cb;
    o->player->cb_user = u;
    return SL_OK;
}

/* ---------------- entry point ---------------- */
int sc_slCreateEngine(void **pEngine, unsigned numOptions, const void *options,
                   unsigned numInterfaces, const void **ids, const int *required) {
    (void) numOptions; (void) options; (void) numInterfaces; (void) ids; (void) required;
    sl_object *o = (sl_object *) calloc(1, sizeof(sl_object));
    if (!o) return SL_ERR_MEM;
    tombstone_remove(o);
    o->vtbl = &obj_vtbl;
    o->kind = 0;
    o->state = SL_STATE_UNREALIZED;
    o->itf_engine.vtbl = &engine_vtbl; o->itf_engine.obj = o;
    *pEngine = (void *) &o->vtbl;
    return SL_OK;
}

/* ================= URI (file) audio player: MP3 -> sceAudiodec -> sceAudioOut ================= */
#include <psp2/audiodec.h>
#include <psp2/audioout.h>

static const unsigned uri_rates[3][3] = {
    { 44100, 48000, 32000 }, { 22050, 24000, 16000 }, { 11025, 12000, 8000 }
};
static const unsigned short uri_br1[16] = { 0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0 };
static const unsigned short uri_br2[16] = { 0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0 };

static int uri_audio_thread(SceSize args, void *argp) {
    sl_player *p = *(sl_player **) argp;
    (void) args;
    extern void *AAssetManager_open(void *mgr, const char *filename, int mode);
    extern int AAsset_read(void *a, void *buf, unsigned count);
    extern int AAsset_getLength(void *a);
    extern void AAsset_close(void *a);
    extern void vglinit_log(const char *, int);

    unsigned char *file = NULL;
    unsigned char *es = NULL;
    short *pcm = NULL;
    short *outb = NULL;
    SceAudiodecCtrl ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    int decoder_created = 0;
    int len = 0, got = 0;
    if (p->uri_name[0]) {
        void *a = AAssetManager_open(0, p->uri_name, 0);
        if (!a) { vglinit_log("uri open FAIL", 0); goto out; }
        len = AAsset_getLength(a);
        file = (unsigned char *) malloc(len > 0 ? (unsigned) len : 1);
        if (!file) { AAsset_close(a); goto out; }
        while (got < len) { int r = AAsset_read(a, file + got, (unsigned) (len - got)); if (r <= 0) break; got += r; }
        AAsset_close(a);
    } else if (p->afd >= 0) {
        extern long lseek(int, long, int);
        extern int read(int, void *, unsigned int);
        { long _ls = lseek(p->afd, (long) p->aoff, 0); vglinit_log("afd lseek rc", (int) _ls); vglinit_log("afd fd used", p->afd); vglinit_log("afd aoff", (int) p->aoff); }
        len = (int) (p->alen ? p->alen : (8u * 1024u * 1024u));
        file = (unsigned char *) malloc(len > 0 ? (unsigned) len : 1);
        if (!file) goto out;
        { int _r0 = -999; while (got < len) { int r = read(p->afd, file + got, (unsigned) (len - got)); if (_r0 == -999) _r0 = r; if (r <= 0) break; got += r; } vglinit_log("afd read r0", _r0); }
        vglinit_log("afd file bytes", got);
    } else { vglinit_log("uri no source", 0); goto out; }
    vglinit_log("uri file bytes", got);

    int pos = 0;
    if (got > 10 && file[0] == 'I' && file[1] == 'D' && file[2] == '3') {
        int sz = ((file[6] & 0x7f) << 21) | ((file[7] & 0x7f) << 14) | ((file[8] & 0x7f) << 7) | (file[9] & 0x7f);
        pos = 10 + sz;
    }

    SceAudiodecInitParam ip;
    memset(&ip, 0, sizeof(ip));
    ip.size = sizeof(SceAudiodecInitParam);
    ip.mp3.size = sizeof(SceAudiodecInitStreamParam);
    ip.mp3.totalStreams = 8;
    int rc = sceAudiodecInitLibrary(SCE_AUDIODEC_TYPE_MP3, &ip);
    vglinit_log("audiodec init", rc);
    /* Another player may already have the MP3 library up: that is fine. */
    if (rc != 0 && (uint32_t) rc != SCE_AUDIODEC_ERROR_ALREADY_INITIALIZED) goto out;

    ctrl.size = sizeof(SceAudiodecCtrl);
    SceAudiodecInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(SceAudiodecInfoMp3);
    int first_ch = 2, first_vb = 3;
    { int sp = pos; while (sp + 4 <= got) {
          if (!(file[sp] == 0xFF && (file[sp+1] & 0xE0) == 0xE0)) { ++sp; continue; }
          unsigned hh = ((unsigned) file[sp]<<24)|((unsigned)file[sp+1]<<16)|((unsigned)file[sp+2]<<8)|file[sp+3];
          int vv = (hh>>19)&3, ll=(hh>>17)&3, bb=(hh>>12)&0xF, ss=(hh>>10)&3;
          if (vv==1||ll!=1||bb==0||bb==15||ss==3){++sp;continue;}
          first_vb=vv; first_ch = (((hh>>6)&3)==3)?1:2; break; } }
    vglinit_log("uri mp3 ch", first_ch);
    vglinit_log("uri mp3 ver", first_vb);
    info.mp3.ch = first_ch;
    info.mp3.version = first_vb;
    ctrl.pInfo = &info;
    /* sceAudiodec wants its ES/PCM buffers 256-byte aligned. */
    es = (unsigned char *) memalign(0x100, 0x2000);
    pcm = (short *) memalign(0x100, 0x8000);
    outb = (short *) memalign(0x100, 0x20000);
    if (!es || !pcm || !outb) { vglinit_log("uri alloc FAIL", 0); goto out; }
    memset(es, 0, 0x2000);
    ctrl.pEs = es; ctrl.maxEsSize = 0x2000;
    ctrl.pPcm = pcm; ctrl.maxPcmSize = 0x8000;
    ctrl.wordLength = 16;
    rc = sceAudiodecCreateDecoder(&ctrl, SCE_AUDIODEC_TYPE_MP3);
    vglinit_log("audiodec created", rc);
    vglinit_log("audiodec handle", ctrl.handle);
    if (rc != 0) goto out;
    decoder_created = 1;

    unsigned acc = 0;            /* 48k frames accumulated in outb */
    unsigned rate = 0;
    double src_pos = 0.0; long long src_base = 0; int prev_l = 0, prev_r = 0, have_prev = 0;
    unsigned long long frames_out = 0;

    int start_pos = pos;
restart_bgm:
    while (p->running && got > 0) {
        if (!p->playing) { sceKernelDelayThread(2000); continue; }
        if (pos + 4 >= got) break;
        if (!(file[pos] == 0xFF && (file[pos + 1] & 0xE0) == 0xE0)) { ++pos; continue; }
        unsigned h = ((unsigned) file[pos] << 24) | ((unsigned) file[pos + 1] << 16) | ((unsigned) file[pos + 2] << 8) | file[pos + 3];
        int vb = (int) ((h >> 19) & 3), layer = (int) ((h >> 17) & 3);
        int bri = (int) ((h >> 12) & 0xF), sri = (int) ((h >> 10) & 3), pad = (int) ((h >> 9) & 1);
        if (vb == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) { ++pos; continue; }
        int mpeg1 = (vb == 3);
        unsigned r = uri_rates[mpeg1 ? 0 : (vb == 2 ? 1 : 2)][sri];
        unsigned br = (unsigned) (mpeg1 ? uri_br1[bri] : uri_br2[bri]) * 1000u;
        unsigned fsize = (mpeg1 ? 144u : 72u) * br / r + (unsigned) pad;
        if (fsize < 4 || (int) (pos + fsize) > got) break;
        if (rate == 0) { rate = r; vglinit_log("uri mp3 rate", (int) rate); }
        { unsigned avail = (unsigned) (got - pos); if (avail > ctrl.maxEsSize) avail = ctrl.maxEsSize; if (avail > 0x2000u) avail = 0x2000u; memset(es, 0, ctrl.maxEsSize > 0x2000u ? 0x2000u : ctrl.maxEsSize); memcpy(es, file + pos, avail); }
        ctrl.outputPcmSize = 0;
        rc = sceAudiodecDecode(&ctrl);
        if (rc != 0) { static int _dc; if (_dc < 3) { ++_dc; vglinit_log("audiodec decode", rc); } pos += (int) fsize; continue; }
        pos += ctrl.inputEsSize ? (int) ctrl.inputEsSize : (int) fsize;
        unsigned inFrames = ctrl.outputPcmSize / (2u * (unsigned) first_ch);
        const short *src = pcm;
        { double step = (double) rate / 48000.0;
          for (unsigned i = 0; i < inFrames; ++i) {
              int cur_l = src[i * first_ch], cur_r = (first_ch == 2) ? src[i * first_ch + 1] : cur_l;
              long long g = src_base + (long long) i;
              if (have_prev) {
                  while (src_pos < (double) g) {
                      double f = src_pos - (double) (g - 1);
                      outb[acc * 2] = (short) (prev_l + (cur_l - prev_l) * f);
                      outb[acc * 2 + 1] = (short) (prev_r + (cur_r - prev_r) * f);
                      ++acc;
                      if (acc == 1024) { if (p->fd >= 0) sceAudioOutOutput(p->fd, outb); acc = 0; frames_out += 1024; }
                      src_pos += step;
                  }
              }
              prev_l = cur_l; prev_r = cur_r; have_prev = 1;
          }
          src_base += inFrames;
        }
    }
    if (p->running && p->playing && got > 200000) { pos = start_pos; src_pos = 0.0; src_base = 0; have_prev = 0; acc = 0; goto restart_bgm; }
    vglinit_log("uri audio end frames", (int) (frames_out & 0x7fffffff));
out:
    if (decoder_created) {
        sceAudiodecDeleteDecoder(&ctrl);
    }
    free(es); free(pcm); free(outb); free(file);
    p->playing = 0;
    p->thread = -1; /* allow replay after end; no sl_player access after this line */
    sceKernelExitDeleteThread(0);
    return 0;
}
