title: GTK 3 programs
lede: GTK 3 runs on tOS, on the X server in a tOS window. This page shows how to install it, how to write a window program with it, and what does not work yet.
icon: terminal
---
## Install and run

```
sudo tpkg install gtk3 gcc pkgconf
```

`gtk3` brings GTK 3.24 with GLib 2.80, Cairo, Pango, HarfBuzz, GdkPixbuf and the X11 libraries under them, and the X server (`xorg`). Build a program and start it with `tos-x`:

```
gcc hello.c -o hello $(pkg-config --cflags --libs gtk+-3.0)
tos-x ./hello
```

`tools/linux-tests/gtkdemo.c` in the tOS repository is a program with a menu bar and its pop-up menu, a text entry, a combo box, a check button, a button, a text view and a timer.

## What works

Windows, the menu bar and pop-up menus, combo boxes and their lists, buttons, check boxes, text entry (also Turkish letters), text views, timers, the keyboard and the pointer.

## What does not work yet

- The first window takes a minute to appear on a slow virtual machine.
- Icons and the MIME database come from the `gtk-data` package (the Adwaita icon theme in PNG sizes and the shared MIME database; `gtk3` brings it and `tos-x` puts it on `XDG_DATA_DIRS`): arrows, check marks and the file chooser's pictures are there.
- No accessibility bridge and no D-Bus. The file chooser and drag and drop are untried.
- The X server's own pointer is drawn next to the desktop's.

## Next

[Windowed programs](/tos/dev-x11) explains `tos-x`, and [Linux programs: what tOS provides](/tos/dev-linux) lists what the kernel gives them.
