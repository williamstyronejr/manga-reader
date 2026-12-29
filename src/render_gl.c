#include "render_gl.h"

#include <stddef.h>
#include <stdio.h>

#define GLAD_GL_IMPLEMENTATION
#include <glad/gl.h>

// Every shape is one instance of a four-corner strip, so a whole frame is a
// single draw call. The fragment shader rounds and smooths the edges.
static const char *vertex_source =
    "#version 330 core\n"
    "layout(location = 0) in vec4 rect;\n"
    "layout(location = 1) in float radius;\n"
    "layout(location = 2) in vec4 color;\n"
    "uniform vec2 view;\n"
    "out vec2 pos;\n"
    "flat out vec2 half_size;\n"
    "flat out float corner;\n"
    "flat out vec4 fill;\n"
    "void main() {\n"
    "    vec2 side = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "    vec2 p = rect.xy - 1.0 + side * (rect.zw + 2.0);\n" // room for smooth edges
    "    half_size = rect.zw * 0.5;\n"
    "    corner = radius;\n"
    "    fill = color;\n"
    "    pos = p - rect.xy - half_size;\n"
    "    gl_Position = vec4(p.x / view.x * 2.0 - 1.0, 1.0 - p.y / view.y * 2.0, 0.0, 1.0);\n"
    "}\n";

static const char *fragment_source =
    "#version 330 core\n"
    "in vec2 pos;\n"
    "flat in vec2 half_size;\n"
    "flat in float corner;\n"
    "flat in vec4 fill;\n"
    "out vec4 result;\n"
    "void main() {\n"
    "    vec2 q = abs(pos) - half_size + corner;\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - corner;\n"
    "    result = vec4(fill.rgb, fill.a * clamp(0.5 - d, 0.0, 1.0));\n"
    "}\n";

static GLint view_uniform;

static GLuint compile(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint ok;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(shader, sizeof log, NULL, log);
        fprintf(stderr, "manga-reader: shader error: %s\n", log);
    }
    return shader;
}

bool gl_init(GlLoader load)
{
    int version = gladLoadGL((GLADloadfunc)load);
    if (version < GLAD_MAKE_VERSION(3, 3))
        return false;

    GLuint vertex = compile(GL_VERTEX_SHADER, vertex_source);
    GLuint fragment = compile(GL_FRAGMENT_SHADER, fragment_source);
    GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint ok;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok)
        return false;
    glUseProgram(program);
    view_uniform = glGetUniformLocation(program, "view");

    GLuint layout, buffer;
    glGenVertexArrays(1, &layout);
    glBindVertexArray(layout);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Quad), (void *)offsetof(Quad, x));
    glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, sizeof(Quad), (void *)offsetof(Quad, radius));
    // GL_BGRA matches 0xAARRGGBB as stored on little-endian machines.
    glVertexAttribPointer(2, GL_BGRA, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Quad),
                          (void *)offsetof(Quad, color));
    for (GLuint i = 0; i < 3; i++) {
        glEnableVertexAttribArray(i);
        glVertexAttribDivisor(i, 1);
    }

    glEnable(GL_BLEND);
    // Keep the window itself opaque: only colors are blended, not its alpha.
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    return glGetError() == GL_NO_ERROR;
}

void gl_render(const DrawList *list)
{
    glViewport(0, 0, list->width, list->height);
    glClearColor((float)(list->background >> 16 & 255) / 255,
                 (float)(list->background >> 8 & 255) / 255,
                 (float)(list->background & 255) / 255, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (list->count == 0)
        return;
    glUniform2f(view_uniform, (float)list->width, (float)list->height);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)list->count * sizeof *list->quads),
                 list->quads, GL_STREAM_DRAW);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, list->count);
}
