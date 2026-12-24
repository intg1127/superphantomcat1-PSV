/*
 * missing_imports.h -- see missing_imports.c
 */

#ifndef SOLOADER_MISSING_IMPORTS_H
#define SOLOADER_MISSING_IMPORTS_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

int madvise_soloader(void *addr, size_t len, int advice);
int mprotect_soloader(void *addr, size_t len, int prot);

unsigned int alarm_soloader(unsigned int seconds);
int kill_soloader(int pid, int sig);
int pause_soloader(void);
int setgid_soloader(int gid);
int setuid_soloader(int uid);
int setsid_soloader(void);
int umask_soloader(int mask);
void syslog_soloader(int pri, const char *fmt, ...);
int sigprocmask_soloader(int how, const void *set, void *oldset);
int execvp_soloader(const char *file, char *const argv[]);
int getdtablesize_soloader(void);
int getppid_soloader(void);
int getrusage_soloader(int who, void *usage);
int getnameinfo_soloader(const void *sa, int salen, char *host, int hostlen,
                         char *serv, int servlen, int flags);

struct iovec_dummy;
int writev_soloader(int fd, const struct iovec_dummy *iov, int iovcnt);
int getc_unlocked_soloader(FILE *f);
void bzero_soloader(void *p, size_t n);

double hypot_soloader(double x, double y);
double cbrt_soloader(double x);
double log1p_soloader(double x);
double expm1_soloader(double x);
double acosh_soloader(double x);
double asinh_soloader(double x);
double atanh_soloader(double x);
int fpclassifyf_soloader(float x);
int isnormalf_soloader(float x);

extern int sl_iid_null_dummy;
void glGetUniformfv_stub(unsigned int program, int location, float *params);


void wrap_glDrawArrays(unsigned mode, int first, int count);
void wrap_glDrawElements(unsigned mode, int count, unsigned type, const void *indices);

void trace_glClear(unsigned int mask);
void trace_glUseProgram(unsigned int program);
void trace_glBindTexture(unsigned int target, unsigned int texture);
void trace_glVertexAttribPointer(unsigned int index, int size, unsigned int type,
                                 unsigned char normalized, int stride, const void *pointer);

/* network probes (log then call the real function) */
#include <sys/socket.h>
#include <netdb.h>

int net_socket(int domain, int type, int protocol);
int net_connect(int fd, const struct sockaddr *addr, socklen_t len);
int net_getaddrinfo(const char *node, const char *service,
                    const struct addrinfo *hints, struct addrinfo **res);
struct hostent *net_gethostbyname(const char *name);

#ifdef __cplusplus
};
#endif

#endif // SOLOADER_MISSING_IMPORTS_H
