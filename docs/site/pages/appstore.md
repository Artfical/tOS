title: App Store
lede: The App Store installs apps with one click. It shows what the package server offers in a glass sidebar and a page of featured apps, gives each app a page of its own, and keeps your apps up to date.
icon: appstore
---
## Opening it

Click the App Store icon in the Dock (the blue arrow into a tray). The list loads from update.artfical.com, and each app has an icon, a line about it, its category, version and size. While the list loads the page says "Looking for apps...".

![The App Store on the Discover page: a glass sidebar, a featured card for Firefox, and rows of apps with Get buttons](shot:appstore-list.png)

## Finding your way around

The glass sidebar on the left has **Search** at the top, then:

- **Discover**: a featured card for Firefox, and under it **Apps We Love**, rows of apps in two columns. **See All** opens the whole list.
- **Create**, **Work**, **Play** and **Develop**: the apps of each kind.
- **Categories**: every category with the number of apps in it. Click one to see its apps.
- **Updates**: the apps that have a newer version (with **Update All**), and below them the ones that are up to date.

At the bottom is your **Account**. Type in **Search** to find an app by its name, what it does, its category or its developer; the page then shows "Results for" what you typed, and the small cross in the field clears it. A page change is a quick crossfade, and the pill in the sidebar glides to the item you chose (Settings, Animations lets you pick other motions; Reduce motion makes it a fade).

## On the web

[apps.artfical.com](https://apps.artfical.com) is the same store as a web page, laid out like the App Store window: the same sidebar, the featured card, the rows and the app pages. A web page cannot install anything, so **Get** there copies the command (`sudo tpkg install <name>`) for you to paste in the Terminal in tOS.

## An app's page

Click an app to open its page. **Back** (top left) returns to the list. The page shows the app's name and developer, a **Get** button, a strip of facts (developer, category, version, size, language), a **Preview** with screenshots from apps.artfical.com, a **Description**, **What's New** with the version, and **Information** (seller, category and size). An app you have installed also has **Remove** next to its button.

## Getting an app

1. Click **Get** on the app, in a row, on the featured card or on its page.
2. tOS asks for your password, because installing changes the system. In the live session there is no password: press Enter.

   ![The password sheet over the App Store: "App Store wants to make changes. Type your password to allow this."](shot:appstore-password.png)

3. **Get** turns into a progress ring while the app downloads and unpacks. Apps the app needs (for Firefox: GTK 3, the X server and a few libraries) are installed first.
4. When it is done the button says **Open**, and the app's icon is in the Dock (for the apps that have a window of their own, such as Firefox). **Open** starts the app; command-line apps open in a Terminal window.

![Firefox installed: the button says Open and Firefox is in the Dock](shot:appstore-installed.png)

**Update** replaces **Open** when the server has a newer version than yours. Updates are in the **Updates** page, where **Update All** goes through them one after another (each one asks for the password, and the list stops if an update fails).

## Removing an app

Open the app's page and click **Remove** (tOS asks for the password), or take it out the way you would on the desktop: drag its Dock icon onto the **Trash**, and tOS asks for the password and removes the app. The apps that came with tOS only leave the Dock when you drag them out. See [The desktop](desktop) for the Dock.

## The same thing in the Terminal

The App Store runs the same installer as `tpkg`: what it installs is under `/system/pkg/<name>`, signed by the package server and checked (SHA-256 and signature) before anything is unpacked. `sudo tpkg install firefox` does the same as **Get** on Firefox, and `sudo tpkg remove firefox` the same as **Remove**.

## Firefox

Firefox ESR 153 is in the store as an app of its own: tabs, the address bar, bookmarks, JavaScript. It runs in a window of the desktop (GTK 3 on the X server, `tos-x`) with its own name and icon, which fills its window and follows it when it is resized or made full screen. Once it is installed its icon is in the Dock: click it to start Firefox. Your profile is in `~/.tos-firefox`. The package is `firefox` (its build is in the tOS repository: `tools/firefox/mozconfig` and `.github/workflows/firefox.yml`; the packages are on GitHub as Artfical/tpkg-firefox). Things to know:

- The first start takes a while, and the machine needs at least 3 GB of memory to install it and 2 GB to run it.
- The sandbox is off for now (tOS has no seccomp or namespaces yet), so open only sites you trust.
- Sound goes through ALSA and the sound card tOS has an AC97 driver for; see [Sound for programs](dev-sound) for what it needs.

## For developers: what is in the store

The store's list is the file `store.txt` of the package server (served at apps.artfical.com/store.txt and at update.artfical.com/pkg/api/store; the App Store tries the first, then the second): one line per app, `name|title|category|icon|command|short text|screenshots|long text`. An app is a normal tpkg package (see [Creating packages](tpkg-creating)); a line in that file makes it show up. Screenshots are plain JPEG or PNG pictures at addresses on apps.artfical.com (`/shots/<app>/`). `tools/gen_apps_site.py` builds the web page from the same list.
