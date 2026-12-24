/*
 * SuperCat remake demo -- level map100 on PS Vita.
 * Standalone homebrew (viteGL GLES2), data packed in the VPK under data/.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <psp2/types.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/ctrl.h>
#include <vitaGL.h>
#include <vitashark.h>
#include "gen_assets.h"

/* ------------------------------------------------------------------ */

static int g_fd = -1;
static char g_buf[384];

#include <stdarg.h>
int sceClibPrintf(const char *fmt, ...) {
    char vb[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(vb, sizeof(vb), fmt, ap);
    va_end(ap);
    if (n > 0 && g_fd >= 0) {
        int len = n < (int) sizeof(vb) - 1 ? n : (int) sizeof(vb) - 1;
        sceIoWrite(g_fd, vb, len);
        if (len == 0 || vb[len - 1] != '\n') sceIoWrite(g_fd, "\n", 1);
    }
    return n;
}

void vglinit_log(const char *tag, int val) {
    if (g_fd < 0) return;
    int n = snprintf(g_buf, sizeof(g_buf), "vgl: %s=%d\n", tag, val);
    if (n > 0) sceIoWrite(g_fd, g_buf, n);
}

int g_cfg_dump = 0, g_cfg_fill = 0, g_cfg_magic = 0, g_cfg_noblit = 0;
GLboolean vgl_degraded = GL_FALSE;

static void logstr(const char *s) {
    if (g_fd >= 0) sceIoWrite(g_fd, s, (int) strlen(s));
}

static void *xread(const char *path, unsigned *out_len) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return NULL;
    int size = (int) sceIoLseek(fd, 0, SCE_SEEK_END);
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    void *b = malloc(size + 1);
    if (!b) { sceIoClose(fd); return NULL; }
    int rd = 0;
    while (rd < size) {
        int r = sceIoRead(fd, (char *) b + rd, size - rd);
        if (r <= 0) break;
        rd += r;
    }
    sceIoClose(fd);
    if (out_len) *out_len = (unsigned) rd;
    return b;
}

/* ------------------------------------------------------------------ level */

typedef struct { char name[24]; unsigned short *tiles; } Layer;
typedef struct { char type[24]; int x, y, w, h; } Obj;

static struct {
    int W, H, tw, th;
    int nl;
    Layer layers[16];
    int no;
    Obj *objs;
} L;

static unsigned char *g_pack;

static Layer *find_layer(const char *name) {
    for (int i = 0; i < L.nl; ++i)
        if (!strcmp(L.layers[i].name, name)) return &L.layers[i];
    return NULL;
}

static int load_level(const char *path) {
    unsigned n;
    unsigned char *b = (unsigned char *) xread(path, &n);
    if (!b) return 0;
    g_pack = b;
    if (memcmp(b, "SCLV", 4)) return 0;
    unsigned char *p = b + 4;
#define RD(v) do { memcpy(&(v), p, 4); p += 4; } while (0)
    unsigned ver, W, H, tw, th, nl;
    RD(ver); RD(W); RD(H); RD(tw); RD(th); RD(nl);
    L.W = W; L.H = H; L.tw = tw; L.th = th;
    if (nl > 16) nl = 16;
    L.nl = nl;
    for (unsigned i = 0; i < nl; ++i) {
        unsigned nlen; RD(nlen);
        int c = nlen < 23 ? (int) nlen : 23;
        memcpy(L.layers[i].name, p, c); L.layers[i].name[c] = 0; p += nlen;
        unsigned nt; RD(nt);
        L.layers[i].tiles = (unsigned short *) p;
        p += nt * 2;
    }
    unsigned no; RD(no);
    L.no = (int) no;
    L.objs = (Obj *) calloc(no ? no : 1, sizeof(Obj));
    for (unsigned i = 0; i < no; ++i) {
        unsigned tlen; RD(tlen);
        int c = tlen < 23 ? (int) tlen : 23;
        memcpy(L.objs[i].type, p, c); L.objs[i].type[c] = 0; p += tlen;
        memcpy(&L.objs[i].x, p, 4); p += 4;
        memcpy(&L.objs[i].y, p, 4); p += 4;
        memcpy(&L.objs[i].w, p, 4); p += 4;
        memcpy(&L.objs[i].h, p, 4); p += 4;
        unsigned nlen; RD(nlen);
        p += nlen;
    }
#undef RD
    return 1;
}

static Layer *g_main, *g_bg, *g_danger;

static int tile_solid(int tx, int ty) {
    if (!g_main || tx < 0 || ty < 0 || tx >= L.W || ty >= L.H) return 0;
    return g_main->tiles[ty * L.W + tx] != 0;
}

