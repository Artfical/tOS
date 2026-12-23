# Geany, dragging windows on the graphics card, and a sturdier Linux layer

## packages | Added
- `geany` 2.1: a fast, light editor for text and code with syntax colours, tabs, search, a symbol list and a Build menu, in a window of its own (GTK 3). In the App Store under Developer, with its own icon in the Dock; a page about it in the docs.

## desktop | Improved
- On a virtual machine whose host renders 3D (QEMU `-device virtio-vga-gl`), a window that is dragged is put on the screen by the host's graphics card. When the drag begins the screen under the window, the window with its shadow and the bars are sent to the card once; each frame of the drag is a few quads sent without waiting, so it costs the processor about 0.05 ms where it cost 80 to 100 ms. When the drag ends (or anything else changes) the desktop draws a whole picture the usual way. Other displays and real machines are unchanged.

## kernel | Added
- The kernel's own use of the card (`vgl`): a context, textures, shaders and quads, with frames sent to the host and shown without waiting for either.

## kernel | Improved
- A program file of 8 MB or more (a browser, an editor made with Electron) is read once: the processes that run it, and the helper processes it starts again from the same file, map the same pages, and a page that is written to gets a copy of its own on the first write. A 224 MB program that was copied whole for each helper process no longer runs the memory out.

## kernel | Fixed
- `abort()` in a 64-bit program stopped the whole system with a kernel panic (the stack dump that follows it read a 64-bit stack through a 32-bit address). The program now ends with signal 6 as it should.
- `execve("/proc/self/exe")` starts the program's own file: a browser starts its helper processes this way, and they stopped with "No such file".
- `/proc/self/task`, `/proc/PID/task/TID` and `/proc/PID/fd/N` can be looked at (`stat`, `readdir`): the link count of the task folder is 2 plus the threads, a trailing `/` is accepted, and the folder of a thread that has ended is gone. Chromium (Electron, Chrome) checks all of these before it starts a helper process, and stopped on each.

## tools | Added
- `tools/app-smoke.py` opens each app of the Dock and checks that it shows a window and that the kernel logs no fault.

## tools | Fixed
- `tools/qemu_drive.py` logs in through the current Recovery screens again (the screenshot and animation scripts use it).
