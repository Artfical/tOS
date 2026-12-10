# A touchpad that follows your finger, and the drivers explained

## desktop | New
- A Synaptics PS/2 touchpad now works in absolute mode: the pointer is where your finger is, and a clickpad's press counts as the left button (before, a touchpad was used as an ordinary mouse, moving relatively). Its protocol follows Linux's psmouse Synaptics driver, which is GPL-2.0; the license text is in the repository next to the code. This is new and not yet tried on real hardware (QEMU has no touchpad to test it with).

## desktop | Developers
- Docs has a Drivers page: displays (Bochs VBE, virtio-gpu, VMware SVGA II), network cards, disks, USB, sound (and its limits), input, and what has no driver yet (Wi-Fi, Intel HDA sound, 3D, UEFI boot).
- The `alsa-lib` sound plugin (1.2.12-5) writes a short log to `/tmp/alsa-tos.log` when a program opens it, for diagnosing program sound. Firefox's own sound still does not start on tOS; that is being fixed.
- The MicroPython heap is 494 MB (it pays for the touchpad code, so the kernel still ends where Software Update can restart into it).