/* ------------------------------------------------------------------ gfx */

typedef struct { float x, y, u, v; } V;

static GLuint prog;
static GLint a_pos, a_uv, u_cam, u_tex, u_tint, u_texmix;
static GLuint vbo_static, ibo_static, vbo_dyn, ibo_dyn;
static GLuint tex_ts, tex_cat;
static int n_stat_quads;
static int n_stat_idx;
static V *g_static_verts;
static unsigned short *g_static_idx;

static const char *VS =
    "attribute vec2 a_pos;\n"
    "attribute vec2 a_uv;\n"
    "varying vec2 v_uv;\n"
    "uniform vec2 u_cam;\n"
    "void main() {\n"
    "  vec2 p = (a_pos - u_cam) * vec2(1.0/960.0, 1.0/544.0);\n"
    "  gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);\n"
    "  v_uv = a_uv;\n"
    "}\n";

static const char *FS =
    "precision mediump float;\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec4 u_tint;\n"
    "uniform float u_texmix;\n"
    "void main() {\n"
    "  vec4 c = texture2D(u_tex, v_uv) * u_tint;\n"
    "  gl_FragColor = vec4(mix(u_tint.rgb, c.rgb, u_texmix), mix(u_tint.a, c.a, u_texmix));\n"
    "}\n";

static GLuint compile_sh(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    int ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    vglinit_log("shader compile", ok);
    return s;
}

static GLuint make_tex(const unsigned char *rgba, int w, int h) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

static void put_quad(V *v, int *nv, int *ni, unsigned short *idx,
                     float x, float y, float w, float h,
                     float u0, float v0, float u1, float v1) {
    int b = *nv;
    v[b + 0].x = x;       v[b + 0].y = y;       v[b + 0].u = u0; v[b + 0].v = v0;
    v[b + 1].x = x + w;   v[b + 1].y = y;       v[b + 1].u = u1; v[b + 1].v = v0;
    v[b + 2].x = x + w;   v[b + 2].y = y + h;   v[b + 2].u = u1; v[b + 2].v = v1;
    v[b + 3].x = x;       v[b + 3].y = y + h;   v[b + 3].u = u0; v[b + 3].v = v1;
    int ib = *ni;
    idx[ib + 0] = (unsigned short) (b + 0); idx[ib + 1] = (unsigned short) (b + 1); idx[ib + 2] = (unsigned short) (b + 2);
    idx[ib + 3] = (unsigned short) (b + 2); idx[ib + 4] = (unsigned short) (b + 3); idx[ib + 5] = (unsigned short) (b + 0);
    *nv += 4;
    *ni += 6;
}

static void build_static(void) {
    int maxq = 0;
    for (int i = 0; i < L.nl; ++i)
        if (!strcmp(L.layers[i].name, "main") || !strcmp(L.layers[i].name, "mainBG"))
            for (int k = 0; k < L.W * L.H; ++k) if (L.layers[i].tiles[k]) ++maxq;
    n_stat_quads = maxq;
    g_static_verts = (V *) malloc(sizeof(V) * 4 * maxq);
    g_static_idx = (unsigned short *) malloc(sizeof(unsigned short) * 6 * maxq);
    int nv = 0, ni = 0;
    const float tsw = (float) TS_W, tsh = (float) TS_H;
    /* order: mainBG first, then main */
    const char *order[2] = { "mainBG", "main" };
    for (int o = 0; o < 2; ++o) {
        Layer *l = find_layer(order[o]);
        if (!l) continue;
        for (int ty = 0; ty < L.H; ++ty)
            for (int tx = 0; tx < L.W; ++tx) {
                unsigned gid = l->tiles[ty * L.W + tx];
                if (!gid) continue;
                int i = (int) gid - 1;
                int sx = (i % 10) * 70, sy = (i / 10) * 70;
                put_quad(g_static_verts, &nv, &ni, g_static_idx,
                         (float) (tx * 64 + TS_OFFX), (float) (ty * 64 + TS_OFFY), 70.f, 70.f,
                         sx / tsw, sy / tsh, (sx + 70) / tsw, (sy + 70) / tsh);
            }
    }
    n_stat_quads = nv / 4;
    n_stat_idx = ni;
    /* client-side arrays, exactly like viteGL's glesgear sample; no VBOs */
    vglinit_log("static quads", n_stat_quads);
}

