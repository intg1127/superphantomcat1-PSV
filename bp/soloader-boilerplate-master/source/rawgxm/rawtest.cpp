// Raw GXM selftest inside the OLD port container: uses exactly the sample
// Graphics code that is known to render in the game2d remake app.
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/gxm.h>
#include "Graphics.h"
#include "Logger.h"

extern "C" {
void gl_init(void);
void gl_swap(void);
void glClearColor(float, float, float, float);
void glClear(unsigned int);
extern void *gxm_color_surfaces_addr[];
extern int gxm_back_buffer_index;
int shark_init(const char *path);
void shark_set_allocators(void *(*mf)(size_t), void (*ff)(void *));
SceGxmProgram *shark_compile_shader_extended(const char *src, unsigned int *size, int type, int opt,
                                             int fastmath, int fastprecision, int fastint);
extern SceGxmContext *gxm_context;
extern SceGxmRenderTarget *gxm_render_target;
extern SceGxmColorSurface gxm_color_surfaces[];
extern SceGxmSyncObject *gxm_sync_objects[];
extern SceGxmDepthStencilSurface gxm_depth_stencil_surface;
extern int clear_v2_ready;
extern SceGxmVertexProgram *clear_v2_prog;
extern SceGxmFragmentProgram *clear_fragment_program_patched;
extern float *clear_v2_quad;
extern unsigned short *depth_clear_indices;
extern const SceGxmProgramParameter *clear_position, *clear_depth, *clear_color;
extern unsigned g_scene_calls, g_scene_begins;
}

static int g_log = -1;
static void rlog(const char *s) { if (g_log >= 0) sceIoWrite(g_log, s, (unsigned) strlen(s)); }
static void rlogf(const char *fmt, ...) {
    char b[256]; va_list ap; va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap); va_end(ap); rlog(b);
}

static void *xread(const char *path, unsigned *len) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return NULL;
    int size = (int) sceIoLseek(fd, 0, SCE_SEEK_END);
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    void *b = malloc(size + 1);
    if (!b) { sceIoClose(fd); return NULL; }
    int rd = 0;
    while (rd < size) { int r = sceIoRead(fd, (char *) b + rd, size - rd); if (r <= 0) break; rd += r; }
    sceIoClose(fd);
    if (len) *len = (unsigned) rd;
    return b;
}

struct V2 { float x, y, u, v; };
static V2 *g_verts;
static unsigned short *g_idx;
static SceGxmTexture g_white;
static const SceGxmProgram *g_vs, *g_fs;
static SceGxmVertexProgram *g_vp;
static SceGxmFragmentProgram *g_fp;
static const SceGxmProgramParameter *g_tint;

