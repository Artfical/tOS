---
title: LibreOffice
lede: LibreOffice 7.3 on tOS: Writer for documents, Calc for spreadsheets, Impress for presentations, Draw for drawings and Math for formulas. It opens and saves Word, Excel and PowerPoint files and the open document formats, and exports PDF.
icon: libreoffice_writer, libreoffice_calc, libreoffice_impress, libreoffice_draw, libreoffice_math
---
## Install

Open the **App Store**, search for LibreOffice and press Get, or in the Terminal:

```
sudo tpkg install libreoffice
```

The package is about 170 MB to download and 460 MB installed (it brings the `xorg` and `busybox` packages if they are missing). Once it is there, each program has its own icon in the Dock and in Applications.

## The programs

| Program | Command | For |
|---|---|---|
| ![](icon:libreoffice_writer) Writer | `lowriter` | letters, reports, `.docx` and `.odt` files |
| ![](icon:libreoffice_calc) Calc | `localc` | spreadsheets, `.xlsx` and `.ods` files |
| ![](icon:libreoffice_impress) Impress | `loimpress` | presentations, `.pptx` and `.odp` files |
| ![](icon:libreoffice_draw) Draw | `lodraw` | drawings and diagrams |
| ![](icon:libreoffice_math) Math | `lomath` | formulas |

`soffice` opens the Start Center. A file name after the command opens that file: `lowriter report.docx`.

![Writer](shot:libreoffice-writer.png)

![Calc](shot:libreoffice-calc.png)

![Impress](shot:libreoffice-impress.png)

![Draw](shot:libreoffice-draw.png)

![Math](shot:libreoffice-math.png)

## Converting without a window

```
lowriter --headless --convert-to pdf --outdir /tmp /tmp/report.odt
```

turns a document into a PDF without opening a window. The first start makes the settings in `~/.config/.tos-libreoffice`; the launcher does that on its own. (The Terminal's own shell has no `>`: to write a text file for it, install `bash` first.)

## What to know

- Each program opens in its own tOS window (an X server runs inside it, see [Windowed programs](dev-x11)). The desktop window shows one X program at a time: opening a second one from the Dock closes the first (save your work first).
- The first start takes a while on a small virtual machine; later starts are faster.
- Printing and Java-based features (Base's built-in database) are not there; there is no CUPS and no Java on tOS.
- The package is LibreOffice 7.3.7 as built for Ubuntu 22.04, unchanged but for the folder it looks its files in. Its licences and the list of what it is made of are in `/system/pkg/libreoffice/licenses` and `PACKAGES.txt`. The icons are LibreOffice's own.
