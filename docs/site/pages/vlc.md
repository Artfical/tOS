---
title: VLC media player
lede: VLC 3.0 on tOS plays almost any audio or video file, with its own window and the full VLC interface.
icon: vlc
---
## Install

Open the **App Store**, search for VLC and press Get, or in the Terminal:

```
sudo tpkg install vlc
```

The package is about 135 MB to download and 380 MB installed (it brings the `xorg`, `alsa-lib`, `fonts-dejavu` and `busybox` packages if they are missing). Once it is there, VLC has its own icon in the Dock and in Applications.

## Using it

Click the VLC icon, or give it a file:

```
vlc song.wav
```

![VLC playing a file](shot:vlc.png)

- `vlc` opens the window; `cvlc file` plays without one (it ends with Ctrl+C).
- Sound goes through the sound card of tOS (the `alsa-lib` package); see [Drivers](drivers) for what is supported.
- Each program of the X kind opens in its own tOS window (see [Windowed programs](dev-x11)). The desktop window shows one X program at a time: opening a second one from the Dock closes the first.

## What to know

- Video decoding is done by the processor (there is no graphics acceleration on tOS), so large videos may play slowly on a small virtual machine.
- The first start takes a while; later starts are faster.
- The package is VLC 3.0.24, built from the release tarball on Ubuntu 22.04, with the Ubuntu libraries (Qt 5, ffmpeg and others) beside it. Its licences and the list of what it is made of are in `/system/pkg/vlc/licenses` and `PACKAGES.txt`.
