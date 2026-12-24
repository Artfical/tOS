/* Pictures to the X server through shared memory (MIT-SHM) and over the socket: is what arrives right, and how fast is each.
 *   gcc xshm.c -o xshm -lX11 -lXext    then   tos-x xshm */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>

#define W 640
#define H 480
static int bad;
static int on_error(Display *d, XErrorEvent *e) { char t[80]; XGetErrorText(d, e->error_code, t, 80); printf("xshm: X error %s (request %d.%d)\n", t, e->request_code, e->minor_code); bad = 1; return 0; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void draw(XImage *im, int n) { for (int y = 0; y < H; y++) { unsigned *p = (unsigned *)(im->data + y * im->bytes_per_line); for (int x = 0; x < W; x++) p[x] = (unsigned)((x + n) * 65793 ^ (y << 8)) & 0xFFFFFF; } }

static int right(Display *d, Window w, XImage *im)
{
    XImage *got = XGetImage(d, w, 0, 0, W, H, AllPlanes, ZPixmap);
    if (!got) return 0;
    int wrong = 0;
    for (int y = 0; y < H; y += 7) for (int x = 0; x < W; x += 5) if ((XGetPixel(got, x, y) ^ XGetPixel(im, x, y)) & 0xFFFFFF) wrong++;
    XDestroyImage(got);
    return !wrong;
}

int main(void)
{
    Display *d = XOpenDisplay(0);
    if (!d) { printf("xshm: no display\n"); return 1; }
    XSetErrorHandler(on_error);
    int s = DefaultScreen(d), fails = 0;
    printf("xshm: MIT-SHM %s\n", XShmQueryExtension(d) ? "there" : "not there");
    Window w = XCreateSimpleWindow(d, RootWindow(d, s), 0, 0, W, H, 0, 0, 0);
    XSelectInput(d, w, ExposureMask);
    XMapWindow(d, w);
    XEvent e;
    do XNextEvent(d, &e); while (e.type != Expose);
    GC gc = XCreateGC(d, w, 0, 0);
    for (int shm = 0; shm < 2; shm++) {
        XShmSegmentInfo si;
        XImage *im;
        if (shm) {
            if (!XShmQueryExtension(d)) break;
            im = XShmCreateImage(d, DefaultVisual(d, s), (unsigned)DefaultDepth(d, s), ZPixmap, 0, &si, W, H);
            si.shmid = shmget(IPC_PRIVATE, (size_t)im->bytes_per_line * H, IPC_CREAT | 0600);
            si.shmaddr = im->data = shmat(si.shmid, 0, 0);
            si.readOnly = False;
            bad = 0;
            XShmAttach(d, &si);
            XSync(d, False);
            shmctl(si.shmid, IPC_RMID, 0);
            if (bad) { printf("xshm: FAIL the server does not take the segment\n"); fails++; break; }
        } else im = XCreateImage(d, DefaultVisual(d, s), (unsigned)DefaultDepth(d, s), ZPixmap, 0, malloc(W * H * 4), W, H, 32, W * 4);
        int n = 0;
        double t = now(), dt;
        do {
            draw(im, n++);
            if (shm) XShmPutImage(d, w, gc, im, 0, 0, 0, 0, W, H, False); else XPutImage(d, w, gc, im, 0, 0, 0, 0, W, H);
            XSync(d, False);
        } while ((dt = now() - t) < 5);
        int ok = right(d, w, im);
        if (!ok) fails++;
        printf("xshm: %s %d pictures of %dx%d in %.1f s, %.1f a second, %s\n", shm ? "shared memory" : "socket", n, W, H, dt, n / dt, ok ? "right" : "WRONG");
    }
    printf(fails ? "xshm: %d FAILED\n" : "xshm: all passed\n", fails);
    return fails != 0;
}
