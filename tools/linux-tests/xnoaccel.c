/* Switches the X pointer's acceleration off (1:1), so that moving it by differences lands exactly where tOS means. tos-x runs it. */
#include <X11/Xlib.h>
int main(void)
{
    Display *d = XOpenDisplay(0);
    if (!d) return 1;
    XChangePointerControl(d, True, True, 1, 1, 0);
    XSync(d, False);
    XCloseDisplay(d);
    return 0;
}
