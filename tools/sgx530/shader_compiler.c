/*
 * Shaders that the compiler of Maemo's OpenGL ES gets wrong, and some that it
 * gets right. See docs/sgx530.md.
 *
 *   arm-maemo-linux-gnueabi-gcc -std=gnu99 -O1 -o shader_compiler \
 *       shader_compiler.c -lEGL -lGLESv2 -lX11 -lm
 *   DISPLAY=:0 ./shader_compiler
 */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <X11/Xlib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Case {
    const char *name, *functions, *statements, *colour;
    float right[3];
} Case;

/* x, y and z are 0.25, 0.5 and 0.75, and w is 0.5 */
static const Case cases[] = {
    { "x * y + z * w", "", "", "vec3(x * y + z * w)",
      { 0.5f, 0.5f, 0.5f } },
    { "mix(1.0, x, w)", "", "", "mix(vec3(1.0), vec3(x, y, z), w) * w",
      { 0.3125f, 0.375f, 0.4375f } },
    { "the same, written out", "", "",
      "(vec3(x, y, z) * w + (1.0 - w)) * w",
      { 0.3125f, 0.375f, 0.4375f } },
    { "asin(x)", "", "", "vec3(asin(x), asin(y), asin(z)) * w",
      { 0.12634f, 0.26180f, 0.42403f } },
    { "acos(x)", "", "", "vec3(acos(x), acos(y), acos(z)) * w",
      { 0.65906f, 0.52360f, 0.36137f } },
    { "f(x), f(y), f(z)", "float f(float a, float b) { return a * b; }", "",
      "vec3(f(x, y), f(y, z), f(z, x))", { 0.125f, 0.375f, 0.1875f } },
    { "in variables first", "float f(float a, float b) { return a * b; }",
      "float i = f(x, y), j = f(y, z), k = f(z, x);", "vec3(i, j, k)",
      { 0.125f, 0.375f, 0.1875f } },
    { "in statements first", "float f(float a, float b) { return a * b; }",
      "vec3 i; i.x = f(x, y); i.y = f(y, z); i.z = f(z, x);", "i",
      { 0.125f, 0.375f, 0.1875f } },
    { "f(x) + f(y)", "float f(float a, float b) { return a * b; }", "",
      "vec3(f(x, y) + f(y, z))", { 0.5f, 0.5f, 0.5f } },
};

static GLuint compile(GLenum type, const char *text)
{
    GLuint shader = glCreateShader(type);
    GLint ok;

    glShaderSource(shader, 1, &text, NULL);
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1000];

        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        printf("%s\n", log);
        exit(2);
    }
    return shader;
}

static void start_egl(void)
{
    /* Nokia's pbuffers are only for OpenGL ES 1 */
    static const EGLint wanted[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_SURFACE_TYPE, EGL_PIXMAP_BIT, EGL_BUFFER_SIZE, 16, EGL_NONE
    };
    static const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    Display *x = XOpenDisplay(NULL);
    EGLDisplay display = eglGetDisplay((EGLNativeDisplayType)x);
    EGLConfig configs[50];
    EGLContext context;
    EGLSurface surface;
    EGLint major, minor, size, count = 0;
    Pixmap pixmap;
    int use = 0;

    if (!x || !eglInitialize(display, &major, &minor) ||
        !eglChooseConfig(display, wanted, configs, 50, &count) || !count) {
        printf("no OpenGL ES 2: display %p, error 0x%x\n", (void *)x,
               eglGetError());
        exit(2);
    }
    for (int i = count - 1; i >= 0; i--) {
        eglGetConfigAttrib(display, configs[i], EGL_BUFFER_SIZE, &size);
        use = size == 16 ? i : use;
    }
    eglGetConfigAttrib(display, configs[use], EGL_BUFFER_SIZE, &size);
    pixmap = XCreatePixmap(x, DefaultRootWindow(x), 16, 16, size);
    XSync(x, False);
    context = eglCreateContext(display, configs[use], EGL_NO_CONTEXT, version);
    surface = eglCreatePixmapSurface(display, configs[use], pixmap, NULL);
    if (!eglMakeCurrent(display, surface, surface, context)) {
        printf("no context: error 0x%x\n", eglGetError());
        exit(2);
    }
}

int main(void)
{
    static const float corners[] = { -1, -1, 3, -1, -1, 3 };
    static const char vertex[] =
        "attribute vec2 p; attribute vec3 xyz; varying vec3 v;"
        "void main() { gl_Position = vec4(p, 0.0, 1.0); v = xyz; }";
    GLuint texture, framebuffer;
    int wrong = 0;

    start_egl();
    printf("%s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    /* The surface may have few bits per colour */
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, 16, 16);
    for (int i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
        const Case *c = &cases[i];
        GLuint program = glCreateProgram();
        static unsigned char pixels[16 * 16 * 4];
        const unsigned char *pixel = pixels + (8 * 16 + 8) * 4;
        char text[1000];
        GLint linked;
        int good = 1;

        snprintf(text, sizeof(text), "precision mediump float;"
                 "varying vec3 v; uniform float w; %s"
                 "void main() { float x = v.x, y = v.y, z = v.z;"
                 "%s gl_FragColor = vec4(%s, 1.0); }",
                 c->functions, c->statements, c->colour);
        glAttachShader(program, compile(GL_VERTEX_SHADER, vertex));
        glAttachShader(program, compile(GL_FRAGMENT_SHADER, text));
        glBindAttribLocation(program, 0, "p");
        glBindAttribLocation(program, 1, "xyz");
        glLinkProgram(program);
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            glGetProgramInfoLog(program, sizeof(text), NULL, text);
            printf("WRONG %-24sdoes not link: %s\n", c->name, text);
            wrong++;
            continue;
        }
        glUseProgram(program);
        glVertexAttrib3f(1, 0.25f, 0.5f, 0.75f);
        glUniform1f(glGetUniformLocation(program, "w"), 0.5f);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, corners);
        glEnableVertexAttribArray(0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        for (int k = 0; k < 3; k++) {
            good &= fabsf(pixel[k] / 255.0f - c->right[k]) < 0.015f;
        }
        wrong += !good;
        printf("%-6s%-24s%.3f %.3f %.3f, should be %.3f %.3f %.3f\n",
               good ? "ok" : "WRONG", c->name, pixel[0] / 255.0f,
               pixel[1] / 255.0f, pixel[2] / 255.0f, c->right[0], c->right[1],
               c->right[2]);
    }
    return wrong != 0;
}