extern "C" int rawtest_run(void)
{
    g_log = sceIoOpen("ux0:data/supercat/rawtest.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    rlog("rawtest start\n");
    Logger::getInstance()->init();
    rlog("logger init\n");
    Graphics *G = Graphics::getInstance();
    G->initGraphics();
    rlog("initGraphics done\n");

    unsigned n = 0;
    g_vs = (const SceGxmProgram *) xread("ux0:data/supercat/raw_vert.gxp", &n);
    rlogf("vs ptr=%p n=%u\n", g_vs, n);
    g_fs = (const SceGxmProgram *) xread("ux0:data/supercat/raw_frag.gxp", &n);
    rlogf("fs ptr=%p n=%u\n", g_fs, n);
    if (!g_vs || !g_fs) { rlog("gxp missing\n"); return 1; }

    SceGxmShaderPatcherId vid = G->patcherRegisterProgram(g_vs);
    SceGxmShaderPatcherId fid = G->patcherRegisterProgram(g_fs);
    G->patcherSetProgramCreationParams(GXM_BASIC_INDEX_16BIT);
    SceGxmVertexAttribute at[2];
    memset(at, 0, sizeof(at));
    at[0].streamIndex = 0; at[0].offset = 0; at[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32; at[0].componentCount = 2;
    at[1].streamIndex = 0; at[1].offset = 8; at[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32; at[1].componentCount = 2;
    g_vp = G->patcherCreateVertexProgram(vid, at, 2, "a_position", "a_uv");
    SceGxmBlendInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.colorMask = SCE_GXM_COLOR_MASK_ALL;
    bi.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
    bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    bi.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    bi.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
    bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    g_fp = G->patcherCreateFragmentProgramBlend(fid, vid, &bi);
    g_tint = sceGxmProgramFindParameterByName(g_fs, "u_tint");
    rlogf("vp=%p fp=%p tint=%p\n", g_vp, g_fp, g_tint);

    SceUID u1, u2, u3;
    g_verts = (V2 *) G->allocGraphicsMem(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                         sizeof(V2) * 4, 4, SCE_GXM_MEMORY_ATTRIB_READ, &u1);
    g_idx = (unsigned short *) G->allocGraphicsMem(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                                   2 * 6, 2, SCE_GXM_MEMORY_ATTRIB_READ, &u2);
    g_idx[0] = 0; g_idx[1] = 1; g_idx[2] = 2; g_idx[3] = 2; g_idx[4] = 3; g_idx[5] = 0;
    g_verts[0].x = -0.5f; g_verts[0].y = 0.5f;  g_verts[0].u = 0.f; g_verts[0].v = 0.f;
    g_verts[1].x = 0.5f;  g_verts[1].y = 0.5f;  g_verts[1].u = 1.f; g_verts[1].v = 0.f;
    g_verts[2].x = 0.5f;  g_verts[2].y = -0.5f; g_verts[2].u = 1.f; g_verts[2].v = 1.f;
    g_verts[3].x = -0.5f; g_verts[3].y = -0.5f; g_verts[3].u = 0.f; g_verts[3].v = 1.f;

    static unsigned char white[16] = { 255,255,255,255, 255,255,255,255, 255,255,255,255, 255,255,255,255 };
    void *mem = G->allocGraphicsMem(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 16, 4, SCE_GXM_MEMORY_ATTRIB_READ, &u3);
    memcpy(mem, white, 16);
    sceGxmTextureInitLinear(&g_white, mem, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 2, 2, 0);

    SceGxmContext *ctx = G->getGxmContext();
    for (int f = 0; f < 30; ++f) {
        G->startScene();
        G->clearScreen(0xFF202020u);
        G->patcherSetVertexProgram(g_vp);
        G->patcherSetFragmentProgram(g_fp);
        G->patcherSetVertexStream(0, g_verts);
        void *fbuf = NULL;
        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fbuf);
        float tint[4] = { 1.f, 0.3f, 0.3f, 1.f };
        sceGxmSetUniformDataF(fbuf, g_tint, 0, 4, tint);
        sceGxmSetFragmentTexture(ctx, 0, &g_white);
        G->draw(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_idx, 6);
        G->endScene();
        if ((f % 120) == 0) rlogf("frame %d\n", f);
        sceKernelDelayThread(16000);
    }
    rlog("sample pass done\n");
    SceGxmVertexProgram *vp3 = NULL;
    SceGxmFragmentProgram *fp3 = NULL;
    const SceGxmProgramParameter *tint3 = NULL;

    /* ---- phase 3: vitashark runtime-compiled GLSL in the SAME sample GXM pipeline ---- */
    {
        rlog("phase3: vitashark runtime shader compile test\n");
        shark_set_allocators(malloc, free);
        int sok = shark_init(0);
        rlogf("shark_init=%d\n", sok);
        const char *vsrc = "void main(float2 a_position : POSITION, float2 a_uv : TEXCOORD0, out float4 position : POSITION, out float2 v_uv : TEXCOORD0) { position = float4(a_position, 0.0, 1.0); v_uv = a_uv; }";
        const char *fsrc = "uniform float4 u_tint; float4 main(float2 v_uv : TEXCOORD0) : COLOR { return u_tint; }";
        unsigned int vsz = (unsigned int) strlen(vsrc), fsz2 = (unsigned int) strlen(fsrc);
        SceGxmProgram *vs3 = shark_compile_shader_extended(vsrc, &vsz, 0, 3, 1, 1, 1);
        SceGxmProgram *fs3 = shark_compile_shader_extended(fsrc, &fsz2, 1, 3, 1, 1, 1);
        rlogf("shark vs=%p fs=%p\n", vs3, fs3);
        if (vs3 && fs3) {
            SceGxmShaderPatcherId vid3 = G->patcherRegisterProgram(vs3);
            SceGxmShaderPatcherId fid3 = G->patcherRegisterProgram(fs3);
            G->patcherSetProgramCreationParams(GXM_BASIC_INDEX_16BIT);
            SceGxmVertexAttribute at3[2]; memset(at3, 0, sizeof(at3));
            at3[0].streamIndex = 0; at3[0].offset = 0; at3[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32; at3[0].componentCount = 2;
            at3[1].streamIndex = 0; at3[1].offset = 8; at3[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32; at3[1].componentCount = 2;
            vp3 = G->patcherCreateVertexProgram(vid3, at3, 2, "a_position", "a_uv");
            fp3 = G->patcherCreateFragmentProgramBlend(fid3, vid3, &bi);
            tint3 = sceGxmProgramFindParameterByName(fs3, "u_tint");
            rlogf("vp3=%p fp3=%p tint3=%p\n", vp3, fp3, tint3);
            if (vp3 && fp3 && tint3) {
                for (int f = 0; f < 20; ++f) {
                    G->startScene();
                    G->clearScreen(0xFF202020u);
                    G->patcherSetVertexProgram(vp3);
                    G->patcherSetFragmentProgram(fp3);
                    G->patcherSetVertexStream(0, g_verts);
                    void *fb2 = NULL;
                    sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fb2);
                    float t3[4] = { 0.f, 0.2f, 1.f, 1.f };
                    sceGxmSetUniformDataF(fb2, tint3, 0, 4, t3);
                    G->draw(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_idx, 6);
                    G->endScene();
                    sceKernelDelayThread(16000);
                }

                /* ---- readback check + automated GXM state bisect ---- */
                sceGxmFinish(ctx);
                {
                    unsigned int fi = G->debugGetFrontIndex();
                    unsigned int *p = (unsigned int *) G->debugGetDisplayBuffer(fi);
                    int nz = 0;
                    for (int i = 0; i < 960 * 544; ++i) if (p[i] != 0xFF202020u) ++nz;
                    rlogf("readback front=%u ptr=%p nz=%d px=%08x\n", fi, p, nz, p[960 * 272 + 480]);
                }
                for (int t = 0; t < 8; ++t) {
                    for (int f = 0; f < 2; ++f) {
                        G->startScene();
                        G->clearScreen(0xFF202020u);
                        G->patcherSetVertexProgram(vp3);
                        G->patcherSetFragmentProgram(fp3);
                        G->patcherSetVertexStream(0, g_verts);
                        void *fb3 = NULL;
                        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fb3);
                        float t4[4] = { 0.f, 0.2f, 1.f, 1.f };
                        sceGxmSetUniformDataF(fb3, tint3, 0, 4, t4);
                        switch (t) {
                        case 0: sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE); break;
                        case 1: sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS); sceGxmSetBackDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS); break;
                        case 2: sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED); sceGxmSetBackDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED); break;
                        case 3: sceGxmSetFrontDepthBias(ctx, 0, 0); sceGxmSetBackDepthBias(ctx, 0, 0); break;
                        case 4: sceGxmSetFrontPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL); sceGxmSetBackPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL); break;
                        case 5: sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
                                sceGxmSetBackStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF); break;
                        case 6: sceGxmSetViewport(ctx, 480.f, 480.f, 272.f, -272.f, 0.f, 1.f); break;
                        case 7: sceGxmSetFrontFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_ENABLED); sceGxmSetBackFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_ENABLED); break;
                        }
                        G->draw(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_idx, 6);
                        G->endScene();
                        sceKernelDelayThread(16000);
                    }
                    sceGxmFinish(ctx);
                    unsigned int fi2 = G->debugGetFrontIndex();
                    unsigned int *p2 = (unsigned int *) G->debugGetDisplayBuffer(fi2);
                    int nz2 = 0;
                    for (int i = 0; i < 960 * 544; ++i) if (p2[i] != 0xFF202020u) ++nz2;
                    rlogf("state test %d -> nz=%d\n", t, nz2);
                }
            }
        }
        rlog("phase3 done\n");
    }

    /* ---- phase 2: now try viteGL in the same, already-working process ---- */
    {
        rlog("calling gl_init (viteGL) after sample-GXM init...\n");
        gl_init();
        rlog("vitegl gl_init returned\n");

        /* phase8: manual sample-style draw immediately after gl_init */
        {
            rlog("phase8: manual draw right after gl_init\n");
            sceGxmEndScene(gxm_context, NULL, NULL);
            int br8 = sceGxmBeginScene(gxm_context, 0, gxm_render_target, NULL, NULL,
                                       gxm_sync_objects[gxm_back_buffer_index],
                                       &gxm_color_surfaces[gxm_back_buffer_index],
                                       &gxm_depth_stencil_surface);
            rlogf("p8 begin=%d idx=%d\n", br8, (int) gxm_back_buffer_index);
            sceGxmSetVertexProgram(gxm_context, vp3);
            sceGxmSetFragmentProgram(gxm_context, fp3);
            sceGxmSetVertexStream(gxm_context, 0, g_verts);
            void *fb8 = NULL;
            sceGxmReserveFragmentDefaultUniformBuffer(gxm_context, &fb8);
            float t8[4] = { 0.f, 0.2f, 1.f, 1.f };
            sceGxmSetUniformDataF(fb8, tint3, 0, 4, t8);
            sceGxmDraw(gxm_context, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_idx, 6);
            sceGxmEndScene(gxm_context, NULL, NULL);
            sceGxmFinish(gxm_context);
            unsigned int *pp8 = (unsigned int *) gxm_color_surfaces_addr[gxm_back_buffer_index];
            int nz8 = 0;
            for (int i = 0; i < 960 * 544; ++i) if (pp8[i]) ++nz8;
            rlogf("p8 nz=%d\n", nz8);
        }

        for (int f = 0; f < 60; ++f) {
            glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
            glClear(0x4000);   /* GL_COLOR_BUFFER_BIT */
            if (f < 8) {
                sceGxmFinish(gxm_context);
                unsigned int *pp0 = (unsigned int *) gxm_color_surfaces_addr[gxm_back_buffer_index];
                int nz0 = 0;
                for (int i = 0; i < 960 * 544; ++i) if (pp0[i]) ++nz0;
                rlogf("loop f=%d pre-swap nz=%d\n", f, nz0);
            }
            if (f == 30) {
                sceGxmFinish(gxm_context);
                for (int b = 0; b < 3; ++b) {
                    unsigned int *pp = (unsigned int *) gxm_color_surfaces_addr[b];
                    int nz = 0;
                    for (int i = 0; i < 960 * 544; ++i) if (pp[i]) ++nz;
                    rlogf("preswap buf %d nz=%d\n", b, nz);
                }
            }
            unsigned int bpre = gxm_back_buffer_index;
            gl_swap();
            sceGxmPadHeartbeat(&gxm_color_surfaces[bpre], gxm_sync_objects[bpre]);
            if ((f % 30) == 0) rlogf("vgl frame %d\n", f);
            if (f == 30) {
                sceGxmFinish(gxm_context);
                for (int b = 0; b < 3; ++b) {
                    unsigned int *pp = (unsigned int *) gxm_color_surfaces_addr[b];
                    int nz = 0; unsigned int first = 0;
                    int lim = 960 * 544;
                    if (lim > 400000) lim = 400000;
                    for (int i = 0; i < lim; ++i) { if (pp[i]) { nz++; if (!first) first = pp[i]; } }
                    rlogf("buf %d ptr=%p nz=%d first=%08x\n", b, pp, nz, first);
                }
            }
            sceKernelDelayThread(16000);
        }
        rlogf("vgl scene calls=%u begins=%u\n", g_scene_calls, g_scene_begins);
        rlog("vitegl phase done\n");

        /* ---- phase 4: viteGL's own context/scene/surface, but OUR proven programs + buffers ---- */
        {
            rlog("phase4 start\n");
            sceGxmEndScene(gxm_context, NULL, NULL);
            int br = sceGxmBeginScene(gxm_context, 0, gxm_render_target, NULL, NULL,
                                      gxm_sync_objects[gxm_back_buffer_index],
                                      &gxm_color_surfaces[gxm_back_buffer_index],
                                      &gxm_depth_stencil_surface);
            rlogf("p4 begin=%d idx=%d\n", br, (int) gxm_back_buffer_index);
            sceGxmSetVertexProgram(gxm_context, vp3);
            sceGxmSetFragmentProgram(gxm_context, fp3);
            sceGxmSetVertexStream(gxm_context, 0, g_verts);
            void *fb4 = NULL;
            sceGxmReserveFragmentDefaultUniformBuffer(gxm_context, &fb4);
            float t5[4] = { 0.f, 0.2f, 1.f, 1.f };
            sceGxmSetUniformDataF(fb4, tint3, 0, 4, t5);
            sceGxmDraw(gxm_context, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_idx, 6);
            sceGxmEndScene(gxm_context, NULL, NULL);
            sceGxmFinish(gxm_context);
            unsigned int *pp = (unsigned int *) gxm_color_surfaces_addr[gxm_back_buffer_index];
            int nz4 = 0;
            for (int i = 0; i < 960 * 544; ++i) if (pp[i]) ++nz4;
            rlogf("phase4 nz=%d\n", nz4);
        }
        rlog("phase4 done\n");

        /* ---- phase 5: same scene, but viteGL's OWN clear_v2 programs + quad ---- */
        {
            rlog("phase5 start\n");
            if (clear_v2_ready && clear_v2_prog && clear_fragment_program_patched) {
                auto run5 = [&](float depv) -> int {
                    sceGxmEndScene(gxm_context, NULL, NULL);
                    sceGxmBeginScene(gxm_context, 0, gxm_render_target, NULL, NULL,
                                     gxm_sync_objects[gxm_back_buffer_index],
                                     &gxm_color_surfaces[gxm_back_buffer_index],
                                     &gxm_depth_stencil_surface);
                    sceGxmSetVertexProgram(gxm_context, clear_v2_prog);
                    sceGxmSetFragmentProgram(gxm_context, clear_fragment_program_patched);
                    void *vb = NULL, *fb5 = NULL;
                    sceGxmReserveVertexDefaultUniformBuffer(gxm_context, &vb);
                    float posv[4] = { -1.f, 1.f, 1.f, -1.f };
                    float colv[4] = { 0.f, 1.f, 0.f, 1.f };
                    sceGxmSetUniformDataF(vb, clear_position, 0, 4, posv);
                    sceGxmSetUniformDataF(vb, clear_depth, 0, 1, &depv);
                    sceGxmReserveFragmentDefaultUniformBuffer(gxm_context, &fb5);
                    sceGxmSetUniformDataF(fb5, clear_color, 0, 4, colv);
                    sceGxmSetVertexStream(gxm_context, 0, clear_v2_quad);
                    sceGxmDraw(gxm_context, SCE_GXM_PRIMITIVE_TRIANGLE_FAN, SCE_GXM_INDEX_FORMAT_U16, depth_clear_indices, 4);
                    sceGxmEndScene(gxm_context, NULL, NULL);
                    sceGxmFinish(gxm_context);
                    unsigned int *pp = (unsigned int *) gxm_color_surfaces_addr[gxm_back_buffer_index];
                    int nz5 = 0;
                    for (int i = 0; i < 960 * 544; ++i) if (pp[i]) ++nz5;
                    return nz5;
                };
                int a = run5(1.0f);
                rlogf("phase5a (z=1.0) nz=%d\n", a);
                int b = run5(0.5f);
                rlogf("phase5b (z=0.5) nz=%d\n", b);
            } else {
                rlogf("phase5 skipped ready=%d vp=%p fp=%p\n", clear_v2_ready, clear_v2_prog, clear_fragment_program_patched);
            }
        }
        rlog("phase5 done\n");

        /* ---- phase 6: call glClear right after a successful manual scene ---- */
        {
            rlog("phase6: glClear after phase5\n");
            glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
            glClear(0x4000);
            sceGxmFinish(gxm_context);
            for (int b = 0; b < 3; ++b) {
                unsigned int *pp = (unsigned int *) gxm_color_surfaces_addr[b];
                int nz = 0;
                for (int i = 0; i < 960 * 544; ++i) if (pp[i]) ++nz;
                rlogf("p6 buf%d nz=%d\n", b, nz);
            }
            rlogf("p6 scene calls=%u begins=%u\n", g_scene_calls, g_scene_begins);
        }

        /* ---- phase 7: gl_swap then glClear (loop's order) ---- */
        {
            rlog("phase7: gl_swap then glClear\n");
            gl_swap();
            glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
            glClear(0x4000);
            sceGxmFinish(gxm_context);
            for (int b = 0; b < 3; ++b) {
                unsigned int *pp = (unsigned int *) gxm_color_surfaces_addr[b];
                int nz = 0;
                for (int i = 0; i < 960 * 544; ++i) if (pp[i]) ++nz;
                rlogf("p7 buf%d nz=%d\n", b, nz);
            }
            rlogf("p7 scene calls=%u begins=%u\n", g_scene_calls, g_scene_begins);
        }
    }
    rlog("rawtest done\n");
    return 0;
}
