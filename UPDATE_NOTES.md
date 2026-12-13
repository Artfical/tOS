# A faster desktop on virtual displays

## desktop | Improved
- The desktop copies and compares whole screens every frame, and the system's memory functions (`memcpy`, `memset`, `memmove`, `memcmp`) moved a byte at a time. They move a word at a time now: the wallpaper copy of a frame went from 1.3 ms to 0.2 ms, and sending a frame to the display from 3.9 ms to 2.4 ms on a Bochs display.
- On a virtio-gpu display (QEMU `-vga virtio`) a frame is sent to the host without waiting for it to be taken (the next frame is drawn meanwhile): sending a frame went from 1.1 ms to 0.4 ms. The host's answer to each frame (a fence) is kept, so that a program can know when its frame is on the screen.
- `dmesg` shows more in its `gfx:` line every two seconds: what the wallpaper, the windows, and the dock and bars cost in a frame.

## desktop | Fixed
- The virtio-gpu driver could not start on displays whose registers sit above 4 GB (QEMU's virtio-vga puts them at 56 TB): it fell back to the Bochs registers every time. The kernel maps device memory at any physical address now, so the virtio-gpu display (and its own pointer) is used.
