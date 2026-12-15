#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <stdexcept>
#include <vector>
static GLuint shader(GLenum t, const char *s) {
    GLuint id = glCreateShader(t); glShaderSource(id, 1, &s, nullptr); glCompileShader(id);
    GLint ok; glGetShaderiv(id, GL_COMPILE_STATUS, &ok); if (!ok) throw std::runtime_error("shader"); return id; }
int main() try {
    Display *x = XOpenDisplay(nullptr); if (!x) throw std::runtime_error("no X display");
    Window w = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, 800, 480, 0, 0, 0);
    Atom fs = XInternAtom(x, "_NET_WM_STATE_FULLSCREEN", False);
    XChangeProperty(x, w, XInternAtom(x, "_NET_WM_STATE", False), XA_ATOM, 32, PropModeReplace, (unsigned char *)&fs, 1);
    XStoreName(x, w, "GCC 15"); XMapWindow(x, w);
    EGLDisplay d = eglGetDisplay((EGLNativeDisplayType)x); eglInitialize(d, nullptr, nullptr);
    const EGLint ca[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_BUFFER_SIZE, 16, EGL_DEPTH_SIZE, 16, EGL_NONE}; EGLConfig c; EGLint n;
    eglChooseConfig(d, ca, &c, 1, &n); if (!n) throw std::runtime_error("no EGL config");
    const EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext g = eglCreateContext(d, c, nullptr, xa); EGLSurface s = eglCreateWindowSurface(d, c, (EGLNativeWindowType)w, nullptr);
    if (!eglMakeCurrent(d, s, s, g)) throw std::runtime_error(std::format("eglMakeCurrent 0x{:x}", eglGetError()));
    std::cout << std::format("{} / {}\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION)) << std::flush;
    GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, "attribute vec3 a; attribute vec3 c; uniform float t; varying vec3 v; void main(){ float k=cos(t), q=sin(t); gl_Position=vec4((a.x*k-a.y*q)*0.6, a.x*q+a.y*k, a.z, 1.0); v=c; }"));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, "precision mediump float; varying vec3 v; void main(){ gl_FragColor=vec4(v,1.0); }"));
    glBindAttribLocation(p, 0, "a"); glBindAttribLocation(p, 1, "c"); glLinkProgram(p); glUseProgram(p);
    std::vector<float> v; for (int i = 0; i < 6; i++) for (int j = 0; j < 3; j++) { float a = j ? (i + j - 1) * M_PI / 3 : 0, r = j ? 0.8f : 0;
        for (float f : {r * cosf(a), r * sinf(a), 0.f, j == 0 ? 1.f : 0.5f + 0.5f * cosf(a), j == 0 ? 1.f : 0.5f + 0.5f * sinf(a), j == 0 ? 1.f : i / 6.f}) v.push_back(f); }
    glVertexAttribPointer(0, 3, GL_FLOAT, 0, 24, v.data()); glVertexAttribPointer(1, 3, GL_FLOAT, 0, 24, v.data() + 3); glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);
    auto t0 = std::chrono::steady_clock::now(); int frames = 0; double t = 0;
    while (t < 15) { t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        glClearColor(0.05f, 0.1f, 0.2f, 1); glClear(GL_COLOR_BUFFER_BIT); glUniform1f(glGetUniformLocation(p, "t"), t); glDrawArrays(GL_TRIANGLES, 0, 18); eglSwapBuffers(d, s); frames++; }
    std::cout << std::format("{:.1f} fps\n", frames / t);
} catch (std::exception &e) { std::cerr << "error: " << e.what() << "\n"; return 1; }
