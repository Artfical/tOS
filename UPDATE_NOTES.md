# VLC and LibreOffice in the App Store, and newer security libraries

## desktop | Added
- VLC 3.0 is in the App Store under Play: it plays almost any audio or video file in its own window, with its own icon in the Dock and in Applications.
- LibreOffice 7.3 (Writer, Calc, Impress, Draw and Math) is in the App Store under Work. Each program has its own icon, with LibreOffice's own artwork, in the Dock and in Applications; its window's title says which program it is, and its toolbars fit the window.
- Docs pages about both.

## desktop | Fixed
- A program that runs in an X window follows the size of its window at once: the window manager tells it its size again whenever the window changes, and puts it back if it sets another size itself. Toolbars that did not fit (LibreOffice's) now fit and fold into the `»` menu.
- An X program started from the Dock while another one is open takes its place cleanly (the `xorg` package's `tos-x` waits for the old program to end).

## system | Fixed
- Linux programs are told they run on Linux 3.17.0 (it was 3.2.0). The loader turns a library away, without saying why, when its ABI tag asks for a newer kernel, which kept Qt 5's core library (and so any Qt 5 program) from loading.
- `rt_sigtimedwait`, which `sigwait` is made of, is there: programs that wait for a signal in a thread (media players, for one) no longer end at once.
- `futex` knows `FUTEX_WAKE_OP` (and `FUTEX_WAKE_BITSET`): a program that wakes a thread with it is not left waiting for ever. Qt 5 programs showed a black window because of this.

## packages | Updated
- `openssl` 3.5.10 (LTS) and `openssl-dev`, and `zlib` and `zlib-dev` 1.3.2: the old ones no longer got security fixes.
- `node` 8.17 is gone from the store (Node 22 and 24 are there); `vlc` is 3.0.24.
