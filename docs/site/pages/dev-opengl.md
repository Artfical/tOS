---
title: OpenGL and EGL (Mesa)
lede: tOS has no 3D hardware acceleration yet, but the mesa package gives programs OpenGL 4.5, OpenGL ES 3.2 and EGL anyway: Mesa's software renderer (llvmpipe) draws with the processor.
icon: settings
---
## Install

```
sudo tpkg install mesa
```

The package is about 70 MB to download and 220 MB installed. It brings the `xorg`, `xcb-libs` and `xlibs` packages if they are missing (for programs that draw in a window).

## Try it

```
gltest
```

draws a triangle with OpenGL ES 2 without a window, reads the pixels back and says what drew it (`GL_RENDERER llvmpipe`). With a window:

```
gltest-x 20
```

opens a tOS window (the X server of the [windowed programs](dev-x11) page) with a turning triangle, and closes it after 20 seconds.

## Running your own program

```
mesa-run ./myprogram
```

runs a program with Mesa's libraries and settings. In a shell script, `. mesa-env` does the same for the commands after it. What it sets:

| Variable | Value | Meaning |
|---|---|---|
| `LD_LIBRARY_PATH` | Mesa's `lib` folder, then the X libraries | where `libEGL`, `libGLESv2`, `libGL` are |
| `LIBGL_ALWAYS_SOFTWARE` | `1` | no hardware driver: llvmpipe |
| `LP_NUM_THREADS` | `1` | threads llvmpipe draws with (set it higher for more of the processor) |
| `LP_NATIVE_VECTOR_WIDTH` | `128` | llvmpipe uses SSE (tOS saves the SSE registers, not the wider AVX ones) |
| `EGL_PLATFORM` | `x11` or `surfaceless` | where EGL draws: a window of the X server, or no window at all (pbuffers and frame buffer objects) |

A program asks EGL for a display (`eglGetPlatformDisplay`), a configuration, a surface and a context, as on any Linux. Programs written for desktop OpenGL (`libGL`) and for OpenGL ES (`libGLESv2`) both work. The Mesa libraries are in `/system/pkg/mesa/lib`.

## What to know

- It is software rendering: the processor does what a graphics card would do, so a heavy scene is slow, most of all on a small virtual machine. The desktop itself does not use it.
- The programs of this page were tried with EGL. GLX (`glxgears` and the like) needs an X server with the GLX extension, which tOS's Xfbdev does not have; programs that can use EGL should.
- OpenGL through the graphics card of the host (virgl) works for programs that draw with EGL on GBM: start QEMU with `-device virtio-vga-gl -display egl-headless,rendernode=...` (or any display with OpenGL), and `gltest-gpu` draws a triangle on the host's graphics card (`GL_RENDERER virgl`). It uses the render node `/dev/dri/renderD128` and the PCI description Mesa looks for under `/sys` (vendor and device ids, which tOS makes up for the card). Without that card the node says "no such device" and programs use llvmpipe, as before.
- The desktop and X programs do not use the card yet; only a program that opens the render node itself does.
