---
title: Geany
lede: Geany is a fast, light editor for text and code, with syntax colours for more than fifty languages, tabs, search and replace, and a list of the functions and variables of the file.
icon: geany
---
## Install

Open the **App Store**, search for Geany and press Get, or in the Terminal:

```
sudo tpkg install geany
```

The package is about 4 MB to download (it brings the `gtk3`, `xorg` and `busybox` packages if they are missing). Once it is there, Geany has its own icon in the Dock and in Applications.

## Using it

Click the Geany icon, or give it a file:

```
geany notes.txt main.c
```

![Geany with a C file open: syntax colours, the list of functions, structs and macros on the left, and Geany's icon in the Dock](shot:geany.png)

- The **Symbols** tab on the left lists the functions, classes and variables of the file that is open; the **Documents** tab lists the open files.
- Geany colours the file by its type (C, Python, Rust, Go, shell, Markdown, HTML and many more); **Document, Set Filetype** changes it.
- **Build** compiles and runs a program with the compiler that is installed (`sudo tpkg install gcc`): the output appears in the panel under the editor.
- The settings are in `~/.config/geany`.

Like each program of the X kind, Geany opens in its own tOS window (see [Windowed programs](dev-x11)); the desktop window shows one X program at a time.

## What to know

- Geany is 2.1, built from its signed release tarball on Ubuntu 22.04, and runs on the GTK 3 of the `gtk3` package. Its source is beside the package on the server, and its licences are in `/system/pkg/geany/`.
- Closing the window with text that is not saved asks what to do with it: Cancel, Don't save or Save (with `xorg` 1.19.7-10 or newer: `sudo tpkg upgrade`).
- The first window takes a while to appear on a slow virtual machine.
- Translations, the built-in terminal (the VTE part) and the plugins of the separate Geany Plugins project are not in the package.
- There is no D-Bus here, so Geany does not open files through another running copy of itself.
