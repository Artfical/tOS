title: App Store
lede: The App Store installs apps with one click: a list of what the package server offers, a page for each app with a description and screenshots, and a button to get it, open it or update it.
icon: settings
---
## Opening it

Click the App Store icon in the Dock (the blue arrow into a tray). The list loads from update.artfical.com: each app shows its icon, a line about it, its category, version and size.

## Getting an app

1. Click **Get** on the app (or open its page first with a click on the row: the page has a longer description and screenshots from apps.artfical.com).
2. tOS asks for your password, because installing changes the system. In the live session there is no password: press Enter.
3. A strip along the bottom shows what is happening: the download with its percentage, then unpacking. Apps the app needs (for Firefox: GTK 3, the X server and a few libraries) are installed first.
4. When it is done the button says **Open**. **Open** starts the app (command-line apps open in a Terminal window).

**Update** appears when the server has a newer version than yours. **Remove** is on the app's page. **Refresh** (top right) asks the server again.

## The same thing in the Terminal

The App Store runs the same installer as `tpkg`: what it installs is under `/system/pkg/<name>`, signed by the package server and checked (SHA-256 and signature) before anything is unpacked. `sudo tpkg install firefox` does the same as **Get** on Firefox.

## Firefox

Firefox ESR 153 is in the store as an app of its own: tabs, the address bar, bookmarks, JavaScript. It runs in a window of the desktop (GTK 3 on the X server, `tos-x`) with its own name and icon, which fills its window and follows it when it is resized or made full screen. Once it is installed its icon is in the Dock: click it to start Firefox. Your profile is in `~/.tos-firefox`. The package is `firefox` (its build is in the tOS repository: `tools/firefox/mozconfig` and `.github/workflows/firefox.yml`; the packages are on GitHub as Artfical/tpkg-firefox). Things to know:

- The first start takes a while, and the machine needs at least 3 GB of memory to install it and 2 GB to run it.
- The sandbox is off for now (tOS has no seccomp or namespaces yet), so open only sites you trust.
- Sound does not work yet: tOS has no ALSA devices. The library is installed so that Firefox starts.

## For developers: what is in the store

The store's list is the file `store.txt` of the package server (served at apps.artfical.com/store.txt and at update.artfical.com/pkg/api/store; the App Store tries the first, then the second): one line per app, `name|title|category|icon|command|short text|screenshots|long text`. An app is a normal tpkg package (see [Creating packages](tpkg-creating)); a line in that file makes it show up. Screenshots are plain JPEG or PNG pictures at addresses on apps.artfical.com (`/shots/<app>/`). `tools/gen_apps_site.py` builds the web page from the same list.

## How the store is laid out

On the left is a glass sidebar with **Search** and **Discover**, **Create**, **Work**, **Play**, **Develop**, **Categories** and **Updates**. Discover opens with a featured card and rows of apps. Click an app for its page: its developer, a **Get** button and a strip of facts (developer, category, version, size, language), previews and a description. While an app installs, **Get** turns into a progress ring, and into **Open** when it is done. Type in **Search** to find an app by its name, what it does, its category or its developer.
