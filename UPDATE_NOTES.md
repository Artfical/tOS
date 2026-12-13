# LibreOffice is in the App Store

## desktop | Added
- LibreOffice 7.3 (Writer, Calc, Impress, Draw and Math) is in the App Store under Work. Once it is installed each program has its own icon, with LibreOffice's own artwork, in the Dock and in Applications; a click starts it, and the window's title says which program it is.
- A page about it in the docs.

## desktop | Fixed
- Linux programs are told they run on Linux 3.17.0 (it was 3.2.0). The loader turns a library away, without saying why, when its ABI tag asks for a newer kernel, which kept Qt 5's core library (and so any Qt 5 program) from loading.
- `rt_sigtimedwait`, which `sigwait` is made of, is there: programs that wait for a signal in a thread (media players, for one) no longer end at once.
- An X program started from the Dock while another one is open takes its place cleanly (the `xorg` package's `tos-x` waits for the old program to end).
