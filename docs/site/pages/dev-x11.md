title: Windowed programs (X11, Tk)
lede: Linux programs that draw their own windows run on tOS through an X server in a tOS window. This page shows how to start it, what works, and how to write a window program with Tk, tkinter or Xlib.
---
## How it works

tOS has an X server, **Xfbdev**, in the `xorg` package. `tos-x` opens a tOS window, starts the X server inside it and runs the program you give it there. When the program ends, the window closes. The pointer, the mouse wheel and the keyboard reach the program; the window is the screen the X program sees.

```
sudo tpkg install xorg
tos-x <program> [arguments]
```

The `xorg` package brings `Xfbdev`, `tos-x` and `xkbcomp`, and the X11 client libraries.

## Tk and tkinter

Tk (the toolkit behind Tcl/Tk and Python's tkinter) is the quickest way to make a window.

```
sudo tpkg install xorg tcltk python3-tk
```

A tkinter program (`hello_tk.py`):

```
import tkinter as tk

root = tk.Tk()
root.title("tkinter on tOS")
tk.Label(root, text="Hello from tkinter on tOS", font=("fixed", 14)).pack(pady=10)
tk.Button(root, text="Click me", command=lambda: print("clicked")).pack()
entry = tk.Entry(root)
entry.pack(pady=6)
canvas = tk.Canvas(root, width=300, height=100, bg="white")
canvas.create_rectangle(10, 10, 140, 90, fill="#2040c0")
canvas.create_oval(160, 10, 290, 90, fill="#c02020")
canvas.pack()
root.mainloop()
```

```
tos-x python3 hello_tk.py
```

Buttons, entries, canvases, lists, `ttk` widgets and timers (`after`) work, and the pointer and keyboard reach X programs. For other Python versions use `python3.13-tk` and run `tos-x python3.13 ...`.

`tclsh` and `wish` (from `tcltk`) are installed too, but they currently stop with "can not find channel named stdout"; use Tk through Python until that is fixed.

## A Tcl/Tk script

The same window in Tcl (for when `wish` works):

```
label .l -text "Hello from Tk on tOS" -font fixed
button .b -text "Click me" -command {puts clicked}
pack .l .b -padx 20 -pady 10
```

Python's tkinter runs the same Tk, so use the Python form for now.

## The screen

The X screen is 1024x768. The tOS window starts at 800x560 and shows the top left of that screen, as big as the window is (a window bigger than 1024x768 shows the screen scaled up). The window can be resized and made full screen: **tos-wm**, the small window manager `tos-x` starts, keeps the program's windows as big as the part that is shown, so the program fills its window with no black around it and follows it when it changes size. Dialogs (windows that are transient for another) keep their size and are centred; menus are left alone.

tos-wm also tells the desktop what the program is: the window's title is the program's X class (Firefox's windows are class `firefox`, so the title is Firefox and the title bar and the Dock show the Firefox icon). It writes `/tmp/.tos-x.title` for that, and reads `/tmp/.tos-x.size`, which the window writes.

When the window is closed (the red button, or Close Window in the menu), the desktop writes a number to `/tmp/.tos-x.close`, and tos-wm sends the program's windows `WM_DELETE_WINDOW`: the program closes, or asks about unsaved work first. A window that does not know that message is cut off with `XKillClient`. When tos-wm does not answer within four seconds, the X server is ended, and the program with it.

## Other X programs

Any Linux X11 client built for x86-64 and glibc runs the same way: `tos-x <client>`. Programs that need extensions such as GLX or XRender may not. Programs built with [SDL 2](/tos/dev-sdl) and [Qt](/tos/dev-qt) have their own packages (`sdl2`, `qt6-base`). GTK and xterm are not in the package list yet.

## Framebuffer programs

A program that draws to the Linux framebuffer can open `/dev/fb0` and gets a tOS window of its own, with input events from `/dev/input/event0` (pointer) and `/dev/input/event1` (keyboard), as an X server does. This is the base that Xfbdev uses; Qt's `linuxfb` platform draws there too. `/dev/dri/card0` gives KMS programs the same window: see [DRM and KMS](/tos/dev-drm).

## Related

- [SDL 2](/tos/dev-sdl), [Qt](/tos/dev-qt) and [Wine](/tos/dev-wine) (Windows programs).
- [Python](/tos/dev-python) and [Linux programs](/tos/linux-programs).
- [Troubleshooting](/tos/troubleshooting) if the window does not open.
