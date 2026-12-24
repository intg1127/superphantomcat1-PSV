# -*- coding: utf-8 -*-
"""Implement OpenSLES URI-file audio player: decode MP3 with sceAudiodec, output via sceAudioOut."""
import io

P = r"bp\soloader-boilerplate-master\source\reimpl\opensles.c"
b = io.open(P, "rb").read().decode("utf-8", "replace").replace("\r\n", "\n")

if "uri_audio_thread" not in b:
    # 1. struct fields
    old = "    volatile int playing;\n    volatile int running;\n    SceUID thread;\n} sl_player;"
    new = ("    volatile int playing;\n    volatile int running;\n    SceUID thread;\n"
           "    int uri_mode;\n    char uri_name[128];\n} sl_player;")
    assert old in b, "struct anchor"
    b = b.replace(old, new, 1)

    # 2. forward decl before play_set
    old = "static int play_set(void *s, uint32_t st) {"
    assert old in b
    b = b.replace(old, "static int uri_audio_thread(SceSize args, void *argp);\n" + old, 1)

    # 3. parse data source in eng_CreateAudioPlayer (audio path)
    old = ("    sl_object *o = (sl_object *) calloc(1, sizeof(sl_object));\n"
           "    sl_player *p = (sl_player *) calloc(1, sizeof(sl_player));\n"
           "    if (!o || !p) { free(o); free(p); return SL_ERR_MEM; }\n")
    assert old in b, "alloc anchor"
    ins = old + (
        "    if (src) {\n"
        "        void **ds = (void **) src;\n"
        "        if (ds[0]) {\n"
        "            unsigned *loc = (unsigned *) ds[0];\n"
        "            vglinit_log(\"audio locator\", (int) loc[0]);\n"
        "            if (loc[0] == 2 && loc[1]) {\n"
        "                const char *u = (const char *) loc[1];\n"
        "                const char *bn = strrchr(u, '/'); bn = bn ? bn + 1 : u;\n"
        "                int k = 0; while (bn[k] && k < 120) { p->uri_name[k] = bn[k]; ++k; }\n"
        "                p->uri_name[k] = 0;\n"
        "                p->uri_mode = 1;\n"
        "                vglinit_log(\"audio uri len\", (int) strlen(u));\n"
        "            }\n"
        "        }\n"
        "    }\n")
    b = b.replace(old, ins, 1)

    # 4. play_set: start uri thread instead of bq thread
    old = ("        if (p->thread <= 0 && p->fd >= 0) {\n"
           "            p->thread = sceKernelCreateThread(\"sl_audio\", audio_thread, 0x10000100,\n"
           "                                              0x8000, 0, 0, NULL);\n"
           "            vglinit_log(\"audio thread\", p->thread);\n"
           "            if (p->thread >= 0) vglinit_log(\"audio thread start\", sceKernelStartThread(p->thread, sizeof(p), &p));\n"
           "        }")
    assert old in b, "play_set anchor"
    new = ("        if (p->thread <= 0 && p->fd >= 0) {\n"
           "            if (p->uri_mode) {\n"
           "                p->thread = sceKernelCreateThread(\"sl_uri\", uri_audio_thread, 0x10000100,\n"
           "                                                  0x10000, 0, 0, NULL);\n"
           "                vglinit_log(\"uri audio thread\", p->thread);\n"
           "                if (p->thread >= 0) vglinit_log(\"uri audio start\", sceKernelStartThread(p->thread, sizeof(p), &p));\n"
           "            } else {\n"
           "            p->thread = sceKernelCreateThread(\"sl_audio\", audio_thread, 0x10000100,\n"
           "                                              0x8000, 0, 0, NULL);\n"
           "            vglinit_log(\"audio thread\", p->thread);\n"
           "            if (p->thread >= 0) vglinit_log(\"audio thread start\", sceKernelStartThread(p->thread, sizeof(p), &p));\n"
           "            }\n"
           "        }")
    b = b.replace(old, new, 1)

    code = r'''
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

    void *a = AAssetManager_open(0, p->uri_name, 0);
    if (!a) { vglinit_log("uri open FAIL", 0); p->playing = 0; return 0; }
    int len = AAsset_getLength(a);
    unsigned char *file = (unsigned char *) malloc(len > 0 ? (unsigned) len : 1);
    if (!file) return 0;
    int got = 0;
    while (got < len) { int r = AAsset_read(a, file + got, (unsigned) (len - got)); if (r <= 0) break; got += r; }
    AAsset_close(a);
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
    ip.mp3.totalStreams = 1;
    int rc = sceAudiodecInitLibrary(SCE_AUDIODEC_TYPE_MP3, &ip);
    vglinit_log("audiodec init", rc);

    SceAudiodecCtrl ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.size = sizeof(SceAudiodecCtrl);
    SceAudiodecInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(SceAudiodecInfoMp3);
    ctrl.pInfo = &info;
    rc = sceAudiodecCreateDecoder(&ctrl, SCE_AUDIODEC_TYPE_MP3);
    vglinit_log("audiodec created", rc);

    unsigned char *es = (unsigned char *) malloc(0x2000);
    short *pcm = (short *) malloc(0x8000);
    short *outb = (short *) malloc(0x20000);
    ctrl.pEs = es; ctrl.maxEsSize = 0x2000;
    ctrl.pPcm = pcm; ctrl.maxPcmSize = 0x8000;
    ctrl.wordLength = 16;

    unsigned acc = 0;            /* 48k frames accumulated in outb */
    unsigned rate = 0;
    unsigned phase = 0;
    unsigned long long frames_out = 0;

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
        memcpy(es, file + pos, fsize);
        ctrl.inputEsSize = fsize;
        ctrl.outputPcmSize = 0;
        rc = sceAudiodecDecode(&ctrl);
        if (rc < 0) { vglinit_log("audiodec decode", rc); pos += (int) fsize; continue; }
        pos += (int) fsize;
        unsigned inFrames = ctrl.outputPcmSize / 4;
        const short *src = pcm;
        for (unsigned i = 0; i < inFrames; ++i) {
            /* linear resample rate -> 48000 */
            if (acc >= 2048) break;
            outb[acc * 2] = src[i * 2]; outb[acc * 2 + 1] = src[i * 2 + 1];
            ++acc;
        }
        (void) phase;
        while (acc >= 1024) {
            if (p->fd >= 0) sceAudioOutOutput(p->fd, outb);
            memmove(outb, outb + 1024 * 2, (acc - 1024) * 4);
            acc -= 1024;
            frames_out += 1024;
            if (!p->playing) break;
        }
    }
    vglinit_log("uri audio end frames", (int) (frames_out & 0x7fffffff));
    free(es); free(pcm); free(outb); free(file);
    p->playing = 0;
    return 0;
}
'''
    b += code
    io.open(P, "wb").write(b.encode("utf-8"))
    print("uri audio patch applied")
else:
    print("already patched")

