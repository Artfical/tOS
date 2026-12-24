/* tos-wm: the window manager of tos-x (the xorg package's X server in a window of the desktop).
 *
 * The desktop window shows the top left of the X screen, as big as the window is, and writes that size to /tmp/.tos-x.size
 * ("WIDTH HEIGHT"). tos-wm keeps every ordinary window of the program as big as that, at 0,0: a program fills its window (and
 * follows it when it is resized or made full screen) with no black around it. Dialogs (windows that are transient for another)
 * keep their size and are centred. Menus and tooltips are override-redirect: not touched.
 * It also tells the desktop what the program is called: /tmp/.tos-x.title, "Name\nicon key\n" (Firefox's windows are class
 * "firefox": the title Firefox and the Firefox icon in the title bar and the Dock).
 * When the person closes the desktop window, the desktop writes a new number to /tmp/.tos-x.close: tos-wm asks the program's windows to
 * close (WM_DELETE_WINDOW, so it can ask about text that is not saved) and answers with that number in /tmp/.tos-x.wm.
 *
 *   gcc tos-wm.c -o tos-wm -lX11
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <ctype.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <unistd.h>

#define SIZE_FILE "/tmp/.tos-x.size"
#define TITLE_FILE "/tmp/.tos-x.title"
#define CLOSE_FILE "/tmp/.tos-x.close"
#define WM_FILE "/tmp/.tos-x.wm"
#define PID_FILE "/tmp/.tos-x.pid"
#define MAXW 64

static Display *dpy;
static Window root;
static int vw = 800, vh = 560;
static Window top[MAXW];                 /* the windows of the program that fill the screen (not dialogs) */
static int ntop;
static Window all[MAXW];                 /* every window we manage, the last one is the newest */
static int nall;

static int read_size(void)
{
    char b[48];
    int fd = open(SIZE_FILE, O_RDONLY);
    if (fd < 0) return 0;
    int n = (int)read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    int w = 0, h = 0;
    if (sscanf(b, "%d %d", &w, &h) != 2 || w < 64 || h < 64 || w > 4096 || h > 4096) return 0;
    if (w == vw && h == vh) return 0;
    vw = w; vh = h;
    return 1;
}

static int has(Window *l, int n, Window w) { for (int i = 0; i < n; i++) if (l[i] == w) return 1; return 0; }
static void add(Window *l, int *n, Window w) { if (*n < MAXW && !has(l, *n, w)) l[(*n)++] = w; }
static void del(Window *l, int *n, Window w)
{
    for (int i = 0; i < *n; i++) if (l[i] == w) { memmove(l + i, l + i + 1, (size_t)(*n - i - 1) * sizeof(Window)); (*n)--; return; }
}

static void fit(Window w)
{
    XMoveResizeWindow(dpy, w, 0, 0, (unsigned)vw, (unsigned)vh);
    /* the program is told its size as it is now (ICCCM: also when nothing changed), so it lays out its toolbars and redraws */
    XConfigureEvent ce;
    memset(&ce, 0, sizeof(ce));
    ce.type = ConfigureNotify; ce.display = dpy; ce.event = w; ce.window = w;
    ce.x = 0; ce.y = 0; ce.width = vw; ce.height = vh; ce.above = None;
    XSendEvent(dpy, w, False, StructureNotifyMask, (XEvent *)&ce);
}

/* a program that sets its own size afterwards (LibreOffice restores the size it had when it was closed) is put back to ours */
static void keep_fit(void)
{
    for (int i = 0; i < ntop; i++) {
        XWindowAttributes a;
        if (!XGetWindowAttributes(dpy, top[i], &a)) continue;
        if (a.width != vw || a.height != vh || a.x != 0 || a.y != 0) fit(top[i]);
    }
}

