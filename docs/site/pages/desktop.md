title: The desktop
lede: The tOS desktop has a top bar, a dock, windows you can drag and resize, a launcher, a Trash and notifications. This page explains each part and how to use it.
icon: launcher, trash
---
![The tOS desktop](shot:desktop.png)

## The top bar

The bar along the top of the screen shows, from the left: the system menu, then the name of the app you are working in with its menus (for example **Desktop**, **File**, **Window**), and on the right the status icons, the search icon and the **clock** with the date. Click the clock to open the **Notification Centre** (see [Notifications](/tos/notifications)).

The menus change with the app you are in.

## The dock

The dock at the bottom holds the apps you use most: the **Launcher**, **Files**, **Terminal**, **tFire**, **Notepad** and others, ending with the **Trash**. A small dot under an app means it is running. Click an app to start it or to bring it to the front.

![The dock, with dots under the running apps](shot:dock_indicators.png)

- **Magnification:** icons grow when the pointer passes over them. Turn it off in Settings, Desktop & Dock.
- **Open-app indicators:** the dots can be turned off in the same place.
- **Hover:** point at an icon to see its name.

## ![](icon:launcher) The Launcher

The first icon in the dock opens the **Launcher**: every app in one grid. Click an app to open it. Click anywhere else to close the Launcher.

![The Launcher](shot:launcher.png)

## Windows

Every window has a title bar with three round buttons at the top left (close, minimise, zoom) and the title in the middle.

| To do this | Do this |
|---|---|
| Move a window | Drag its title bar |
| Resize a window | Drag the bottom-right corner |
| Bring a window to the front | Click it |
| Minimise a window | Click the minimise button. It shrinks into the dock |
| Close a window | Click the close button |

![A window above the dock](shot:window_above_dock.png)

![Minimising a window into the dock](video:genie.mp4)

## Keeping a window on top

Right-click a window's title bar and choose **Pin (always on top)** to keep it above the other windows; choose **Pin** again (it reads *Unpin*) to let it go back to normal. The same menu has **Minimize** and **Close**, and the **Window** menu in the top bar has **Pin** too. A pinned window still belongs to its Space.

## The desktop itself

The desktop shows the wallpaper and the files you drop there. **Right-click** an empty part of the desktop for a menu:

- **New Folder** and **New File** (a new file opens straight in Notepad)
- **Open Files** and **Open Terminal**
- **About This Computer**
- **Change Background**
- **Refresh Desktop**

Change the wallpaper and the dock in **Settings**, Desktop & Dock: the choices are *Dusk*, *Ocean*, *Graphite* and a *Picture* of your own. See [Settings](/tos/settings).

## Dragging and dropping

Files can be dragged between apps. Drag a file out of a **Files** window onto the desktop to leave it there, onto an app window to open it there (a text file onto Notepad, a picture onto the Image Viewer, a page onto tFire), or onto the **Trash** to delete it.

![Dragging a file out of Files onto the desktop](shot:drag_desktop.png)

![Dragging two files together after selecting both](shot:drag_multiselect.png)

![A file dropped onto Notepad opens in it](shot:drag_notepad.png)

![A page dropped onto tFire opens in the browser](shot:drag_tfire.png)

![A picture dropped onto the Image Viewer](shot:drag_viewer.png)

![Dragging files and dropping them in the Trash](video:drag-drop.mp4)

## ![](icon:trash) The Trash

Files you delete from Files go to the **Trash** at the end of the dock. The Trash is a folder you can open: click it to see what is in it, and **Empty Trash** to delete it all for good.

![A file dragged onto the Trash](shot:drag_trash.png)

![Inside the Trash, with Empty Trash at the top](shot:drag_trash_contents.png)

## Keyboard

Most things can be done from the keyboard too. In Files, the arrow keys move between files and Shift extends the selection; in Notepad there are shortcuts for Find, Replace and Go to line (see [Notepad, Paint and viewers](/tos/productivity)). In the Terminal you type commands. **Ctrl+C** stops a program that is running in the Terminal.

