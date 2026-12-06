# Glass in the Launchpad and Mission Control, and Get opens the App Store

## desktop | New
- The Launchpad lies on a sheet of Clear glass, and the app the pointer is on has glass under it. Mission Control has glass under the row of Spaces, a pane of glass for a new Space, and a glass capsule under the title of each window.

## appstore | New
- **Update All** now goes through every app that has an update, one after another (each asks for the password, and the list stops if one fails). Before, it started only the first.
- A page on the web can open an app's page in the App Store: the App Store comes to the front (it is not opened twice) and shows that app.

## tfire | New
- A link `tos-store:<app>` on apps.artfical.com, docs.artfical.com or tos.artfical.com opens the App Store of this system on that app's page. On the App Store's web page (apps.artfical.com), **Get** in tFire does just that. Other pages cannot use it.
- See-through colours (`rgba()`) are blended with what is behind them, the way other browsers draw them. They were drawn as if on white.

## desktop | Developers
- The web sites of tOS have the new look: apps.artfical.com is the App Store window (sidebar, featured card, rows, an app's page) and update.artfical.com, docs.artfical.com and tos.artfical.com use the same glass, type and motion. They are drawn well in tFire too. `tools/gen_apps_site.py`, `gen_home_site.py`, `gen_update_site.py` and `gen_docs_site.py` build them; `tools/gen_ani_web.py` puts their pictures on ani.artfical.com.
- Docs fixes: tables whose cells held a `|` in code had too many columns; the arrow keys did not move through the search results.
