# Colours in X programs, and GTK 3 comes to life

## terminal | Fixed
- Windowed Linux programs (`tos-x`): the X server took the screen for a black and white one, because `/dev/fb0` told it the wrong visual type. Everything that draws through X's RENDER extension (Cairo, GTK, Qt's Cairo-like parts) came out black. Now the screen is a 24-bit colour one and RENDER draws in colour.

## terminal | Developers
- GTK 3 (with GLib, Cairo, Pango and the X11 libraries under it) now runs on tOS: a window with a menu bar, a text entry, a combo box, a check button, a button, a text view with Turkish letters and a timer is drawn and keeps running. Still open: pop-up menus do not show, and MIT-SHM must be switched off (`Xfbdev -extension MIT-SHM`), because pictures sent through shared memory arrive blank. The GTK packages are not published yet.
- New tests in `tools/linux-tests`: `cairox.c` (Xlib and Cairo, RENDER fills, a 32-bit window), `pixtest.c` (pixman alone), `xtree.c` lists X's windows and extensions, `xrt.c` times a round trip to the X server.
