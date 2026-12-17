# Dragging a window on the graphics card, and a test for the apps

## desktop | Improved
- On a virtual machine whose host renders 3D (QEMU `-device virtio-vga-gl`), a window that is dragged is put on the screen by the host's graphics card. When the drag begins the screen under the window, the window with its shadow and the bars are sent to the card once; each frame of the drag is a few quads sent without waiting, so it costs the processor about 0.05 ms where it cost 80 to 100 ms. When the drag ends (or anything else changes) the desktop draws a whole picture the usual way. Other displays and real machines are unchanged.

## kernel | Added
- The kernel's own use of the card (`vgl`): a context, textures, shaders and quads, with frames sent to the host and shown without waiting for either.

## tools | Added
- `tools/app-smoke.py` boots tOS, opens each app of the Dock and checks that it shows a window and that the kernel logs no fault.

## tools | Fixed
- `tools/qemu_drive.py` logs in through the current Recovery screens again (the screenshot and animation scripts use it).
