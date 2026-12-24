/*
 * catprobe -- smallest possible PS Vita homebrew that uses the patched
 * viteGL from supercat-vita, WITHOUT the soloader.
 *
 * Purpose: after the loader-based eboot failed to get a single pixel from
 * the GPU (even a full-screen glClear), this eboot isolates the problem:
 *   - no 38MB .so, no JNI, no loader, no hooks
 *   - just vglInit(0), glClear(magenta), vglSwapBuffers(GL_TRUE) in a loop
 *   - every 30 frames count non-black pixels in the 3 display surfaces
 *
 * Output: ux0:data/catprobe/log.txt
 */
#include <stdio.h>
#include <string.h>
#include <psp2/types.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vitaGL.h>
#include "vitashark.h"

static int g_fd = -1;
static char g_buf[320];

void vglinit_log(const char *tag, int val) {
    if (g_fd < 0)
        return;
    int n = snprintf(g_buf, sizeof(g_buf), "vgl: %s=%d\n", tag, val);
    if (n > 0)
        sceIoWrite(g_fd, g_buf, n);
}

/* globals that the patched viteGL objects reference */
int g_cfg_dump = 0;
int g_cfg_fill = 0;
int g_cfg_magic = 0;
int g_cfg_noblit = 0;

/* data symbol referenced by viteGL draw.c */
GLboolean vgl_degraded = GL_FALSE;

extern void *gxm_color_surfaces_addr[];

static void logline(const char *s) {
    if (g_fd >= 0)
        sceIoWrite(g_fd, s, (int) strlen(s));
}

int main(int argc, char *argv[]) {
    (void) argc; (void) argv;

    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/catprobe", 0777);
    g_fd = sceIoOpen("ux0:data/catprobe/log.txt",
                     SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    logline("=== catprobe start ===\n");
    vglinit_log("probe", 12345);

    /* the runtime shader compiler must be online before vglInit, otherwise
       the runtime-compiled clear/blit programs cannot be built */
    {
        extern GLboolean is_shark_online;
        int sk = shark_init(NULL);
        if (sk < 0) sk = shark_init("ur0:data/external/libshacccg.suprx");
        if (sk < 0) sk = shark_init("ur0:data/libshacccg.suprx");
        vglinit_log("shark_init", sk);
        if (sk >= 0) is_shark_online = GL_TRUE;
    }

    vglInit(0);
    logline("vglInit returned\n");
    {
        extern float *clear_v2_quad;
        extern unsigned short *depth_clear_indices;
        vglinit_log("quad ptr", (int)(uintptr_t) clear_v2_quad);
        vglinit_log("idx ptr", (int)(uintptr_t) depth_clear_indices);
    }

    glViewport(0, 0, 960, 544);
    glClearColor(1.0f, 0.0f, 1.0f, 1.0f);

    for (int i = 0; i < 900; ++i) {
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_TRUE);

        if ((i % 30) == 0) {
            unsigned nz[3] = {0, 0, 0};
            for (int k = 0; k < 3; ++k) {
                unsigned *p = (unsigned *) gxm_color_surfaces_addr[k];
                if (!p)
                    continue;
                for (int j = 0; j < 960 * 544; j += 7)
                    if (p[j] & 0x00FFFFFFu)
                        ++nz[k];
            }
            vglinit_log("frame", i);
            vglinit_log("px_nz0", (int) nz[0]);
            vglinit_log("px_nz1", (int) nz[1]);
            vglinit_log("px_nz2", (int) nz[2]);
        }

        sceKernelDelayThread(16000);
    }

    logline("=== catprobe done ===\n");
    sceKernelExitProcess(0);
    return 0;
}
