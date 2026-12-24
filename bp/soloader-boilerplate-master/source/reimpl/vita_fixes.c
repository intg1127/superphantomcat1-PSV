/*
 * vita_fixes.c -- replacements for imports that vitasdk only provides as
 * no-op stubs, but which the bundled SpiderMonkey depends on.
 *
 * Why this file exists:
 *   vitasdk's libc ships `pthread_key_create` (and friends) as `bx lr`
 *   stubs, i.e. they return whatever happens to be in r0.  SpiderMonkey's
 *   JS_Init() does:
 *
 *       if (pthread_key_create(&tls_key, nullptr) != 0) return false;
 *
 *   so the garbage return value made JS_Init() fail, ScriptingCore::
 *   createGlobalContext() bailed out early (leaving _cx == NULL) and the
 *   next ScriptingCore::runScript() crashed inside JSAutoCompartment(NULL).
 *
 *   A working pthread-key implementation therefore unblocks the whole JS
 *   engine.  Keys are kept per-thread (keyed by sceKernelGetThreadId) so
 *   that SM's per-thread data behaves correctly even if the game spawns a
 *   secondary thread later on.
 *
 * Also here:
 *   - sysconf(): bionic's _SC_PAGESIZE (39).  SM calls
 *     sysconf(_SC_PAGESIZE) from its GC/allocator code; the generic
 *     ret0 stub made it 0, which would divide by zero deeper down.
 *   - pthread_getattr_np() / pthread_attr_getstack(): used by
 *     js::GetNativeStackBase() to size the JS recursion guard.
 */

#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>

#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/clib.h>

#include "reimpl/pthr.h"
#include "reimpl/vita_fixes.h"
#include "utils/logger.h"

/* ------------------------------------------------------------------ */
/* pthread TLS keys                                                   */
/* ------------------------------------------------------------------ */

#define TLS_MAX_KEYS   64
#define TLS_MAX_SLOTS  16

static int    tls_next_key;
static void  *tls_values[TLS_MAX_SLOTS][TLS_MAX_KEYS];
static SceUID tls_owner[TLS_MAX_SLOTS];

static int tls_slot(void) {
    SceUID tid = sceKernelGetThreadId();
    unsigned base = ((unsigned) tid) & (TLS_MAX_SLOTS - 1);

    for (int i = 0; i < TLS_MAX_SLOTS; ++i) {
        unsigned s = (base + i) & (TLS_MAX_SLOTS - 1);
        if (tls_owner[s] == tid)
            return (int) s;
    }
    for (int i = 0; i < TLS_MAX_SLOTS; ++i) {
        unsigned s = (base + i) & (TLS_MAX_SLOTS - 1);
        if (tls_owner[s] == 0 && __sync_bool_compare_and_swap(&tls_owner[s], 0, tid))
            return (int) s;
    }
    /* Out of slots: share the hashed slot rather than fail. */
    return (int) base;
}

int pthread_key_create_soloader(int *key, void (*destructor)(void *)) {
    (void) destructor;
    if (!key)
        return EINVAL;
    if (tls_next_key >= TLS_MAX_KEYS)
        return EAGAIN;
    *key = __sync_fetch_and_add(&tls_next_key, 1);
    return 0;
}

int pthread_key_delete_soloader(int key) {
    if (key < 0 || key >= TLS_MAX_KEYS)
        return EINVAL;
    for (int s = 0; s < TLS_MAX_SLOTS; ++s)
        tls_values[s][key] = NULL;
    return 0;
}

void *pthread_getspecific_soloader(int key) {
    if (key < 0 || key >= TLS_MAX_KEYS)
        return NULL;
    return tls_values[tls_slot()][key];
}

int pthread_setspecific_soloader(int key, const void *value) {
    if (key < 0 || key >= TLS_MAX_KEYS)
        return EINVAL;
    tls_values[tls_slot()][key] = (void *) value;
    return 0;
}

/* ------------------------------------------------------------------ */
/* stack attributes (js::GetNativeStackBase)                          */
/* ------------------------------------------------------------------ */

int pthread_getattr_np_soloader(pthread_t thread, pthread_attr_t_bionic *attr) {
    (void) thread;
    if (!attr)
        return EINVAL;
    return pthread_attr_init_soloader(attr);
}

