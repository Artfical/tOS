# Linux programs close politely, files that never got closed, and packages that bring everything they need

## desktop | Improved
- Closing the window of a Linux program asks the program first, as other systems do: Geany, LibreOffice and the like ask about work that is not saved (Cancel, Don't save, Save). A program that does not answer is ended. Needs the `xorg` package 1.19.7-10: `sudo tpkg upgrade`.

## desktop | Fixed
- Geany and VLC have their icon in the Dock and in Applications once they are installed, and their name and icon on their window; **Open** in the App Store starts them without a Terminal in front.
- A program whose window was closed ends. It kept running unseen, and held its memory, until another one was started.
- One mouse arrow in the window of a Linux program: a second one stayed in the middle until the pointer was moved, and menus showed an X.
- The corners of windows, sheets and the App Store's messages have their shadow all the way round: small light triangles showed there.

## kernel | Fixed
- A shell script's `echo text > file` never closed the file. After about 760 of them (all scripts together, while they ran) no program could open a file any more.
- Two programs that used the file system at the same moment could take the same slot of a table; now and then a file could not be written, and an installation stopped with "could not write".

## packages | Fixed
- `tpkg` and the App Store read the whole list of what a package needs. A long line was cut: `gtk3` was installed without its icons and `xcb-util`, and `qt6-base` could not be installed.
- A download that fails is tried again after a pause (1, 2, 4, 8 seconds), a damaged one is downloaded once more, and the message says what the server answered.
- What the App Store does while it installs is in the serial log.

## packages | Improved
- `xorg` 1.19.7-10: tos-wm asks a program to close (`WM_DELETE_WINDOW`) leaves the arrow to the desktop, and keeps dialogs in front: VLC's first question was hidden behind its window, and VLC seemed to hang.

## tools | Added
- `tools/linux-tests/fsrace.sh`: four writers at once, for the file system.