static void gfx_init(void) {
    int sv = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(sv, 1, &VS, NULL); glCompileShader(sv);
    int sf = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(sf, 1, &FS, NULL); glCompileShader(sf);
    int okv = 0, okf = 0;
    glGetShaderiv(sv, GL_COMPILE_STATUS, &okv);
    glGetShaderiv(sf, GL_COMPILE_STATUS, &okf);
    vglinit_log("vs ok", okv); vglinit_log("fs ok", okf);
    prog = glCreateProgram();
    glAttachShader(prog, sv); glAttachShader(prog, sf);
    glBindAttribLocation(prog, 0, "a_pos");
    glBindAttribLocation(prog, 1, "a_uv");
    glLinkProgram(prog);
    int okl = 0; glGetProgramiv(prog, GL_LINK_STATUS, &okl);
    vglinit_log("link ok", okl);
    glUseProgram(prog);
    a_pos = 0; a_uv = 1;
    u_cam = glGetUniformLocation(prog, "u_cam");
    u_tex = glGetUniformLocation(prog, "u_tex");
    u_tint = glGetUniformLocation(prog, "u_tint");
    u_texmix = glGetUniformLocation(prog, "u_texmix");
    vglinit_log("u_cam", u_cam); vglinit_log("u_tint", u_tint); vglinit_log("u_texmix", u_texmix);

    unsigned n;
    unsigned char *ts = (unsigned char *) xread("app0:/data/forest2.rgba", &n);
    vglinit_log("ts read", ts ? (int) n : -1);
    if (ts) { tex_ts = make_tex(ts, TS_W, TS_H); free(ts); }
    unsigned char *cs = (unsigned char *) xread("app0:/data/cat_strip.rgba", &n);
    vglinit_log("cat read", cs ? (int) n : -1);
    if (cs) { tex_cat = make_tex(cs, PL_FW * 31, PL_FH); free(cs); }
}

/* ------------------------------------------------------------------ player */

static const int COIN_N = 64;
static int g_coin_n;
static int g_coin_x[64], g_coin_y[64];
static unsigned char g_coin_got[64];

static float px, py, vx, vy;
static int on_ground;
static int face_left;
static int anim_t;
static int g_state;       /* 0 play, 1 cleared */
static int g_coins;

static const float SPD = 210.f, GRAV = 1500.f, JUMPV = 620.f;
static const float PW = 30.f, PH = 52.f;

static int overlap_solid(float x0, float y0, float x1, float y1) {
    int tx0 = (int) (x0 / 64), tx1 = (int) (x1 / 64);
    int ty0 = (int) (y0 / 64), ty1 = (int) (y1 / 64);
    for (int ty = ty0; ty <= ty1; ++ty)
        for (int tx = tx0; tx <= tx1; ++tx)
            if (tile_solid(tx, ty)) return 1;
    return 0;
}

static void respawn(void) {
    px = 768.f + 32.f; py = 2368.f;
    vx = 0; vy = 0; on_ground = 1;
}

static void player_update(float dt, SceCtrlData *pad, int pressed) {
    int left = (pad->buttons & SCE_CTRL_LEFT) != 0;
    int right = (pad->buttons & SCE_CTRL_RIGHT) != 0;
    int jump = (pad->buttons & (SCE_CTRL_CROSS));
    int jump_edge = (pressed & SCE_CTRL_CROSS) && !(pad->buttons & SCE_CTRL_CROSS);

    if (left && !right) { vx = -SPD; face_left = 1; }
    else if (right && !left) { vx = SPD; face_left = 0; }
    else vx = 0;

    if ((pad->buttons & SCE_CTRL_CROSS) && on_ground) {
        vy = -JUMPV; on_ground = 0;
    }
    vy += GRAV * dt;
    if (vy > 900) vy = 900;

    /* X axis */
    px += vx * dt;
    if (overlap_solid(px - PW / 2, py - PH, px + PW / 2, py - 1)) {
        if (vx > 0) px = (float) ((int) ((px + PW / 2) / 64) * 64) - PW / 2 - 0.01f;
        else if (vx < 0) px = (float) ((int) (((px - PW / 2) / 64) + 1) * 64) + PW / 2 + 0.01f;
        vx = 0;
    }
    /* Y axis */
    float oy = py;
    py += vy * dt;
    if (overlap_solid(px - PW / 2, py - PH, px + PW / 2, py - 1)) {
        if (vy > 0) {
            py = (float) ((int) ((py - 1) / 64) * 64);
            on_ground = 1;
        } else {
            py = (float) (((int) ((py - PH) / 64)) + 1) * 64 + PH;
        }
        vy = 0;
    } else if (vy > 0) {
        on_ground = 0;
    }
    if (vx == 0 && on_ground) anim_t = 0; /* idle */
    else ++anim_t;

    /* dangerous tiles */
    if (g_danger) {
        int tx0 = (int) ((px - PW / 2) / 64), tx1 = (int) ((px + PW / 2) / 64);
        int ty0 = (int) ((py - PH) / 64), ty1 = (int) ((py - 1) / 64);
        for (int ty = ty0; ty <= ty1; ++ty)
            for (int tx = tx0; tx <= tx1; ++tx) {
                if (tx < 0 || ty < 0 || tx >= L.W || ty >= L.H) continue;
                if (g_danger->tiles[ty * L.W + tx]) respawn();
            }
    }
    if (py > (float) (L.H * 64 + 200)) respawn();

    /* coins */
    for (int i = 0; i < g_coin_n; ++i) {
        if (g_coin_got[i]) continue;
        if (px > g_coin_x[i] - 20 && px < g_coin_x[i] + 20 &&
            py - 30 > g_coin_y[i] - 22 && py - 30 < g_coin_y[i] + 22) {
            g_coin_got[i] = 1; ++g_coins;
        }
    }
    /* goal: right end of level */
    if (px > (float) (L.W * 64 - 80)) g_state = 1;
    (void) jump; (void) jump_edge;
}

