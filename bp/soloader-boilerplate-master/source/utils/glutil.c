/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2021      Rinnegatamante
 * Copyright (C) 2022-2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include "utils/glutil.h"

#include "utils/utils.h"
#include "utils/dialog.h"
#include "utils/logger.h"

#include <stdio.h>
#include <malloc.h>
#include <string.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/io/stat.h>

void vglinit_log(const char *tag, int val);

// Helpers for our handling of shaders
GLboolean skip_next_compile = GL_FALSE;
GLboolean vgl_degraded = GL_FALSE;
char next_shader_fname[256];
void load_shader(GLuint shader, const char * string, size_t length);

void gl_preload() {
    /* viteGL needs the runtime shader compiler on real hardware, but emulators
       (Vita3K) provide their own.  Warn instead of aborting. */
    if (!file_exists("ur0:/data/libshacccg.suprx")
        && !file_exists("ur0:/data/external/libshacccg.suprx")) {
        extern void vglinit_log(const char *tag, int val);
        vglinit_log("libshacccg not found (emulator?)", 1);
    }
}



/* ------------------------------------------------------------------ */
/* Self test: draw a red full screen quad with our own shaders and a   */
/* generated texture.  If this shows up but the engine's content does  */
/* not, the problem lives in the engine's draw data, not in viteGL.    */
/* ------------------------------------------------------------------ */
void gl_debug_quad(void) {
    static int ready, failed;
    static unsigned prog, tex;

    if (failed)
        return;

    if (!ready) {
        const char *vs =
            "attribute vec2 a_pos;\n"
            "attribute vec2 a_uv;\n"
            "varying vec2 v_uv;\n"
            "void main() { v_uv = a_uv; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
        const char *fs =
            "varying vec2 v_uv;\n"
            "uniform sampler2D u_tex;\n"
            "void main() { gl_FragColor = texture2D(u_tex, v_uv); }\n";

        unsigned v = glCreateShader(GL_VERTEX_SHADER);
        glShaderSource(v, 1, &vs, NULL);
        glCompileShader(v);
        unsigned f = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(f, 1, &fs, NULL);
        glCompileShader(f);

        {
            extern void vglinit_log(const char *tag, int val);
            int ok_v = 0, ok_f = 0;
            glGetShaderiv(v, GL_COMPILE_STATUS, &ok_v);
            glGetShaderiv(f, GL_COMPILE_STATUS, &ok_f);
            vglinit_log("quaddbg vs compile", ok_v);
            vglinit_log("quaddbg fs compile", ok_f);
            vglinit_log("quaddbg err after compile", (int) glGetError());
        }

        prog = glCreateProgram();
        glAttachShader(prog, v);
        glAttachShader(prog, f);
        glBindAttribLocation(prog, 0, "a_pos");
        glBindAttribLocation(prog, 1, "a_uv");
        glLinkProgram(prog);

        {
            extern void vglinit_log(const char *tag, int val);
            int ok_l = 0;
            glGetProgramiv(prog, GL_LINK_STATUS, &ok_l);
            vglinit_log("quaddbg link", ok_l);
            vglinit_log("quaddbg err after link", (int) glGetError());
            if (!ok_l) {
                failed = 1;
                return;
            }
        }

        unsigned char px[4 * 4] = {
            255, 0, 0, 255,  255, 0, 0, 255,
            255, 0, 0, 255,  255, 0, 0, 255,
        };
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        ready = 1;
    }

    static const float verts[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f,
        -1.0f,  1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 0.0f,
    };

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glUseProgram(prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, 0, 16, verts);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, 0, 16, verts + 2);
    {
        extern void vglinit_log(const char *tag, int val);
        static unsigned dbgn;
        int e1 = (int) glGetError();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        int e2 = (int) glGetError();
        if (dbgn < 3) {
            ++dbgn;
            vglinit_log("quaddbg pre err", e1);
            vglinit_log("quaddbg post err", e2);
            vglinit_log("quaddbg viewport", 0);
        }
    }
}