int pthread_attr_getstack_soloader(pthread_attr_t_bionic *attr, void **stackaddr,
                                   size_t *stacksize) {
    (void) attr;
    /* js::GetNativeStackBase() uses stackaddr+stacksize as the absolute top
       (nativeStackBase) of the stack: the GC's conservative stack scan walks
       up to it and the JS recursion limit is derived from it.  The old fake
       [sp .. sp+8K] value was 7KB ABOVE the real stack top -> the scan read
       past the stack end (Data abort at the stack top page, crashed in
       JS::UnmarkGrayGCThingRecursively).  Ask the kernel for the real bounds. */
    SceKernelThreadInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0 &&
        info.stack && info.stackSize > 0) {
        uintptr_t cur = (uintptr_t) &info;
        uintptr_t a = (uintptr_t) info.stack;
        uintptr_t n = (uintptr_t) info.stackSize;
        /* some SCE versions report the low address, some the initial SP (high) */
        uintptr_t low = (a > cur) ? (a - n) : a;
        if (stackaddr) *stackaddr = (void *) low;
        if (stacksize) *stacksize = n;
        return 0;
    }
    volatile char here = 0;
    uintptr_t sp = (uintptr_t) &here;
    if (stackaddr)
        *stackaddr = (void *) sp;
    if (stacksize)
        *stacksize = 8192;
    return 0;
}

/* ------------------------------------------------------------------ */
/* sysconf                                                            */
/* ------------------------------------------------------------------ */

#define VITA_PAGE_SIZE 4096

long sysconf_soloader(int name) {
    switch (name) {
        case 39: /* _SC_PAGESIZE / _SC_PAGE_SIZE (bionic) */
            return VITA_PAGE_SIZE;
        case 83: /* _SC_NPROCESSORS_CONF */
        case 84: /* _SC_NPROCESSORS_ONLN */
            return 4;
        case 0:  /* _SC_ARG_MAX */
            return 32768;
        default:
            return -1;
    }
}

/* ------------------------------------------------------------------ */
/* misc                                                               */
/* ------------------------------------------------------------------ */

int gettid_soloader(void) {
    return (int) sceKernelGetThreadId();
}

/* ------------------------------------------------------------------ */
/* pthread mutex / cond                                               */
/* ------------------------------------------------------------------ */
/*
 * vitasdk's newlib ships pthread_mutex_* / pthread_cond_* as `bx lr` stubs,
 * so the boilerplate's wrappers always reported "initialization failed" --
 * and SpiderMonkey takes a mutex for every JS call, so that logged hundreds
 * of error lines per second and ground the game to a halt.
 *
 * The game is single-threaded (the .so never calls pthread_create), so these
 * are honest no-ops that report success.  Layout-agnostic on purpose: both
 * bionic and newlib mutexes are at least one word.
 */
int pthread_mutex_init_vita(void *mutex, const void *attr) {
    (void) attr;
    if (mutex) *(void **) mutex = (void *) 1;
    return 0;
}

int pthread_mutex_destroy_vita(void *mutex) {
    if (mutex) *(void **) mutex = NULL;
    return 0;
}

int pthread_mutex_lock_vita(void *mutex) {
    if (mutex) *(void **) mutex = (void *) 1;
    return 0;
}

int pthread_mutex_trylock_vita(void *mutex) {
    if (mutex) *(void **) mutex = (void *) 1;
    return 0;
}

int pthread_mutex_unlock_vita(void *mutex) {
    (void) mutex;
    return 0;
}

int pthread_mutexattr_init_vita(void *attr) { (void) attr; return 0; }
int pthread_mutexattr_settype_vita(void *attr, int type) { (void) attr; (void) type; return 0; }
int pthread_mutexattr_destroy_vita(void *attr) { (void) attr; return 0; }

int pthread_cond_init_vita(void *cond, const void *attr) {
    (void) attr;
    if (cond) *(void **) cond = (void *) 1;
    return 0;
}

int pthread_cond_destroy_vita(void *cond) {
    if (cond) *(void **) cond = NULL;
    return 0;
}

int pthread_cond_signal_vita(void *cond) { (void) cond; return 0; }
int pthread_cond_broadcast_vita(void *cond) { (void) cond; return 0; }
int pthread_cond_wait_vita(void *cond, void *mutex) { (void) cond; (void) mutex; return 0; }
int pthread_cond_timedwait_vita(void *cond, void *mutex, const void *abstime) {
    (void) cond; (void) mutex; (void) abstime;
    return 0;
}

int pthread_condattr_init_vita(void *attr) { (void) attr; return 0; }
int pthread_condattr_destroy_vita(void *attr) { (void) attr; return 0; }
