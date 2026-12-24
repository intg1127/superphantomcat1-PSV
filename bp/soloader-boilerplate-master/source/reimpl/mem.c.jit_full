/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2022      Rinnegatamante
 * Copyright (C) 2022-2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include "reimpl/mem.h"
#include "utils/logger.h"

#include <string.h>
#include <malloc.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include "kubridge.h"

void *sceClibMemclr(void *dst, size_t len) {
    return sceClibMemset(dst, 0, len);
}

/*
 * mmap()/munmap() for SpiderMonkey.
 *
 * The GC asks for 1 MiB chunks that are *1 MiB aligned* (mozilla's
 * MapAlignedPages), and when the returned address is not aligned it unmaps
 * the misaligned head/tail -- passing an interior pointer back to munmap().
 * A plain malloc() here made that path free() an interior pointer and corrupt
 * the newlib heap (crash in _free_r, seen in psp2core-1795502232).
 *
 * So: hand out memalign()ed memory (1 MiB aligned for chunk-sized requests),
 * remember every mapping we hand out, and only free() pointers we know about.
 */
#define VITA_MAP_SLOTS 128

static void *map_slots[VITA_MAP_SLOTS];

static void map_remember(void *p) {
    for (int i = 0; i < VITA_MAP_SLOTS; ++i) {
        if (map_slots[i] == NULL) { map_slots[i] = p; return; }
    }
    l_error("mmap: registry full, %p will leak", p);
}

static int map_forget(void *p) {
    for (int i = 0; i < VITA_MAP_SLOTS; ++i) {
        if (map_slots[i] == p) { map_slots[i] = NULL; return 1; }
    }
    return 0;
}

#define VITA_EXEC_SLOTS 64
static struct { void *base; size_t len; int uid; } exec_slots[VITA_EXEC_SLOTS];
int munmap(void *addr, size_t length);

static int exec_remember(void *base, size_t len, int uid) {
    for (int i = 0; i < VITA_EXEC_SLOTS; ++i) {
        if (!exec_slots[i].base) { exec_slots[i].base = base; exec_slots[i].len = len; exec_slots[i].uid = uid; return 1; }
    }
    return 0;
}

/* executable memory for the SpiderMonkey JIT: the kernel refuses RWX memblock types,
   so take a USER_RX block and lift the write protection with kuKernelMemProtect. */
static void *mmap_exec(size_t len) {
    SceKernelAllocMemBlockKernelOpt opt;
    memset(&opt, 0, sizeof(opt));
    opt.size = sizeof(opt);
    SceUID uid = kuKernelAllocMemBlock("jsjit", (SceKernelMemBlockType) 0x0C20D050, (SceSize) len, &opt);
    if (uid < 0) { l_warn("mmap_exec: alloc failed %d", uid); return MAP_FAILED; }
    void *base = NULL;
    sceKernelGetMemBlockBase(uid, &base);
    if (!base) { sceKernelFreeMemBlock(uid); return MAP_FAILED; }
    /* kubridge protection bits: READ=0x40 WRITE=0x20 EXEC=0x10 (not Linux 1/2/4!).
       Passing 7 fails with 0x80020005 INVALID_ARGUMENT. */
    int rc = kuKernelMemProtect(base, (SceSize) len, 0x70);
    if (rc < 0) { l_warn("mmap_exec: MemProtect failed %d", rc); sceKernelFreeMemBlock(uid); return MAP_FAILED; }
    if (!exec_remember(base, len, uid)) l_error("mmap_exec: registry full");
    return base;
}

int jit_exec_selftest(void) {
    void *p = mmap(NULL, 4096, 7, 0x22, -1, 0);
    if (p == MAP_FAILED) { l_warn("jit selftest: mmap FAILED"); return -1; }
    unsigned code[2] = { 0xE3A0002Au, 0xE12FFF1Eu };
    kuKernelCpuUnrestrictedMemcpy(p, code, 8);
    kuKernelFlushCaches(p, 8);
    int r = ((int (*)(void)) p)();
    l_warn("jit selftest rc=%d (want 42)", r);
    munmap(p, 4096);
    return r;
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offs) {
    (void) addr; (void) prot; (void) flags; (void) fd; (void) offs;

    if (length == 0)
        return MAP_FAILED;

    size_t len = (length + 0xFFFu) & ~(size_t)0xFFFu;
    if (prot & 4) return mmap_exec(len);
    size_t align = (len >= 0x100000u) ? 0x100000u : 0x1000u;

    void *ret = memalign(align, len);
    if (!ret) {
        l_warn("mmap(%u) failed", (unsigned) length);
        return MAP_FAILED;
    }
    memset(ret, 0, len);
    map_remember(ret);
    l_debug("mmap(%u) -> %p", (unsigned) length, ret);
    return ret;
}

int munmap(void *addr, size_t length) {
    (void) length;
    if (!addr)
        return 0;
    for (int i = 0; i < VITA_EXEC_SLOTS; ++i) {
        if (exec_slots[i].base == addr) {
            sceKernelFreeMemBlock(exec_slots[i].uid);
            exec_slots[i].base = NULL;
            return 0;
        }
    }
    if (map_forget(addr)) {
        free(addr);
        return 0;
    }
    /* Interior/unknown range (mozilla unmaps misaligned head/tail ranges) --
       not a real allocation of ours, nothing to release. */
    l_debug("munmap(%p): not a mapping we own, ignored", addr);
    return 0;
}
