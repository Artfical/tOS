/* Xlib + Cairo without GTK: a window, wait for Expose, paint it with Cairo (red, a blue square, text), and write what happened to /tmp/cairox.txt.
 *   gcc cairox.c -o cairox $(pkg-config --cflags --libs cairo x11)    then   tos-x cairox */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <cairo.h>
#include <cairo-xlib.h>
#include <X11/extensions/Xrender.h>
#include <stdio.h>
#include <poll.h>

int main(void)
{
    FILE *log = fopen("/tmp/cairox.txt", "w");
    Display *d = XOpenDisplay(0);
    if (!d) { fprintf(log, "no display\n"); return 1; }
    int s = DefaultScreen(d);
    {
        Visual *v = DefaultVisual(d, s);
        fprintf(log, "visual class %d red/green/blue mask %lx/%lx/%lx bits_per_rgb %d default depth %d\n", v->class, v->red_mask, v->green_mask, v->blue_mask, v->bits_per_rgb, DefaultDepth(d, s));
        int np = 0; int *depths = XListDepths(d, s, &np);
        fprintf(log, "depths:"); for (int i = 0; i < np; i++) fprintf(log, " %d", depths[i]); fprintf(log, "\n");
        int nv = 0; XVisualInfo tmpl; tmpl.screen = s;
        XVisualInfo *vi = XGetVisualInfo(d, VisualScreenMask, &tmpl, &nv);
        for (int i = 0; i < nv; i++) fprintf(log, "visual id %lx class %d depth %d masks %lx/%lx/%lx\n", vi[i].visualid, vi[i].class, vi[i].depth, vi[i].red_mask, vi[i].green_mask, vi[i].blue_mask);
        XRenderPictFormat *tf = XRenderFindVisualFormat(d, v);
        fprintf(log, "render format of the default visual: type %d depth %d red shift %d mask %x green %d/%x blue %d/%x alpha %d/%x\n", tf ? tf->type : -1, tf ? tf->depth : -1,
                tf ? tf->direct.red : 0, tf ? tf->direct.redMask : 0, tf ? tf->direct.green : 0, tf ? tf->direct.greenMask : 0, tf ? tf->direct.blue : 0, tf ? tf->direct.blueMask : 0, tf ? tf->direct.alpha : 0, tf ? tf->direct.alphaMask : 0);
        fflush(log);
    }
    Window w = XCreateSimpleWindow(d, RootWindow(d, s), 20, 20, 300, 200, 0, 0, 0xFFFFFF);
    XSelectInput(d, w, ExposureMask | StructureNotifyMask | ButtonPressMask);
    XMapWindow(d, w);
    XFlush(d);
    fprintf(log, "mapped; waiting for events with poll on fd %d\n", ConnectionNumber(d));
    fflush(log);
    int drawn = 0;
    for (int round = 0; round < 40 && !drawn; round++) {
        struct pollfd pf = { ConnectionNumber(d), POLLIN, 0 };
        int r = XPending(d) ? 1 : poll(&pf, 1, 500);
        fprintf(log, "round %d: poll %d pending %d\n", round, r, XPending(d)); fflush(log);
        while (XPending(d)) {
            XEvent e; XNextEvent(d, &e);
            fprintf(log, "event type %d\n", e.type); fflush(log);
            if (e.type == Expose) drawn = 1;
        }
    }
    {   /* three ways to put colour in the window, one after the other: core X (green), RENDER (yellow), then Cairo below */
        GC gc = XCreateGC(d, w, 0, 0);
        XSetForeground(d, gc, 0x00FF00);
        XFillRectangle(d, w, gc, 170, 20, 100, 50);
        XFlush(d); XSync(d, False);
        int ev, er;
        if (XRenderQueryExtension(d, &ev, &er)) {
            XRenderPictFormat *f = XRenderFindVisualFormat(d, DefaultVisual(d, s));
            XRenderPictureAttributes pa; pa.subwindow_mode = ClipByChildren;
            Picture pic = XRenderCreatePicture(d, w, f, CPSubwindowMode, &pa);
            XRenderColor col = { 0xFFFF, 0xFFFF, 0, 0xFFFF };
            XRenderFillRectangle(d, PictOpSrc, pic, &col, 170, 90, 100, 50);
            XFlush(d); XSync(d, False);
            fprintf(log, "render fill sent (format %p, depth %d, rgb mask %lx/%lx/%lx, alpha %d)\n", (void *)f, f ? f->depth : -1, f ? (unsigned long)f->direct.redMask : 0, f ? (unsigned long)f->direct.greenMask : 0, f ? (unsigned long)f->direct.blueMask : 0, f ? f->direct.alphaMask : -1);
            XImage *im = XGetImage(d, w, 200, 100, 1, 1, AllPlanes, ZPixmap);
            fprintf(log, "pixel read back after the RENDER fill: %08lx (green core fill at 200,40: %08lx)\n", im ? XGetPixel(im, 0, 0) : 0, 0UL);
            if (im) XDestroyImage(im);
            XImage *ig = XGetImage(d, w, 200, 40, 1, 1, AllPlanes, ZPixmap);
            fprintf(log, "pixel of the core fill: %08lx; image depth %d bpp %d\n", ig ? XGetPixel(ig, 0, 0) : 0, ig ? ig->depth : 0, ig ? ig->bits_per_pixel : 0);
            /* a second RENDER fill: OVER an opaque colour, and one through a pixmap picture */
            XRenderColor c2 = { 0, 0xFFFF, 0xFFFF, 0xFFFF };
            XRenderFillRectangle(d, PictOpOver, pic, &c2, 20, 20, 60, 40);
            XSync(d, False);
            XImage *i2 = XGetImage(d, w, 30, 30, 1, 1, AllPlanes, ZPixmap);
            fprintf(log, "pixel after RENDER OVER cyan: %08lx\n", i2 ? XGetPixel(i2, 0, 0) : 0);
        } else fprintf(log, "no RENDER\n");
    }
    {   /* what Cairo does for a solid fill: a 1x1 ARGB32 pixmap that repeats, filled, composited onto the window through a mask-less OVER */
        XRenderPictFormat *argb = XRenderFindStandardFormat(d, PictStandardARGB32), *wf = XRenderFindVisualFormat(d, DefaultVisual(d, s));
        Pixmap pm = XCreatePixmap(d, w, 1, 1, 32);
        XRenderPictureAttributes ra; ra.repeat = RepeatNormal;
        Picture src = XRenderCreatePicture(d, pm, argb, CPRepeat, &ra);
        XRenderColor mag = { 0xFFFF, 0, 0xFFFF, 0xFFFF };
        XRenderFillRectangle(d, PictOpSrc, src, &mag, 0, 0, 1, 1);
        XRenderPictureAttributes pa2; pa2.subwindow_mode = ClipByChildren;
        Picture dst = XRenderCreatePicture(d, w, wf, CPSubwindowMode, &pa2);
        XRenderComposite(d, PictOpOver, src, None, dst, 0, 0, 0, 0, 20, 150, 100, 40);
        XSync(d, False);
        XImage *im = XGetImage(d, w, 30, 160, 1, 1, AllPlanes, ZPixmap);
        fprintf(log, "repeating ARGB32 source composited OVER: pixel %08lx (want ff00ff); pixmap fill read: ", im ? XGetPixel(im, 0, 0) : 0);
        XImage *ip = XGetImage(d, pm, 0, 0, 1, 1, AllPlanes, ZPixmap);
        fprintf(log, "%08lx (want ffff00ff)\n", ip ? XGetPixel(ip, 0, 0) : 0);
        fflush(log);
    }
    {   /* a window on the 32-bit (alpha) visual, as GTK makes for its menus and pop-ups: does it show? */
        XVisualInfo vt; int nv = 0;
        vt.screen = s; vt.depth = 32;
        XVisualInfo *vl = XGetVisualInfo(d, VisualScreenMask | VisualDepthMask, &vt, &nv);
        if (nv > 0) {
            XSetWindowAttributes at;
            at.colormap = XCreateColormap(d, RootWindow(d, s), vl[0].visual, AllocNone);
            at.border_pixel = 0; at.background_pixel = 0xFFCC8800; at.override_redirect = True;
            Window w32 = XCreateWindow(d, RootWindow(d, s), 360, 20, 120, 80, 0, 32, InputOutput, vl[0].visual, CWColormap | CWBorderPixel | CWBackPixel | CWOverrideRedirect, &at);
            XMapRaised(d, w32);
            XRenderPictFormat *pf = XRenderFindVisualFormat(d, vl[0].visual);
            XRenderPictureAttributes pa3; Picture p32 = XRenderCreatePicture(d, w32, pf, 0, &pa3);
            XRenderColor oc = { 0xFFFF, 0x4000, 0, 0xFFFF };
            XRenderFillRectangle(d, PictOpSrc, p32, &oc, 10, 10, 60, 40);
            XSync(d, False);
            XWindowAttributes wa; XGetWindowAttributes(d, w32, &wa);
            fprintf(log, "32-bit window: mapped state %d, depth %d (drawn orange by RENDER at 360,20)\n", wa.map_state, wa.depth);
        } else fprintf(log, "no 32-bit visual\n");
        fflush(log);
    }
    cairo_surface_t *cs = cairo_xlib_surface_create(d, w, DefaultVisual(d, s), 300, 200);
    cairo_t *c = cairo_create(cs);
    cairo_set_source_rgb(c, 1, 0, 0); cairo_rectangle(c, 20, 20, 100, 60); cairo_fill(c);
    cairo_set_source_rgb(c, 0, 0, 1); cairo_rectangle(c, 20, 100, 100, 80); cairo_fill(c);
    cairo_set_source_rgb(c, 1, 1, 1); cairo_move_to(c, 20, 195); cairo_set_font_size(c, 24); cairo_show_text(c, "cairo on tOS");
    cairo_surface_flush(cs);
    XFlush(d);
    fprintf(log, "painted (status %s)\n", cairo_status_to_string(cairo_status(c))); fclose(log);
    for (int i = 0; i < 600; i++) { struct pollfd pf = { ConnectionNumber(d), POLLIN, 0 }; poll(&pf, 1, 100); while (XPending(d)) { XEvent e; XNextEvent(d, &e); } }
    return 0;
}
