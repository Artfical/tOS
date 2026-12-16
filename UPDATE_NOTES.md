# OpenGL on the host's graphics card, and a desktop that draws only what changed

## desktop | Improved
- A terminal is drawn again row by row: when text is typed or printed only the rows whose characters changed (and the scroll bar) are drawn, instead of the whole window and the whole screen. A frame of typing went from 20 to 40 ms to 0.2 ms in QEMU without acceleration.
- When only the Dock or the top bar changes (the pointer on the Dock, an icon swelling or bouncing) only the two bands of the screen they draw in are drawn again: a frame went from about 76 ms to 16 to 57 ms.
- A changed screen is sent to the display as up to four bands of rows, instead of one rectangle from the first changed row to the last.
- A whole picture is drawn a little after the short ones to make sure nothing was left out; a kernel built with `-DTOS_GFX_VERIFY` says how many pixels that corrected (none, in the tests).
- The desktop copies and compares whole screens every frame, and the system's memory functions (`memcpy`, `memset`, `memmove`, `memcmp`) moved a byte at a time. They move a word at a time now: the wallpaper copy of a frame went from 1.3 ms to 0.2 ms, and sending a frame to the display from 3.9 ms to 2.4 ms on a Bochs display.
- On a virtio-gpu display (QEMU `-vga virtio`) a frame is sent to the host without waiting for it to be taken (the next frame is drawn meanwhile): sending a frame went from 1.1 ms to 0.4 ms. The host's answer to each frame (a fence) is kept, so that a program can know when its frame is on the screen.
- `dmesg` shows more in its `gfx:` line every two seconds: what the wallpaper, the windows, and the dock and bars cost in a frame, and how many frames were drawn the short way.

## desktop | Fixed
- The virtio-gpu driver could not start on displays whose registers sit above 4 GB (QEMU's virtio-vga puts them at 56 TB): it fell back to the Bochs registers every time. The kernel maps device memory at any physical address now, so the virtio-gpu display (and its own pointer) is used.

## kernel | Added
- OpenGL on the graphics card of the host: with a virtio-gpu that the host renders with virgl (QEMU `-device virtio-vga-gl`), programs open `/dev/dri/renderD128` and Mesa's virgl driver draws on the host's card (`gltest-gpu` shows `GL_RENDERER virgl`). tOS answers the virtio-gpu DRM calls Mesa makes and describes the card under `/sys` the way Linux does. Without that card programs use Mesa's software renderer as before.
- The kernel can send virgl commands of its own (textures, shaders, drawing); nothing uses them yet.

## kernel | Fixed
- A symbolic link made in the root file system no longer changes the permissions of the file it points to.

## packages | Added
- `mesa` 23.2: OpenGL 4.5, OpenGL ES 3.2 and EGL for programs, with Mesa's software renderer (llvmpipe) and the virgl driver. `gltest` and `gltest-x` draw a triangle (without and with a window), `gltest-gpu` draws it on the host's card, `mesa-run` runs a program with Mesa. A page about it in the docs.
