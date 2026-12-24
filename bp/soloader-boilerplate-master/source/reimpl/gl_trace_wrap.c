
#include <stdint.h>

void sc_gl_trace(const char *name, unsigned arg);

/* real entry points from vitaGL */
void glClear(unsigned int mask);
void glDrawElements(unsigned int mode, int count, unsigned int type, const void *indices);
void glDrawArrays(unsigned int mode, int first, int count);
void glUseProgram(unsigned int program);
unsigned int glCreateProgram(void);
void glBindTexture(unsigned int target, unsigned int texture);
void glVertexAttribPointer(unsigned int index, int size, unsigned int type,
                           unsigned char normalized, int stride, const void *pointer);

void trace_glClear(unsigned int mask) {
    sc_gl_trace("glClear", mask);
    glClear(mask);
}

void trace_glDrawElements(unsigned int mode, int count, unsigned int type, const void *indices) {
    sc_gl_trace("glDrawElements", (unsigned) count);
    glDrawElements(mode, count, type, indices);
}

void trace_glDrawArrays(unsigned int mode, int first, int count) {
    sc_gl_trace("glDrawArrays", (unsigned) count);
    glDrawArrays(mode, first, count);
}

void trace_glUseProgram(unsigned int program) {
    {
        static unsigned tp;
        if (tp < 12) {
            ++tp;
            extern void vglinit_log(const char *tag, int val);
            vglinit_log("traceUseProg id", (int) program);
        }
    }
    sc_gl_trace("glUseProgram", program);
    glUseProgram(program);
}

void trace_glBindTexture(unsigned int target, unsigned int texture) {
    {
        static unsigned bt;
        if (bt < 10) {
            ++bt;
            extern void vglinit_log(const char *tag, int val);
            vglinit_log("bindtexdbg id", (int) texture);
        }
    }
    sc_gl_trace("glBindTexture", texture);
    glBindTexture(target, texture);
}

void trace_glVertexAttribPointer(unsigned int index, int size, unsigned int type,
                                 unsigned char normalized, int stride, const void *pointer) {
    {
        static unsigned vap;
        if (vap < 10) {
            ++vap;
            extern void vglinit_log(const char *tag, int val);
            vglinit_log("vapdbg size_stride", (int) ((size << 16) | (stride & 0xFFFF)));
            vglinit_log("vapdbg type", (int) type);
            vglinit_log("vapdbg ptr", (int) (uintptr_t) pointer);
        }
    }
    sc_gl_trace("glVertexAttribPointer", index);
    glVertexAttribPointer(index, size, type, normalized, stride, pointer);
}
