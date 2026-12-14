/* gltest-x: a window of the X server with a triangle drawn by OpenGL ES 2 through EGL (the X11 platform), a few frames, then the check */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, 0);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[512]; glGetShaderInfoLog(s, sizeof(log), 0, log); fprintf(stderr, "shader: %s\n", log); exit(2); }
    return s;
}

int main(int argc, char **argv)
{
    int hold = argc > 1 ? atoi(argv[1]) : 3;
    Display *xd = XOpenDisplay(0);
    if (!xd) { fprintf(stderr, "no X display\n"); return 1; }
    int W = 256, H = 256;
    Window win = XCreateSimpleWindow(xd, DefaultRootWindow(xd), 0, 0, W, H, 0, 0, 0);
    XMapWindow(xd, win);
    XFlush(xd);
    PFNEGLGETPLATFORMDISPLAYEXTPROC getpd = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getpd ? getpd(EGL_PLATFORM_X11_EXT, xd, 0) : eglGetDisplay((EGLNativeDisplayType)xd);
    EGLint major, minor;
    if (!dpy || !eglInitialize(dpy, &major, &minor)) { fprintf(stderr, "eglInitialize failed (error 0x%x)\n", eglGetError()); return 1; }
    printf("EGL %d.%d, vendor %s\n", major, minor, eglQueryString(dpy, EGL_VENDOR));
    const EGLint cfgattr[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint n = 0;
    if (!eglChooseConfig(dpy, cfgattr, &cfg, 1, &n) || n < 1) { fprintf(stderr, "no EGL config\n"); return 1; }
    EGLSurface surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)win, 0);
    const EGLint ctxattr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxattr);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, surf, surf, ctx)) { fprintf(stderr, "no context (error 0x%x)\n", eglGetError()); return 1; }
    printf("GL_RENDERER %s\n", glGetString(GL_RENDERER));
    GLuint vs = shader(GL_VERTEX_SHADER, "attribute vec2 p; uniform float a; void main() { float c = cos(a), s = sin(a); gl_Position = vec4(p.x * c - p.y * s, p.x * s + p.y * c, 0.0, 1.0); }");
    GLuint fs = shader(GL_FRAGMENT_SHADER, "precision mediump float; void main() { gl_FragColor = vec4(1.0, 0.2, 0.0, 1.0); }");
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs); glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "p");
    glLinkProgram(prog);
    glUseProgram(prog);
    GLint ua = glGetUniformLocation(prog, "a");
    static const GLfloat tri[] = { -0.6f, -0.6f, 0.6f, -0.6f, 0.0f, 0.7f };
    glViewport(0, 0, W, H);
    for (int f = 0; f < 30; f++) {
        glClearColor(0.0f, 0.1f, 0.4f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glUniform1f(ua, f * 0.05f);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        eglSwapBuffers(dpy, surf);
    }
    unsigned char px[4];
    glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("centre %d %d %d\n", px[0], px[1], px[2]);
    int ok = px[0] > 200 && px[2] < 50;
    puts(ok ? "gltest-x: PASS" : "gltest-x: FAIL");
    fflush(stdout);
    sleep(hold);
    return ok ? 0 : 3;
}