Ctrl+Up (or F3) shows Mission Control, Ctrl+Left and Ctrl+Right change the Space, Ctrl+Space searches and Alt+Tab switches windows: see [Spaces and Mission Control](/tos/spaces).

## Notification Centre

Click the clock in the top bar to open the **Notification Centre**: the date, **Do Not Disturb**, quick settings (**Dark/Light** and **Sound on/Muted**) and your notifications, with **Clear all**.

## Sound

tOS plays short sounds when you open or close a window and when you click a menu or a dock icon. Click the **speaker** in the top bar to mute or unmute them (it dims when muted), or use `beep off` and `beep on` in the Terminal. See [Audio](/tos/audio).

## Changing the screen size

The desktop starts at 1280x720. Settings, Displays lists the sizes your display supports: 1024x768, 1280x720, 1366x768, 1600x900 and 1920x1080.

## Displays and drawing

The desktop is drawn by the processor (there is no 3D acceleration), up to 60 frames a second; only the rows of the screen that changed are sent to the display. tOS has drivers for the displays virtual machines give it:

| Display | What tOS does |
|---|---|
| QEMU `-vga std`, VirtualBox VBoxVGA | A VBE framebuffer; the pointer is drawn by tOS |
| QEMU `-vga virtio` (virtio-gpu) | A 2D display of its own: changed rectangles are sent to the host, and the pointer is moved by the host |
| VMware SVGA II, VirtualBox VMSVGA | A framebuffer with updates; the pointer is the display's own when the device has one (not yet tried on real VMware or VirtualBox) |

When only the contents of the top window change (a terminal printing, an app's clock ticking) only that window is drawn again, and in a terminal only the rows whose characters changed, with its scroll bar. When only the Dock or the top bar change (the pointer moving over the Dock, an icon swelling or bouncing) only the two bands of the screen they draw in are drawn again. Anything else (a menu, a panel, a window moving, a notification) draws the whole picture as before, and a whole picture is drawn a little after each short one to make sure nothing was left out. A terminal frame costs about 0.2 ms this way instead of 20 to 40 ms in QEMU without acceleration.

On a virtual machine whose host gives the display 3D (QEMU `-device virtio-vga-gl`) a window that is dragged is put on the screen by the host's graphics card: when the drag begins three pictures are made (the screen under the window, the window with its shadow, the bars) and sent to the card once, and each frame of the drag only says where the window is. A frame of the drag costs the processor about 0.05 ms instead of 80 to 100 ms in QEMU without acceleration; when the drag ends a whole picture is drawn the usual way. Other displays, and real machines, draw a dragged window the usual way.

The log (`dmesg`) shows `gfx:` lines every two seconds while the desktop draws, with what a frame costs.

## Next

[The apps](/tos/apps) lists everything the desktop comes with, and [Files](/tos/files-app) explains the file manager.

## Glass

The top bar, the Dock, menus, Spotlight, the window switcher, the password sheet, tooltips, notifications, window title bars, the Launchpad (a sheet of glass for the apps) and Mission Control (glass under the Spaces, and under the title of each window) are made of one clear glass: what is behind them shows through, bright parts are dimmed so the writing stays readable, and the edge catches the light. **Reduce Transparency** turns glass into an opaque surface and **Increase Contrast** gives it an outline.

## Rearranging the Dock

- **Drag an icon** to put it in another order: a gap opens where it would land. The order is kept.
- **Drag an icon out** of the Dock to take it out; it goes in a puff of smoke. Apps are still in the launcher.
- **Drop an app that came from the App Store on the Trash** to delete it (tOS asks for the password). The apps that came with tOS only leave the Dock.
- **Settings > Desktop & Dock > Reset Dock** brings back the icons you took out and the original order.
- Icons grow as the pointer comes near, and an icon jumps while its app starts.

Taking an icon out of the Dock and putting something in the Trash have sounds of their own; they play when the interface sounds are on (the speaker in the top bar).
