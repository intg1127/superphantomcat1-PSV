/*
 * gl_trace.c -- remember the last GL calls so a GPU hang can be explained.
 *
 * The console hard-locks on a bad GPU command, so the log stops before we can
 * see what was submitted.  Wrapping the interesting entry points keeps a small
 * ring buffer that the watchdog dumps just before forcing a core dump.
 */

#include <string.h>

#define TRACE_SLOTS 32

static const char *trace_name[TRACE_SLOTS];
static unsigned trace_arg[TRACE_SLOTS];
static unsigned trace_head;

void sc_gl_trace(const char *name, unsigned arg) {
    trace_name[trace_head % TRACE_SLOTS] = name;
    trace_arg[trace_head % TRACE_SLOTS] = arg;
    trace_head++;
}

void sc_gl_trace_dump(void (*emit)(const char *line)) {
    char line[96];
    unsigned total = trace_head < TRACE_SLOTS ? trace_head : TRACE_SLOTS;
    emit("--- last GL calls ---");
    for (unsigned i = 0; i < total; ++i) {
        unsigned idx = (trace_head - total + i) % TRACE_SLOTS;
        const char *n = trace_name[idx];
        if (!n)
            continue;
        /* name + 4 hex digits of the argument */
        int k = 0;
        while (*n && k < 80)
            line[k++] = *n++;
        line[k++] = ' ';
        line[k++] = '(';
        const char *hex = "0123456789abcdef";
        unsigned v = trace_arg[idx];
        for (int sh = 28; sh >= 0; sh -= 4)
            line[k++] = hex[(v >> sh) & 0xF];
        line[k++] = ')';
        line[k] = 0;
        emit(line);
    }
    emit("--- end of GL calls ---");
}