void gl_init() {
    /* called both from main() and from our egl implementation; running
       vglInit twice re-creates the shader patcher and breaks program
       patching, so make it idempotent. */
    static int done;
    if (done) return;
    done = 1;
    /* configuration taken from a known working Android port on this firmware:
       several scenes per frame (engines that render to texture need it), a
       shader cache so recompiles are cheap, a generous internal pool and no
       MSAA. */
    /* vglSetupRenderTargetScenesNum(8, 8);  singleshot test: 1 scene per frame */
    sceIoMkdir(DATA_PATH "shader_cache", 0777);
    vglSetShaderCachePath(DATA_PATH "shader_cache");
    /* A/B test: the only configuration ever proven to put pixels on screen is
       viteGL's own vglInit(0) (the fatal dialog path uses exactly this). */
    /* PvZ2 Vita (the closest reference port: same GLSL shader path) enables
       postponed semantic binding; it defers attribute binding to patch time.
       We had disabled it while the GL entry points were still stubs. */
    /* buffer sizes taken from the PvZ2 Vita port (same vitaGL + GLSL path):
       the defaults are small enough that uniform/vertex data can be dropped
       silently, which shows up as a black screen. */
    vglUseCachedMem(GL_TRUE);   /* PvZ2 port does the same */
    vglSetVDMBufferSize(512 * 1024);
    vglSetVertexBufferSize(4 * 1024 * 1024);
    vglSetFragmentBufferSize(1024 * 1024);
    vglSetSemanticBindingMode(VGL_MODE_POSTPONED);
    vglInitWithCustomThreshold(0, 960, 544, 96 * 1024 * 1024, 0, 0, 0x8C6000, SCE_GXM_MULTISAMPLE_NONE);
    { extern uint32_t vsync_interval; vsync_interval = 1; } /* vsync A/B: strict 60Hz wait (was 0) */


    /* vitaGL starts with a zero sized viewport; the engine draws before it
       ever calls glViewport, so everything was clipped away. */
    vglinit_log("gl_init msaa", SCE_GXM_MULTISAMPLE_NONE);
    glViewport(0, 0, 960, 544);
    glScissor(0, 0, 960, 544);
    glDisable(GL_SCISSOR_TEST);
}

