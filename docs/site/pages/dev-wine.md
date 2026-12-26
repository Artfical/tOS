title: Wine (Windows programs)
lede: Wine 10 runs 64-bit and 32-bit Windows programs on tOS: console programs, windowed programs on the X server, sound, and .msi installers. This page shows how to install it, run a program and install a package, and what does not work.
---
## Install

```
sudo tpkg install wine
```

`wine` brings what it needs: the `xorg` package (a window is drawn on the X server: `tos-x`), `alsa-lib` (sound) and `busybox`. It is large: 90 MB to download, 295 MB unpacked. When tOS runs from the ISO its packages are in memory, so give it 3 GB or more; on an installed system they are on the disk. It needs tOS 0.9.188 or newer.

## Run a program

| To do this | Do this |
|---|---|
| Run a console program | `wine program.exe` |
| Run a windowed program | `tos-x wine program.exe` |
| Install a `.msi` package | `tos-x wine msiexec /i package.msi` |
| Install one without windows | `wine msiexec /i package.msi /qn` |
| Settings, the registry, Notepad | `winecfg`, `regedit`, `wine-notepad` (they start `tos-x` themselves) |
| Open one from Files | Double-click an `.exe` or `.msi`: it opens in a Terminal with `tos-x wine` |

`tos-x` starts the X server in a tOS window and runs the command there; the window closes when the program ends.

The first time, `wine` makes the Wine folder, `~/.wine` (or the folder in `$WINEPREFIX`): the registry and folders are copied from a ready-made one, and the Windows libraries are linked in. This takes seconds. You do not need to be root: run `wine` as your normal user. Programs see `C:` as `~/.wine/drive_c` and `Z:` as the whole tOS file system. A program that was installed is found under `C:\Program Files` (or `Program Files (x86)` for a 32-bit installer), that is `~/.wine/drive_c/Program Files`.

Every time Wine starts, it first runs its own start-up (`wineboot`: services and the registry). That takes seconds on a real computer, and minutes on a slow virtual machine.

## What is in it

| Part | Support |
|---|---|
| Programs | 64-bit and 32-bit Windows programs, with windows or in the console; `cmd`, `notepad`, `regedit`, `msiexec`, `winecfg` and the rest of Wine's own programs |
| Installers | `msiexec` and `.msi` packages (a 32-bit installer puts its files in `Program Files (x86)`) |
| Windows | Drawn on the X server (`tos-x`); fonts from Wine's own |
| Sound | Through ALSA to the sound card (`waveOut`, `PlaySound`, and what is built on them) |
| Network | Windows sockets, with events, `select` or window messages |
| Not in this package | OpenGL, Direct3D and Vulkan (so most 3D games do not start), printing, the Mono and Gecko add-ons (so .NET programs and the built-in web page control are missing) |

## What was needed in tOS

Wine asks more of the kernel than most programs, so tOS grew for it (build 634): a fault in a program (a page that is not there, a divide by zero, `int3`) reaches the program's own `SIGSEGV`, `SIGFPE`, `SIGILL` or `SIGTRAP` handler with the address and the registers, which the handler may change; the GS base (where Wine keeps a thread's data) is kept for each thread; `tgkill` signals one thread; a bound `AF_UNIX` socket's file is a socket when it is looked at (`stat`); a read-only shared mapping sees what a writable one writes, even after the file is unlinked; a program may have 512 files open; `epoll_create` and `getxattr` exist; and `SCM_RIGHTS` can send a program's standard input and output. `tools/linux-tests/wintest.c` tests these.

## Status

Tried in QEMU without hardware virtualisation, with package 10.0-5 on tOS 0.9.188, started from the ISO and installed on a disk: small 64-bit and 32-bit programs, two seconds of sound from each (recorded and measured), the 7-Zip installer (`7z2409.msi`, 32-bit) and 7-Zip packing and testing an archive. Started from the ISO also: a 32-bit window with a button and a text field, and PuTTY (32-bit), which connects to an SSH server and shows its key. The first start, which makes the Wine folder, takes one to three minutes there; a console program after that starts in five to ten seconds. It has not been tried on a real computer. A program that is not in this list may work or not: Wine itself does not run everything.

Before 0.9.183 Wine stopped while starting, most of the time. Two short messages in a row, each with a descriptor, were handed to Wine's server as one, so it dropped the connection; and a program could watch only 32 descriptors with `epoll`. `tools/linux-tests/scmorder.c` tests the first.

tOS 0.9.187 and 0.9.188 added what this package needs: 32-bit code in 64-bit programs, symbolic links and files that change their length on an installed system's disk, looking at network data without taking it (`MSG_PEEK`), and the place of the sound that is really being played.

A Wine folder made by an older package gets its 32-bit half the first time the new one runs; what you installed in it stays.

## Source and licence

Wine is under the LGPL-2.1 or later. The package carries the licence texts (and those of the libraries Wine includes: zlib, libpng, libjpeg, lcms2, libxml2, libxslt, mpg123, vkd3d and others), a `NOTICE.txt` that says how it was built, and the Wine 10.0 source tarball. Its repository: [github.com/Artfical/tpkg-wine](https://github.com/Artfical/tpkg-wine).

## Related

- [Windowed programs (X11, Tk)](/tos/dev-x11), [Qt and PyQt6](/tos/dev-qt) and [SDL 2](/tos/dev-sdl).
