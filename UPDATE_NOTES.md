# Firefox in the Dock, in a window that fits

## firefox | New
- Firefox has its own name and icon: the window's title is Firefox (not "Linux program"), the title bar and the Dock show the Firefox logo, and once it is installed its icon waits in the Dock: click it to start. From the App Store, **Open** starts it without a Terminal window in the way.
- Firefox (and every X program) fills its window: no black at the sides, and the window can be resized or made full screen. The X screen is 1024x768 now; a bigger window shows it scaled up.

## terminal | New
- tos-wm, a small window manager that `tos-x` starts (in the xorg package, 1.19.7-4): it keeps the program's windows as big as the desktop window, centres dialogs, and tells the desktop the program's name and icon.

## terminal | Fixed
- GTK 3 programs show their arrows, check marks and the file chooser's pictures: the new `gtk-data` package has the icon theme and the MIME database (`gtk3` brings it).
- Firefox no longer closes its tabs: a program that reads two messages at once now gets the files that came with both (Firefox sends a descriptor along with its messages).
- Open files: tOS allowed 128 at a time in all, now 768 (Firefox keeps hundreds, every shared memory is one).
- `libffi`, `pcre2` and `expat` no longer pull in GCC: installing Firefox is 47 MB smaller.

## terminal | Developers
- Documentation: Windowed programs (X11) and GTK programs say how the window, tos-wm and the icons work.
- `tools/tos-wm.c` is the window manager; the Linux window (`/dev/fb0`) writes its size to `/tmp/.tos-x.size` and reads the title from `/tmp/.tos-x.title`.