static void centre(Window w)
{
    XWindowAttributes a;
    if (!XGetWindowAttributes(dpy, w, &a)) return;
    int x = (vw - a.width) / 2, y = (vh - a.height) / 2;
    XMoveWindow(dpy, w, x < 0 ? 0 : x, y < 0 ? 0 : y);
}

static void publish(Window w)
{
    XClassHint ch = { 0, 0 };
    if (!XGetClassHint(dpy, w, &ch) || !ch.res_class || !ch.res_class[0]) {
        if (ch.res_name) XFree(ch.res_name);
        if (ch.res_class) XFree(ch.res_class);
        return;
    }
    char key[24], name[48];
    int i = 0;
    /* (Firefox's class is "firefox-default" with a profile: the name is what comes before the first dash) */
    /* (LibreOffice's are "libreoffice-writer", "libreoffice-calc" and so on: each program is its own app, with its own icon, so
     * the whole class is the key and the name is what follows "libreoffice-") */
    int lo = !strncasecmp(ch.res_class, "libreoffice-", 12);
    for (; ch.res_class[i] && (lo || ch.res_class[i] != '-') && i < 23; i++) key[i] = (char)tolower((unsigned char)ch.res_class[i]);
    key[i] = 0;
    if (i > 4 && !strcmp(key + i - 4, ".exe")) key[i - 4] = 0;                              /* (a Windows program in Wine: "notepad.exe") */
    snprintf(name, sizeof(name), "%s", lo && key[12] ? key + 12 : key);
    if (name[0] >= 'a' && name[0] <= 'z') name[0] = (char)(name[0] - 32);
    if (!strcmp(key, "vlc")) snprintf(name, sizeof(name), "VLC");                       /* (a name in capitals) */
    char out[96];
    snprintf(out, sizeof(out), "%s\n%s\n", name, key);
    int fd = open(TITLE_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) { if (write(fd, out, strlen(out)) < 0) { } close(fd); }
    XFree(ch.res_name); XFree(ch.res_class);
}

static int transient(Window w)
{
    Window t = 0;
    return XGetTransientForHint(dpy, w, &t) && t;
}

static void focus(Window w) { XSetInputFocus(dpy, w, RevertToPointerRoot, CurrentTime); }

/* dialogs stay above the windows that fill the screen: one that is shown first (VLC asks about privacy before its own window comes) would be
 * hidden behind it, and the program would wait for an answer nobody can give */
static void dialogs_up(void)
{
    Window last = 0;
    for (int i = 0; i < nall; i++) if (!has(top, ntop, all[i])) { XRaiseWindow(dpy, all[i]); last = all[i]; }
    if (last) focus(last);
}

/* whether the window is shown, in its WM_STATE (ICCCM 4.1.3.1): Wine takes no size from a window manager before it has read that there */
static void set_state(Window w, long state)
{
    Atom a = XInternAtom(dpy, "WM_STATE", False);
    long v[2] = { state, None };
    XChangeProperty(dpy, w, a, a, 32, PropModeReplace, (unsigned char *)v, 2);
}

static void manage(Window w)
{
    XSetWindowBorderWidth(dpy, w, 0);
    add(all, &nall, w);
    if (transient(w)) centre(w);
    else { add(top, &ntop, w); fit(w); }
    XMapRaised(dpy, w);
    set_state(w, NormalState);
    if (has(top, ntop, w)) fit(w);
    focus(w);
    dialogs_up();
    publish(w);
}

static void forget(Window w)
{
    if (has(all, nall, w)) set_state(w, WithdrawnState);
    del(top, &ntop, w);
    del(all, &nall, w);
    if (nall) { focus(all[nall - 1]); publish(all[nall - 1]); }
}

static long read_number(const char *path)
{
    char b[24];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    int n = (int)read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    return atol(b);
}

static void answer(const char *s)
{
    int fd = open(WM_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) { if (write(fd, s, strlen(s)) < 0) { } close(fd); }
}

