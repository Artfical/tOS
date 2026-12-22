# Geany in the App Store, shared program pages, and the /proc folders that browsers look at

## packages | Added
- `geany` 2.1: a fast, light editor for text and code with syntax colours, tabs, search, a symbol list and a Build menu, in a window of its own (GTK 3). In the App Store under Developer, with its own icon in the Dock; a page about it in the docs.

## kernel | Improved
- A program file of 8 MB or more (a browser, an editor made with Electron) is read once: the processes that run it, and the helper processes it starts again from the same file, map the same pages, and a page that is written to gets a copy of its own on the first write. A 224 MB program that was copied whole for each helper process no longer runs the memory out.

## kernel | Fixed
- `abort()` in a 64-bit program stopped the whole system with a kernel panic (the stack dump that follows it read a 64-bit stack through a 32-bit address). The program now ends with signal 6 as it should.
- `execve("/proc/self/exe")` starts the program's own file: a browser starts its helper processes this way, and they stopped with "No such file".
- `/proc/self/task`, `/proc/PID/task/TID` and `/proc/PID/fd/N` can be looked at (`stat`, `readdir`): the link count of the task folder is 2 plus the threads, a trailing `/` is accepted, and the folder of a thread that has ended is gone. Chromium (Electron, Chrome) checks all of these before it starts a helper process, and stopped on each.

## tools | Added
- `tools/app-smoke.py` opens each app of the Dock and checks that it shows a window and that the kernel logs no fault.
