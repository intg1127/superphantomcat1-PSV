#include <stdint.h>
int kuKernelAllocMemBlock(const char *n, uint32_t t, uint32_t s, void *o){(void)n;(void)t;(void)s;(void)o;return -1;}
void kuKernelFlushCaches(const void *p, uint32_t l){(void)p;(void)l;}
int kuKernelCpuUnrestrictedMemcpy(void *d,const void *s,uint32_t n){(void)d;(void)s;(void)n;return -1;}
int kuKernelMemProtect(void *p, uint32_t l, int prot){(void)p;(void)l;(void)prot;return 0;}
int kuKernelRegisterAbortHandler(void *h, void **o){(void)h;(void)o;return 0;}
void kuKernelReleaseAbortHandler(void){}
int module_start(void *a, void *b){(void)a;(void)b;return 0;}
int module_stop(void *a, void *b){(void)a;(void)b;return 0;}