/* ------------------------------------------------------------------ draw */

static void set_attrs(const V *base) {
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(V), (const void *) ((const char *) base + offsetof(V, x)));
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(V), (const void *) ((const char *) base + offsetof(V, u)));
}

static void draw_static(void) {
    if (!n_stat_quads) return;
    set_attrs(g_static_verts);
    glDrawElements(GL_TRIANGLES, n_stat_idx, GL_UNSIGNED_SHORT, g_static_idx);
}

static V g_dyn[512];
static unsigned short g_dynidx[512];

static void draw_dyn(int nquads) {
    if (!nquads) return;
    set_attrs(g_dyn);
    glDrawElements(GL_TRIANGLES, 6 * nquads, GL_UNSIGNED_SHORT, g_dynidx);
}

static void draw_frame(float camx, float camy) {
    glClearColor(0.25f, 0.35f, 0.55f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(prog);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(u_tex, 0);
    glUniform2f(u_cam, camx, camy);
    glUniform4f(u_tint, 1, 1, 1, 1);
    glUniform1f(u_texmix, 1.f);

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glBindTexture(GL_TEXTURE_2D, tex_ts);
    draw_static();

    /* player sprite */
    int nq = 0, ni = 0;
    int frame;
    if (!on_ground) frame = PL_JUMP0 + (anim_t / 6) % PL_JUMP_N;
    else if (vx != 0) frame = PL_RUN0 + (anim_t / 4) % PL_RUN_N;
    else frame = PL_IDLE0 + (anim_t / 8) % PL_IDLE_N;
    float sx = frame * PL_FW;
    float dw = PL_FW, dh = PL_FH;
    float dx = px - dw / 2, dy = py - dh + 4;
    if (face_left) put_quad(g_dyn, &nq, &ni, g_dynidx, dx, dy, dw, dh,
        (sx + dw) / (PL_FW * 31), 0, sx / (PL_FW * 31), 1);
    else put_quad(g_dyn, &nq, &ni, g_dynidx, dx, dy, dw, dh,
        sx / (PL_FW * 31), 0, (sx + dw) / (PL_FW * 31), 1);
    glBindTexture(GL_TEXTURE_2D, tex_cat);
    draw_dyn(nq / 4);

    /* coins: flat yellow */
    nq = 0; ni = 0;
    for (int i = 0; i < g_coin_n; ++i) {
        if (g_coin_got[i]) continue;
        put_quad(g_dyn, &nq, &ni, g_dynidx, g_coin_x[i] - 9, g_coin_y[i] - 9, 18, 18, 0, 0, 0, 0);
    }
    if (nq) {
        glBindTexture(GL_TEXTURE_2D, tex_ts);
        glUniform1f(u_texmix, 0.f);
        glUniform4f(u_tint, 1.f, 0.85f, 0.2f, 1.f);
        draw_dyn(nq / 4);
        glUniform1f(u_texmix, 1.f);
        glUniform4f(u_tint, 1, 1, 1, 1);
    }
    if (g_state == 1) {
        nq = 0; ni = 0;
        put_quad(g_dyn, &nq, &ni, g_dynidx, 240, 200, 480, 144, 0, 0, 0, 0);
        glUniform1f(u_texmix, 0.f);
        glUniform4f(u_tint, 0.2f, 0.9f, 0.3f, 0.8f);
        draw_dyn(nq / 4);
        glUniform1f(u_texmix, 1.f);
        glUniform4f(u_tint, 1, 1, 1, 1);
    }
}

/* ------------------------------------------------------------------ main */

int main(int argc, char *argv[]) {
    (void) argc; (void) argv;
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/supercat-demo", 0777);
    g_fd = sceIoOpen("ux0:data/supercat-demo/log.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    logstr("=== supercat demo start ===\n");

    int lv = load_level("app0:/data/level0.bin");
    vglinit_log("level loaded", lv);
    if (!lv) { logstr("level load failed\n"); sceKernelExitProcess(1); return 1; }
    vglinit_log("lvl W", L.W); vglinit_log("lvl H", L.H);
    g_main = find_layer("main"); g_bg = find_layer("mainBG"); g_danger = find_layer("dangerous");
    vglinit_log("main layer", g_main ? 1 : 0);
    vglinit_log("bg layer", g_bg ? 1 : 0);

    /* spawn + coins */
    for (int i = 0; i < L.no; ++i) {
        if (!strcmp(L.objs[i].type, "player")) { px = L.objs[i].x + 32.f; py = (float) L.objs[i].y; }
        else if (L.objs[i].type[0] == 0 && g_coin_n < COIN_N && L.objs[i].w == 0 && L.objs[i].h == 0) {
            g_coin_x[g_coin_n] = L.objs[i].x; g_coin_y[g_coin_n] = L.objs[i].y; ++g_coin_n;
        }
    }
    vglinit_log("spawn x", (int) px); vglinit_log("spawn y", (int) py); vglinit_log("coins", g_coin_n);
    if (px == 0) { px = 800; py = 2368; }
    on_ground = 1;

    {
        extern GLboolean is_shark_online;
        int sk = shark_init(NULL);
        if (sk < 0) sk = shark_init("ur0:data/external/libshacccg.suprx");
        if (sk < 0) sk = shark_init("ur0:data/libshacccg.suprx");
        vglinit_log("shark_init", sk);
        if (sk >= 0) is_shark_online = GL_TRUE;
    }
    vglInit(0);
    glViewport(0, 0, 960, 544);
    gfx_init();
    build_static();

    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);

    unsigned long long t0 = sceKernelGetProcessTimeWide();
    unsigned long long tprev = t0;
    SceCtrlData pad, oldpad;
    memset(&pad, 0, sizeof(pad)); memset(&oldpad, 0, sizeof(oldpad));
    int frames = 0;

    for (;;) {
        unsigned long long now = sceKernelGetProcessTimeWide();
        float dt = (float) (now - tprev) / 1000000.f;
        tprev = now;
        if (dt > 0.05f) dt = 0.05f;
        if (dt < 0.f) dt = 0.f;

        sceCtrlPeekBufferPositive(0, &pad, 1);
        int pressed = pad.buttons & ~oldpad.buttons;
        oldpad = pad;

        if (g_state == 0) player_update(dt, &pad, pressed);

        if ((frames % 300) == 0) {
            {
                extern void *gxm_color_surfaces_addr[];
                unsigned nz[3] = {0,0,0};
                for (int k = 0; k < 3; ++k) {
                    unsigned *pp = (unsigned *) gxm_color_surfaces_addr[k];
                    if (!pp) continue;
                    for (int j = 0; j < 960*544; j += 7) if (pp[j] & 0x00FFFFFFu) ++nz[k];
                }
                vglinit_log("px_nz0", (int) nz[0]);
                vglinit_log("px_nz1", (int) nz[1]);
                vglinit_log("px_nz2", (int) nz[2]);
            }
            vglinit_log("frame", frames);
            vglinit_log("px", (int) px); vglinit_log("py", (int) py);
            vglinit_log("vx", (int) vx); vglinit_log("ground", on_ground);
        }
        if (pad.buttons & SCE_CTRL_SELECT) break;

        float camx = px - 480.f, camy = py - 300.f;
        if (camx < 0) camx = 0;
        if (camy < 0) camy = 0;
        if (camx > L.W * 64 - 960) camx = (float) (L.W * 64 - 960);
        if (camy > L.H * 64 - 544) camy = (float) (L.H * 64 - 544);

        draw_frame(camx, camy);
        vglSwapBuffers(GL_TRUE);
        ++frames;
    }
    logstr("=== demo exit ===\n");
    sceKernelExitProcess(0);
    return 0;
}
