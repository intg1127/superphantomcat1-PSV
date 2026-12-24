/*
 * extra_gl.c -- the only two GL entry points the engine imports that vitaGL
 * does not provide at all.  Everything else it needs already exists in
 * vitaGL; those just had to be added to the import table in dynlib.c.
 */

#include <psp2/types.h>
#include <vitaGL.h>

#ifndef GL_TRUE
#define GL_TRUE 1
#endif

GLboolean glIsShader(GLuint shader) {
    return shader ? GL_TRUE : GL_FALSE;
}

void glGetUniformiv(GLuint program, GLint location, GLint *params) {
    (void) program;
    (void) location;
    if (params)
        params[0] = 0;
}