void gl_swap() {
    {
        extern int g_cfg_quad;
        if (g_cfg_quad)
            gl_debug_quad();
    }
    {
        /* debug: paint the frame through the real GL pipeline (our attribute
           based clear program) to prove shaders + draws actually rasterize */
        extern int g_cfg_clearmag;
        if (g_cfg_clearmag) {
            glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    }
    extern void sc_log_line(const char *msg);
    extern void vglinit_log(const char *tag, int val);
    static unsigned swcount;
    ++swcount;
    if ((swcount % 60) == 1)
        vglinit_log("swap log", (int) swcount);
    if (0) {
        extern void *sc_gxm_context(void);
        extern void vglinit_log(const char *tag, int val);
        sceGxmFinish((SceGxmContext *) sc_gxm_context());
        int frc = (int) sceGxmGetError();
        vglinit_log("gxmfinish rc", frc);
    }
    vglSwapBuffers(GL_FALSE);
}

void glShaderSource_soloader(GLuint shader, GLsizei count,
                             const GLchar **string, const GLint *_length) {
#ifdef DEBUG_OPENGL
    sceClibPrintf("[gl_dbg] glShaderSource<%p>(shader: %i, count: %i, string: %p, length: %p)\n", __builtin_return_address(0), shader, count, string, _length);
#endif
    if (!string) {
        l_error("<%p> Shader source string is NULL, count: %i",
                   __builtin_return_address(0), count);
        skip_next_compile = GL_TRUE;
        return;
    } else if (!*string) {
        l_error("<%p> Shader source *string is NULL, count: %i",
                   __builtin_return_address(0), count);
        skip_next_compile = GL_TRUE;
        return;
    }

    size_t total_length = 0;

    for (int i = 0; i < count; ++i) {
        if (!_length) {
            total_length += strlen(string[i]);
        } else {
            total_length += _length[i];
        }
    }

    char * str = malloc(total_length+1);
    size_t l = 0;

    for (int i = 0; i < count; ++i) {
        if (!_length) {
            memcpy(str + l, string[i], strlen(string[i]));
            l += strlen(string[i]);
        } else {
            memcpy(str + l, string[i], _length[i]);
            l += _length[i];
        }
    }
    str[total_length] = '\0';

    load_shader(shader, str, total_length);

    free(str);
}

void glCompileShader_soloader(GLuint shader) {
#ifdef DEBUG_OPENGL
    sceClibPrintf("[gl_dbg] glCompileShader<%p>(shader: %i)\n", __builtin_return_address(0), shader);
#endif

#ifndef USE_GXP_SHADERS
    if (!skip_next_compile) {
        glCompileShader(shader);
#ifdef DUMP_COMPILED_SHADERS
        void *bin = vglMalloc(32 * 1024);
        GLsizei len;
        vglGetShaderBinary(shader, 32 * 1024, &len, bin);
        file_save(next_shader_fname, bin, len);
        vglFree(bin);
#endif
    }
    skip_next_compile = GL_FALSE;
#endif
}

#if defined(USE_GLSL_SHADERS) && defined(DUMP_COMPILED_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    char* sha_name = str_sha1sum(string, length);

    char gxp_path[256];
    snprintf(gxp_path, sizeof(gxp_path), DATA_PATH"gxp/%s.gxp", sha_name);

    if (file_exists(gxp_path)) {
        uint8_t *buffer;
        size_t size;

        file_load(gxp_path, &buffer, &size);

        glShaderBinary(1, &shader, 0, buffer, (int32_t) size);

        free(buffer);
        skip_next_compile = GL_TRUE;
    } else {
        glShaderSource(shader, 1, &string, &length);
        strcpy(next_shader_fname, gxp_path);
    }

    free(sha_name);
}
#elif defined(USE_GLSL_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    glShaderSource(shader, 1, &string, &length);
}
#elif defined(USE_CG_SHADERS) && defined(DUMP_COMPILED_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    char* sha_name = str_sha1sum(string, length);

    char gxp_path[256];
    char cg_path[256];
    snprintf(gxp_path, sizeof(gxp_path), DATA_PATH"gxp/%s.gxp", sha_name);
    snprintf(cg_path, sizeof(cg_path), DATA_PATH"cg/%s.cg", sha_name);

    if (file_exists(gxp_path)) {
        uint8_t *buffer;
        size_t size;

        file_load(gxp_path, &buffer, &size);

        glShaderBinary(1, &shader, 0, buffer, (int32_t) size);

        free(buffer);
        skip_next_compile = GL_TRUE;
    } else if (file_exists(cg_path)) {
        char *buffer;
        size_t size;

        file_load(cg_path, (uint8_t **) &buffer, &size);

        glShaderSource(shader, 1, &string, &size);
        strcpy(next_shader_fname, gxp_path);

        free(buffer);
        skip_next_compile = GL_FALSE;
    } else {
        l_warn("Encountered an untranslated shader %s, saving GLSL "
               "and using a dummy shader.", sha_name);

        char glsl_path[256];
        snprintf(glsl_path, sizeof(glsl_path), DATA_PATH"glsl/%s.glsl", sha_name);
        file_mkpath(glsl_path, 0777);
        file_save(glsl_path, (const uint8_t *) string, length);

        if (strstr(string, "gl_FragColor")) {
            const char *dummy_shader = "float4 main() { return float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        } else {
            const char *dummy_shader = "void main(float4 out gl_Position : POSITION ) { gl_Position = float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        }

        skip_next_compile = GL_FALSE;
    }

    free(sha_name);
}
#elif defined(USE_CG_SHADERS) || defined(USE_GXP_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    char* sha_name = str_sha1sum(string, length);

    char path[256];
#ifdef USE_CG_SHADERS
    snprintf(path, sizeof(path), DATA_PATH"cg/%s.cg", sha_name);
#else
    snprintf(path, sizeof(path), DATA_PATH"gxp/%s.gxp", sha_name);
#endif

    if (file_exists(path)) {
#ifdef USE_CG_SHADERS
        char *buffer;
        size_t size;

        file_load(path, (uint8_t **) &buffer, &size);

        glShaderSource(shader, 1, &string, &size);

        free(buffer);
#else
        uint8_t *buffer;
        size_t size;

        file_load(path, &buffer, &size);

        glShaderBinary(1, &shader, 0, buffer, (int32_t) size);

        free(buffer);
#endif
    } else {
        l_warn("Encountered an untranslated shader %s, saving GLSL "
               "and using a dummy shader.", sha_name);

        char glsl_path[256];
        snprintf(glsl_path, sizeof(glsl_path), DATA_PATH"glsl/%s.glsl", sha_name);
        file_mkpath(glsl_path, 0777);
        file_save(glsl_path, (const uint8_t *) string, length);

        if (strstr(string, "gl_FragColor")) {
            const char *dummy_shader = "float4 main() { return float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        } else {
            const char *dummy_shader = "void main(float4 out gl_Position : POSITION ) { gl_Position = float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        }
    }

    free(sha_name);
}
#else
#error "Define one of (USE_GLSL_SHADERS, USE_CG_SHADERS, USE_GXP_SHADERS)"
#endif
