# Geany and VLC in the Dock, and packages that bring everything they need

## desktop | Fixed
- Geany and VLC have their icon in the Dock and in Applications once they are installed, and their name and icon on their window; **Open** in the App Store starts them without a Terminal in front.
- Closing the window of a Linux program ends the program: it kept running unseen, and held its memory, until another one was started.
- A second mouse arrow no longer stays in the middle of a Linux program's window until the pointer is moved over it.
- The corners of windows, sheets and the App Store's messages have their shadow all the way round: small light triangles showed there.

## packages | Fixed
- `tpkg` and the App Store read the whole list of what a package needs. A long line was cut: `gtk3` was installed without its icons and `xcb-util`, and `qt6-base` could not be installed.
- What the App Store does while it installs is in the kernel's log.
