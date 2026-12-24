/*
 * clib_printf.c -- route sceClibPrintf() into our own log file.
 *
 * viteGL reports GXM/shader failures through sceClibPrintf (its vgl_log macro).
 * On the console that output goes nowhere we can read, so we replace it and
 * append to ux0:data/soloader.log instead.  That makes every internal viteGL
 * message visible on both the console and the emulator.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

extern void sc_log_line(const char *msg);

int sceClibPrintf(const char *fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n < 0)
        return n;

    /* vgl_log calls usually end with a newline: split into single log lines */
    char *line = buf;
    for (char *q = buf; ; ++q) {
        if (*q == '\n' || *q == 0) {
            char saved = *q;
            *q = 0;
            if (*line)
                sc_log_line(line);
            if (saved == 0)
                break;
            line = q + 1;
        }
    }
    return n;
}
