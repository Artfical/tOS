# App Store and Firefox

## appstore | New
- The App Store: an icon in the Dock opens a list of apps (Firefox, Wine, GCC, Python, Node.js, Git, Vim). Each has its icon, a short text, its version and size; click one for its page with a longer description and screenshots. **Get** installs it (it asks for your password; none in the live session) with a progress strip, **Open** starts it, **Update** installs a newer version, **Remove** takes it away.
- The apps are the packages of update.artfical.com: the same signed, checked installer as `sudo tpkg install`.
- apps.artfical.com is the same App Store as a web page (list, app pages with screenshots, the install command); tOS fetches its list and screenshots from there.

![The App Store: Firefox, Wine, GCC, Python, Node.js, Git and Vim](docs/screenshots/appstore-list.png)

## firefox | New
- Firefox ESR 153.8 runs on tOS (get it from the App Store, or `sudo tpkg install firefox`, then `firefox`): tabs, the address bar, pages, the toolbar and its menus. The sandbox is off and there is no sound yet.
- New packages: firefox 153.8.0esr and alsa-lib 1.2.12.

![Firefox on tOS, showing example.org](docs/screenshots/firefox-example.png)

## terminal | Fixed
- Programs with many threads start: tOS allowed 96 threads in all, now 320 (Firefox alone uses dozens).
- Programs find the network: `/etc/resolv.conf` and `/etc/hosts` are written by the system (a normal user could not create them, so no program resolved names), and `recvmmsg` exists now.
- Programs can ask for their own stack (`pthread_getattr_np`): `sched_getaffinity` takes a thread's number, and `/proc/PID/maps` is no longer cut off after 8 KB.
- Passing many files between programs over a socket (SCM_RIGHTS): up to 64 in one message instead of 8.
- New Linux calls: `readahead`, `sendfile` (programs fall back to read and write), `sendmmsg`, `getpriority`, `setpriority`, `ioprio_get`, `ioprio_set`.

## terminal | Developers
- Documentation: App Store. The server's `store.txt` (`/pkg/api/store`) says which packages are apps. `tools/firefox/mozconfig` and `.github/workflows/firefox.yml` build Firefox on GitHub Actions.
- The screenshot and recording scripts know the Dock's new icon positions.
- A fault that kills a 64-bit program is now written to the serial log with its address and the program's memory regions.
