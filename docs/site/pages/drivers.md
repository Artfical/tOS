title: Drivers
lede: tOS finds the hardware of the machine it runs on by itself. Most of what it is tested on is what virtual machines provide; this page says what has a driver, what the driver does, and what has none yet.
icon: settings
---
## Displays

The desktop is drawn by the processor (there is no 3D acceleration), up to 60 frames a second, and only the rows of the screen that changed are sent to the display.

| Display | Driver |
|---|---|
| QEMU `-vga std`, VirtualBox VBoxVGA | A Bochs VBE framebuffer; tOS draws the pointer itself |
| QEMU `-vga virtio` (virtio-gpu) | A 2D display of its own: the desktop draws into memory and sends the changed rectangles to the host without waiting for it (a frame is sent while the next one is drawn), and the host moves the pointer. It works also when the firmware puts the display's registers above 4 GB, as QEMU's does |
| VMware SVGA II, VirtualBox VMSVGA | A framebuffer with FIFO updates; the pointer is the display's own when the device has one. This is new and not yet tried on a real VMware or VirtualBox: if the pointer misbehaves there, tell us (the log shows `svga:` lines) |

While the desktop draws, the log (`dmesg`) gets a `gfx:` line every two seconds with what a frame costs. Screen sizes are in Settings, Displays.

## Network cards

virtio-net, Intel E1000, RTL8139, PCnet and NE2000, with tOS's own network stack (Ethernet, IPv4 and IPv6, TCP, UDP, TLS, DHCP, DNS and more). See [Networking](networking). There is no Wi-Fi driver yet.

## Disks

AHCI, ATA, NVMe, virtio-blk and virtio-scsi, USB storage, and a RAM disk. File systems are listed on [Files, disks and users](filesystems).

## USB

UHCI, OHCI, EHCI and xHCI host controllers, for keyboards, mice and storage.

## Sound

Sound Blaster 16 and Intel AC97 (in QEMU: `-device AC97` or `-soundhw sb16`; in VirtualBox choose ICH AC97; in VMware set the sound card to AC97). Programs play through `/dev/dsp`, and ALSA programs (such as Firefox) through the `alsa-lib` package's plugin, which makes the ALSA `default` device play through `/dev/dsp`. System sounds (the beeps and the Dock's own sounds) use the same card.

Firefox's own sound is not reliable yet: the plugin and the card work, but Firefox's audio stream sometimes starts late and sometimes not at all (being investigated). There is no recording, and no driver for Intel HDA sound cards (most PCs) yet. `soundinfo` in the Terminal says which card tOS found. See [Sound for programs](dev-sound).

## Input

PS/2 keyboards and mice, and a Synaptics PS/2 touchpad in absolute mode: the pointer is where your finger is, including clickpads (their press counts as the left button). ALPS and Elantech touchpads are detected and used as ordinary relative mice for now, and a TrackPoint is detected. USB keyboards and mice work too.

The touchpad support is new and has not been tried on real hardware yet (QEMU has no touchpad to test it with). Its protocol follows Linux's psmouse Synaptics driver, which is GPL-2.0; the license text is in the repository next to the code (`kernel/drivers/input/LICENSE-GPL-2.0`).

## What is not there

- Wi-Fi (no wireless driver yet; a wired card or a virtual machine's network works)
- Intel HDA sound, and recording sound
- 3D acceleration: the desktop is drawn by the processor. A program can use the host's graphics card through virtio-gpu with virgl (`/dev/dri/renderD128`, see [OpenGL and EGL](dev-opengl)); elsewhere Mesa's software renderer is used. The `mesa` package (see [OpenGL and EGL](dev-opengl)) gives programs OpenGL and EGL with Mesa's software renderer
- Booting is BIOS only for now (no UEFI yet)
