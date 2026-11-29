# Pointer for windowed Linux programs, and GTK 3 progress

## terminal | Fixed
- Windowed Linux programs (`tos-x`): the pointer position now reaches the X server (it only took relative motion before and ignored where the pointer was); the window reports the position and a small patch to the X server's evdev driver (`tools/xorg-evdev-abs.patch`) takes it. Clicks land where the pointer is.
- The screen of the X server is a 24-bit colour one (the visual type was reported wrongly), so drawing through RENDER (Cairo, GTK) shows colour instead of black.

## terminal | Developers
- GTK 3 draws its window on tOS (menu bar, entry, combo box, check button, text view, timer). Open: pointer clicks do not reach GTK yet (menus and pop-ups do not open), and MIT-SHM has to be off (`tools/tos-x-noshm.sh`). The GTK packages and the patched X server are not published yet.
- New tests: `xev.c` logs the pointer and key events a window gets, `xnoaccel.c` switches the pointer's acceleration off.
