# A new look: glass, motion and a Dock you can rearrange

## desktop | New
- One glass for the whole desktop: the top bar, the Dock, menus, Spotlight, the window switcher, the password sheet, tooltips, notifications and window title bars are clear glass now: what is behind shows through, bright parts are dimmed so writing stays readable, and the edge catches the light.
- The Dock is nearly clear, with the edge of the glass as its outline. Icons grow as the pointer comes near (smoothly, not in steps), and an icon jumps while its app starts.
- Drag an icon in the Dock to put it in another order; drag it out and it is taken out in a puff of smoke; drop an app from the App Store on the Trash and it is deleted (after the password), while the apps that came with tOS only leave the Dock. Settings > Desktop & Dock has Reset Dock.
- Every button gives under a press (a little wider and shorter) and springs back, in every app.
- Two sounds of tOS's own for taking an icon out of the Dock and for the Trash (they play when the interface sounds are on: the speaker in the top bar).
- A window that is taller than the room between the top bar and the Dock is made shorter: it no longer goes under the Dock.

- Drawing is smoother: the desktop draws up to 60 frames a second (it waited three times as long as a frame took before), only the rows of the screen that changed are sent to the display, glass blurs a smaller picture, and glass that has not changed is kept instead of worked out again.
- virtio-gpu: on QEMU with `-vga virtio` (and other hosts with a virtio-gpu) the desktop has a display driver of its own, with the pointer moved by the host.
- VMware SVGA II and VirtualBox VMSVGA: the pointer is the display's own when the device has one, and the desktop falls back to drawing it when not. (This is new and not yet tried on a real VMware or VirtualBox: tell us if the pointer misbehaves.)

## settings | New
- Settings > Animations: for each kind of motion (page change, selection, card press, Get button) the options side by side; point at one and a preview fades in and plays. Reduce motion makes things change with a quick fade instead of moving.

## appstore | New
- The App Store is laid out like a store: a glass sidebar with Search, Discover, Create, Work, Play, Develop, Categories and Updates; a featured card; an app's page with its developer, a Get button and a strip of facts. Get turns into a progress ring while an app installs, and into Open when it is done. Searching, categories and updates work from the sidebar.

## desktop | Developers
- Material Lab (in the launcher) shows the glass in its looks, two drops that merge and split, and the press feedback side by side; it is the test bench of the design.
- ani.artfical.com has a video of every animation and the previews. `tools/gen_ani_site.py` makes the site; `tools/ds_selftest.c` checks the spring and easing code on the host.
- The MicroPython heap is 495 MB (it pays for the code the design added, so the kernel still ends where Software Update can restart into it).
