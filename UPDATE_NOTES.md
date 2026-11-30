# GTK 3 on tOS

## terminal | New
- GTK 3 runs: `sudo tpkg install gtk3` (with GLib, Cairo, Pango, HarfBuzz and the X11 libraries), then `tos-x ./program`. Menus and their pop-ups, combo boxes, buttons, check boxes, text entries and text views work; the pointer and the keyboard reach the program.
- New packages: gtk3 3.24.43, xlibs (Xfixes, Xi, Xrandr, Xcursor, Xinerama, Xdamage, Xcomposite, Xtst) and libpng 1.6.44.

## terminal | Fixed
- X programs (`tos-x`) see where the pointer is: the X server only took relative motion and ignored the absolute position the window reports, so clicks landed in the middle of the screen. The xorg package (1.19.7-2) has a small patch to the server's evdev driver for it.
- `tos-x` starts the server with MIT-SHM off (pictures sent through shared memory arrived blank) and waits until the server is up.
- Drawing through RENDER (Cairo, GTK) shows colour (build 657 fixed the screen's visual type).

## terminal | Developers
- Documentation: GTK 3 programs, and the list of Linux features. Tests in `tools/linux-tests`: `gtkdemo.c`, `cairox.c`, `xev.c`, `xi2.c`, `pixtest.c`, `xtree.c`, `xrt.c`; `tools/gtk-build.sh` builds the GTK stack.
