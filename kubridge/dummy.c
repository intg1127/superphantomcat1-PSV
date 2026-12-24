#include <stdint.h>

int kuKernelAllocMemBlock(const char *name, uint32_t type, uint32_t size, void *opt)
{
    (void)name; (void)type; (void)size; (void)opt;
    return -1;
}

void kuKernelFlushCaches(const void *p, uint32_t len)
{
    (void)p; (void)len;
}

int kuKernelCpuUnrestrictedMemcpy(void *d, const void *s, uint32_t n)
{
    (void)d; (void)s; (void)n;
    return -1;
}

int module_start(void *a, void *b) { (void)a; (void)b; return 0; }
int module_stop(void *a, void *b) { (void)a; (void)b; return 0; }
