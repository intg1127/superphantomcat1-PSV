/*
 * kubridge_fallback.c -- user-mode replacements for the kubridge calls we use.
 *
 * The loader only needs kubridge to (a) allocate memblocks, (b) change page
 * protection of one trampoline page, (c) copy bytes into code and (d) flush the
 * caches.  All of that has user-mode equivalents, which makes the same binary
 * run under Vita3K (the emulator cannot provide kernel imports).
 */

#include <string.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/types.h>

#include <kubridge.h>

SceUID kuKernelAllocMemBlock(const char *name, SceKernelMemBlockType type, SceSize size,
                             SceKernelAllocMemBlockKernelOpt *opt) {
    return sceKernelAllocMemBlock(name, type, size, (SceKernelAllocMemBlockOpt *) opt);
}

void kuKernelFlushCaches(const void *ptr, SceSize len) {
    __builtin___clear_cache((char *) ptr, (char *) ptr + len);
}

int kuKernelCpuUnrestrictedMemcpy(void *dst, const void *src, SceSize len) {
    memcpy(dst, src, len);
    return 0;
}

int kuKernelMemProtect(void *addr, SceSize len, int prot) {
    (void) addr;
    (void) len;
    (void) prot;
    return 0;   /* nothing to do in user mode */
}
