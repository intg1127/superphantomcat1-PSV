/*
 * missing_imports.c -- imports of libcocos2djs.so that neither vitasdk's
 * newlib nor the soloader boilerplate provides.
 *
 * These used to be resolved to so_util's plt0_stub, which logs and calls
 * sceClibAbort().  That is exactly what the psp2core-1795502474 crash was:
 * the GC called madvise() right after its first 1 MiB chunk was mapped.
 *
 * Nothing here has to be fast; it only has to behave sanely so the engine
 * keeps running.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include <psp2/kernel/clib.h>

#include "reimpl/missing_imports.h"
#include "utils/logger.h"

/* ---------------- memory hints ---------------- */

int madvise_soloader(void *addr, size_t len, int advice) {
    (void) addr; (void) len; (void) advice;
    return 0; /* MADV_DONTNEED etc. are only hints */
}

int mprotect_soloader(void *addr, size_t len, int prot) {
    (void) addr; (void) len; (void) prot;
    return 0;
}

/* ---------------- process / signal ---------------- */

unsigned int alarm_soloader(unsigned int seconds) { (void) seconds; return 0; }
int kill_soloader(int pid, int sig) { (void) pid; (void) sig; return -1; }
int pause_soloader(void) { return -1; }
int setgid_soloader(int gid) { (void) gid; return 0; }
int setuid_soloader(int uid) { (void) uid; return 0; }
int setsid_soloader(void) { return 1; }
int umask_soloader(int mask) { (void) mask; return 0; }

void syslog_soloader(int pri, const char *fmt, ...) {
    (void) pri; (void) fmt;
}

int sigprocmask_soloader(int how, const void *set, void *oldset) {
    (void) how; (void) set; (void) oldset;
    return 0;
}

int execvp_soloader(const char *file, char *const argv[]) {
    (void) file; (void) argv;
    return -1;
}

int getdtablesize_soloader(void) { return 1024; }
int getppid_soloader(void) { return 1; }

int getrusage_soloader(int who, void *usage) {
    (void) who;
    if (usage)
        memset(usage, 0, 72); /* bionic struct rusage is 72 bytes */
    return 0;
}

int getnameinfo_soloader(const void *sa, int salen, char *host, int hostlen,
                         char *serv, int servlen, int flags) {
    (void) sa; (void) salen; (void) host; (void) hostlen;
    (void) serv; (void) servlen; (void) flags;
    return -1;
}

/* ---------------- io ---------------- */

struct iovec_dummy {
    void *base;
    size_t len;
};

int writev_soloader(int fd, const struct iovec_dummy *iov, int iovcnt) {
    int total = 0;
    if (!iov || iovcnt <= 0)
        return -1;
    for (int i = 0; i < iovcnt; ++i) {
        int n = (int) write(fd, iov[i].base, iov[i].len);
        if (n < 0)
            return total ? total : -1;
        total += n;
    }
    return total;
}

int getc_unlocked_soloader(FILE *f) {
    return f ? getc(f) : -1;
}

void bzero_soloader(void *p, size_t n) {
    if (p)
        memset(p, 0, n);
}

/* ---------------- libm pieces vitasdk's newlib lacks ---------------- */

double hypot_soloader(double x, double y) {
    double ax = x < 0 ? -x : x;
    double ay = y < 0 ? -y : y;
    if (ax < ay) { double t = ax; ax = ay; ay = t; }
    if (ax == 0.0)
        return 0.0;
    double r = ay / ax;
    return ax * sqrt(1.0 + r * r);
}

double cbrt_soloader(double x) {
    if (x == 0.0)
        return 0.0;
    double r = pow(x < 0 ? -x : x, 1.0 / 3.0);
    return x < 0 ? -r : r;
}

double log1p_soloader(double x) { return log(1.0 + x); }
double expm1_soloader(double x) { return exp(x) - 1.0; }

double acosh_soloader(double x) {
    return log(x + sqrt(x * x - 1.0));
}

double asinh_soloader(double x) {
    double ax = x < 0 ? -x : x;
    double r = log(ax + sqrt(ax * ax + 1.0));
    return x < 0 ? -r : r;
}

double atanh_soloader(double x) {
    return 0.5 * log((1.0 + x) / (1.0 - x));
}

/* bionic's FP_* result codes */
#define FP_NAN_BIONIC       1
#define FP_INFINITE_BIONIC  2
#define FP_ZERO_BIONIC      3
#define FP_SUBNORMAL_BIONIC 4
#define FP_NORMAL_BIONIC    5

int fpclassifyf_soloader(float x) {
    union { float f; uint32_t u; } v;
    v.f = x;
    uint32_t exp = (v.u >> 23) & 0xFFu;
    uint32_t man = v.u & 0x7FFFFFu;
    if (exp == 0xFFu)
        return man ? FP_NAN_BIONIC : FP_INFINITE_BIONIC;
    if (exp == 0)
        return man ? FP_SUBNORMAL_BIONIC : FP_ZERO_BIONIC;
    return FP_NORMAL_BIONIC;
}

int isnormalf_soloader(float x) {
    union { float f; uint32_t u; } v;
    v.f = x;
    uint32_t exp = (v.u >> 23) & 0xFFu;
    return (exp != 0) && (exp != 0xFFu);
}

/* ---------------- misc ---------------- */

/* SL_IID_NULL is used as a sentinel interface id; give it a unique address. */
int sl_iid_null_dummy;

void glGetUniformfv_stub(unsigned int program, int location, float *params) {
    (void) program; (void) location; (void) params;
}

/* ------------------------------------------------------------------ */
/* draw-call counters (diagnostics for "black screen at 59 fps")        */
/* ------------------------------------------------------------------ */
static unsigned g_draws;
static unsigned g_draw_verts;

void glDrawArrays(unsigned mode, int first, int count);
void glDrawElements(unsigned mode, int count, unsigned type, const void *indices);

void wrap_glDrawArrays(unsigned mode, int first, int count) {
    ++g_draws;
    if (count > 0) g_draw_verts += (unsigned) count;
    glDrawArrays(mode, first, count);
}

void wrap_glDrawElements(unsigned mode, int count, unsigned type, const void *indices) {
    ++g_draws;
    if (count > 0) g_draw_verts += (unsigned) count;
    glDrawElements(mode, count, type, indices);
}

unsigned dsh_draw_count(void) { return g_draws; }
unsigned dsh_draw_verts(void) { return g_draw_verts; }

/* ------------------------------------------------------------------ */
/* network probes (the game may block on a startup HTTP request)        */
/* ------------------------------------------------------------------ */
#include <sys/socket.h>
#include <netdb.h>

int net_socket(int domain, int type, int protocol) {
    l_warn("NET: socket(%d,%d,%d)", domain, type, protocol);
    return -1;
}

int net_connect(int fd, const struct sockaddr *addr, socklen_t len) {
    l_warn("NET: connect(fd=%d)", fd);
    return -1;
}

int net_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                    struct addrinfo **res) {
    l_warn("NET: getaddrinfo(%s)", node ? node : "?");
    return -1;
}

struct hostent *net_gethostbyname(const char *name) {
    l_warn("NET: gethostbyname(%s)", name ? name : "?");
    return 0;
}
