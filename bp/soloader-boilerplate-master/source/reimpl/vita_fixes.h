/*
 * vita_fixes.h -- replacements for imports that vitasdk only stubs out.
 */

#ifndef SOLOADER_VITA_FIXES_H
#define SOLOADER_VITA_FIXES_H

#ifdef __cplusplus
extern "C" {
#endif

/* SpiderMonkey distinguishes the main thread via gettid() == getpid(). */
int gettid_soloader(void);


/* thread primitives: no-ops that report success (see vita_fixes.c) */
int pthread_mutex_init_vita(void *mutex, const void *attr);
int pthread_mutex_destroy_vita(void *mutex);
int pthread_mutex_lock_vita(void *mutex);
int pthread_mutex_trylock_vita(void *mutex);
int pthread_mutex_unlock_vita(void *mutex);
int pthread_mutexattr_init_vita(void *attr);
int pthread_mutexattr_settype_vita(void *attr, int type);
int pthread_mutexattr_destroy_vita(void *attr);
int pthread_cond_init_vita(void *cond, const void *attr);
int pthread_cond_destroy_vita(void *cond);
int pthread_cond_signal_vita(void *cond);
int pthread_cond_broadcast_vita(void *cond);
int pthread_cond_wait_vita(void *cond, void *mutex);
int pthread_cond_timedwait_vita(void *cond, void *mutex, const void *abstime);
int pthread_condattr_init_vita(void *attr);
int pthread_condattr_destroy_vita(void *attr);

#ifdef __cplusplus
};
#endif

#endif // SOLOADER_VITA_FIXES_H
