#ifndef SHACCCG_EXT_H
#define SHACCCG_EXT_H

/* Minimal stand-in for the libshacccg "extended API" header that vitaShaRK
   normally ships with.  These two exports live in libshacccg.suprx (loaded at
   runtime by shark_init); on this build they resolve to no-op stubs, which is
   harmless -- they only enable optional compiler extensions. */

#include <psp2/shacccg.h>

#ifdef __cplusplus
extern "C" {
#endif

void sceShaccCgExtEnableExtensions(void);
void sceShaccCgExtDisableExtensions(void);

#ifdef __cplusplus
}
#endif

#endif
