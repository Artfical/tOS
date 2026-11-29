/* A window that logs the pointer and key events it gets, and where XQueryPointer says the pointer is, to /tmp/xev.txt.
 *   gcc xev.c -o xev -lX11     then   tos-x xev    (move and click inside its window, then read the file) */
#include <X11/Xlib.h>
#include <stdio.h>
#include <poll.h>

int main(void)
{
    FILE *f = fopen("/tmp/xev.txt", "w");
    Display *d = XOpenDisplay(0);
    if (!d) { fprintf(f, "no display\n"); return 1; }
    int s = DefaultScreen(d);
    Window w = XCreateSimpleWindow(d, RootWindow(d, s), 20, 20, 400, 300, 0, 0, 0xFFFFFF);
    XSelectInput(d, w, PointerMotionMask | ButtonPressMask | ButtonReleaseMask | EnterWindowMask | LeaveWindowMask | KeyPressMask | ExposureMask);
    XMapWindow(d, w);
    XFlush(d);
    int motions = 0;
    for (int i = 0; i < 1500; i++) {
        struct pollfd pf = { ConnectionNumber(d), POLLIN, 0 };
        poll(&pf, 1, 100);
        while (XPending(d)) {
            XEvent e; XNextEvent(d, &e);
            if (e.type == MotionNotify) { if (++motions % 20 == 1) fprintf(f, "motion %d,%d (%d so far)\n", e.xmotion.x, e.xmotion.y, motions); }
            else if (e.type == ButtonPress || e.type == ButtonRelease) fprintf(f, "%s button %d at %d,%d\n", e.type == ButtonPress ? "press" : "release", e.xbutton.button, e.xbutton.x, e.xbutton.y);
            else if (e.type == EnterNotify || e.type == LeaveNotify) fprintf(f, "%s\n", e.type == EnterNotify ? "enter" : "leave");
            else if (e.type == KeyPress) fprintf(f, "key %u\n", e.xkey.keycode);
            else if (e.type == Expose) fprintf(f, "expose\n");
            fflush(f);
        }
        if (i % 50 == 0) {
            Window r, c; int rx, ry, wx, wy; unsigned m;
            XQueryPointer(d, w, &r, &c, &rx, &ry, &wx, &wy, &m);
            fprintf(f, "pointer at root %d,%d window %d,%d mask %x\n", rx, ry, wx, wy, m); fflush(f);
        }
    }
    return 0;
}
