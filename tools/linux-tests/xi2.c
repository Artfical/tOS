/* What GTK's pointer path sees: the XInput2 version the server speaks, its devices, and the XI2 events a window gets (XI_ButtonPress, XI_Motion,
 * XI_Enter) next to the core ones, logged to /tmp/xi2.txt.   gcc xi2.c -o xi2 -lX11 -lXi */
#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>
#include <stdio.h>
#include <poll.h>

int main(void)
{
    FILE *f = fopen("/tmp/xi2.txt", "w");
    Display *d = XOpenDisplay(0);
    if (!d) { fprintf(f, "no display\n"); return 1; }
    int op, ev, er;
    if (!XQueryExtension(d, "XInputExtension", &op, &ev, &er)) { fprintf(f, "no XInputExtension\n"); return 1; }
    int maj = 2, min = 3;
    int r = XIQueryVersion(d, &maj, &min);
    fprintf(f, "XIQueryVersion -> %d, server speaks %d.%d\n", r, maj, min);
    int n = 0;
    XIDeviceInfo *di = XIQueryDevice(d, XIAllDevices, &n);
    for (int i = 0; i < n; i++) fprintf(f, "device %d \"%s\" use %d attachment %d enabled %d classes %d\n", di[i].deviceid, di[i].name, di[i].use, di[i].attachment, di[i].enabled, di[i].num_classes);
    Window w = XCreateSimpleWindow(d, RootWindow(d, DefaultScreen(d)), 20, 20, 400, 300, 0, 0, 0xFFFFFF);
    XMapWindow(d, w);
    XIEventMask m; unsigned char mask[XIMaskLen(XI_LASTEVENT)] = { 0 };
    XISetMask(mask, XI_ButtonPress); XISetMask(mask, XI_ButtonRelease); XISetMask(mask, XI_Motion); XISetMask(mask, XI_Enter); XISetMask(mask, XI_Leave);
    m.deviceid = XIAllMasterDevices; m.mask_len = sizeof mask; m.mask = mask;
    XISelectEvents(d, w, &m, 1);
    XSelectInput(d, w, ButtonPressMask | ExposureMask);
    XFlush(d); fflush(f);
    int motions = 0;
    for (int i = 0; i < 1500; i++) {
        struct pollfd pf = { ConnectionNumber(d), POLLIN, 0 };
        poll(&pf, 1, 100);
        while (XPending(d)) {
            XEvent e; XNextEvent(d, &e);
            if (e.type == GenericEvent && e.xcookie.extension == op && XGetEventData(d, &e.xcookie)) {
                XIDeviceEvent *x = e.xcookie.data;
                if (e.xcookie.evtype == XI_Motion) { if (++motions % 15 == 1) fprintf(f, "XI motion %.0f,%.0f (device %d)\n", x->event_x, x->event_y, x->deviceid); }
                else fprintf(f, "XI event type %d at %.0f,%.0f detail %d\n", e.xcookie.evtype, x->event_x, x->event_y, x->detail);
                XFreeEventData(d, &e.xcookie);
            } else if (e.type == ButtonPress) fprintf(f, "core ButtonPress %d at %d,%d\n", e.xbutton.button, e.xbutton.x, e.xbutton.y);
            else if (e.type == Expose) fprintf(f, "expose\n");
            fflush(f);
        }
    }
    return 0;
}