/* asks a window to close: the program decides (it may ask first); a program whose main window does not know the question is cut off */
static void ask_close(Window w)
{
    Atom *p = 0, del_win = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    int n = 0, knows = 0;
    if (XGetWMProtocols(dpy, w, &p, &n)) { for (int i = 0; i < n; i++) if (p[i] == del_win) knows = 1; XFree(p); }
    if (!knows) { if (has(top, ntop, w)) XKillClient(dpy, w); return; }
    XEvent e;
    memset(&e, 0, sizeof(e));
    e.xclient.type = ClientMessage; e.xclient.window = w; e.xclient.message_type = XInternAtom(dpy, "WM_PROTOCOLS", False);
    e.xclient.format = 32; e.xclient.data.l[0] = (long)del_win; e.xclient.data.l[1] = CurrentTime;
    XSendEvent(dpy, w, False, NoEventMask, &e);
}

static void check_close(void)
{
    static long seen = -1;
    long n = read_number(CLOSE_FILE);
    if (seen < 0) { seen = n; answer("ready\n"); return; }          /* (what was there before this server started is not for us) */
    if (n == seen) return;
    seen = n;
    char b[24];
    snprintf(b, sizeof(b), "%ld\n", n);
    answer(b);
    /* the program's windows; and the newest dialog: while it is open the program often takes no other answer */
    Window l[MAXW + 1];
    int k = ntop;
    memcpy(l, top, (size_t)k * sizeof(Window));
    for (int i = nall - 1; i >= 0; i--) if (!has(top, ntop, all[i])) { l[k++] = all[i]; break; }
    for (int i = 0; i < k; i++) ask_close(l[i]);
    if (!k) { long pid = read_number(PID_FILE); if (pid > 1) kill((pid_t)pid, SIGTERM); }     /* no program: the server alone ends */
}

static int on_error(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }

int main(void)
{
    dpy = XOpenDisplay(0);
    if (!dpy) { fprintf(stderr, "tos-wm: no X display\n"); return 1; }
    root = DefaultRootWindow(dpy);
    XSetErrorHandler(on_error);
    read_size();
    check_close();
    {   /* no arrow of the root window's own (an X): the desktop draws one already, and menus, which often have none, take the root's */
        static char none[1];
        XColor c;
        memset(&c, 0, sizeof(c));
        Pixmap m = XCreateBitmapFromData(dpy, root, none, 1, 1);
        XDefineCursor(dpy, root, XCreatePixmapCursor(dpy, m, m, &c, &c, 0, 0));
        XFreePixmap(dpy, m);
    }
    XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask);
    XSync(dpy, False);
    int fd = ConnectionNumber(dpy);
    for (;;) {
        while (XPending(dpy)) {
            XEvent e;
            XNextEvent(dpy, &e);
            switch (e.type) {
            case MapRequest: manage(e.xmaprequest.window); break;
            case ConfigureRequest: {
                XConfigureRequestEvent *r = &e.xconfigurerequest;
                if (has(top, ntop, r->window)) { fit(r->window); break; }        /* the program may not pick its window's size: ours */
                XWindowChanges c;
                c.x = r->x; c.y = r->y; c.width = r->width; c.height = r->height; c.border_width = r->border_width;
                c.sibling = r->above; c.stack_mode = r->detail;
                XConfigureWindow(dpy, r->window, (unsigned)r->value_mask, &c);
                break;
            }
            case UnmapNotify: if (e.xunmap.event == root) forget(e.xunmap.window); break;
            case DestroyNotify: if (e.xdestroywindow.event == root) forget(e.xdestroywindow.window); break;
            default: break;
            }
        }
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(fd, &rd);
        struct timeval tv = { 0, 250000 };
        select(fd + 1, &rd, 0, 0, &tv);
        if (read_size()) for (int i = 0; i < ntop; i++) fit(top[i]);
        else keep_fit();
        check_close();
        XFlush(dpy);
    }
}
