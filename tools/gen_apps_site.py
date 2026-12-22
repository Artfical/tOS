#!/usr/bin/env python3
"""Builds apps.artfical.com, the App Store's web page: the window, the sidebar, the featured card, the rows and the app pages of tOS's App Store.

    tools/gen_apps_site.py OUTDIR [STORE_TXT] [PACKAGE_DIR] [SHOTS_DIR]

STORE_TXT    the package server's store.txt (name|title|category|icon|command|short text|screenshots|long text)
PACKAGE_DIR  the package server's folder: each package's meta.json gives the version and size
SHOTS_DIR    pictures to publish under /shots/<app>/ (copied as they are)
OUTDIR gets index.html, one page for each part of the sidebar and for each category, <app>/index.html, icons, the style sheet and script (docs/apps),
tos.css and fonts, store.txt (what tOS's App Store fetches) and apps.json. The host allows no inline style or script, so there is none.
"""
import hashlib, html, io, json, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
UI = os.path.join(HERE, '..', 'third_party', 'ui')
WHITESUR = os.path.join(HERE, '..', 'third_party', 'whitesur-icons', 'svg')
OUT = sys.argv[1]
STORE = sys.argv[2] if len(sys.argv) > 2 else '/root/tos-update/store.txt'
PKGS = sys.argv[3] if len(sys.argv) > 3 else '/root/tos-update/pkg'
SHOTS = sys.argv[4] if len(sys.argv) > 4 else None

from PIL import Image, ImageDraw, ImageFilter, ImageFont

CODES = json.load(open(os.path.join(UI, 'lucide-codes.json')))
GLYPH = {  # icon key -> (lucide glyph, top colour, bottom colour), as in tools/gen_ui_assets.py
    'appstore': ('download', (110, 200, 255), (30, 100, 240)),
    'wine': ('monitor', (170, 60, 90), (100, 20, 60)),
    'gcc': ('cpu', (110, 140, 190), (40, 60, 120)),
    'python': ('turtle', (90, 160, 230), (40, 90, 170)),
    'nodejs': ('hexagon', (130, 200, 90), (50, 130, 60)),
    'git': ('layers', (255, 130, 90), (210, 60, 40)),
    'vim': ('pencil', (110, 190, 100), (30, 120, 60)),
    'nano': ('file-text', (120, 200, 170), (30, 120, 100)), 'htop': ('activity', (120, 220, 120), (30, 130, 60)),
    'tmux': ('square-terminal', (110, 120, 140), (40, 46, 66)), 'ripgrep': ('search', (255, 170, 110), (200, 80, 40)),
    'jq': ('list', (150, 160, 230), (60, 70, 160)), 'sqlite': ('database', (110, 190, 240), (30, 90, 170)),
    'ssh': ('lock', (110, 120, 130), (40, 46, 56)), 'wget': ('download', (180, 190, 205), (90, 100, 120)),
    'curl': ('globe', (90, 200, 200), (20, 110, 130)), 'strace': ('zap', (250, 200, 90), (200, 120, 20)),
    'gdb': ('cpu', (240, 120, 120), (150, 30, 50)), 'geany': ('file-pen', (110, 200, 235), (30, 100, 160)), }
META = {   # who makes what, and the colours of an app's featured card: as in tOS's App Store (kernel/display/apps/appstore.c)
    'firefox': ('Mozilla', '#FF8A3D', '#6C2BD9'), 'wine': ('WineHQ', '#C2506B', '#4E1330'), 'gcc': ('GNU Project', '#6C8BD0', '#1B2F66'),
    'python3.13': ('Python Software Foundation', '#4C9BE8', '#1B3F8F'), 'node24': ('OpenJS Foundation', '#7BC36B', '#1F5B2E'),
    'git': ('Git Project', '#F39B6B', '#A32F23'), 'vim': ('Vim contributors', '#5FB760', '#16573A'),
    'libreoffice': ('The Document Foundation', '#4FC35A', '#0F6B1E'),
    'vlc': ('VideoLAN', '#F7A24A', '#B34A0E'),
    'nano': ('GNU Project', '#78C8AA', '#1E7864'),
    'htop': ('htop team', '#78DC78', '#1E823C'),
    'tmux': ('tmux contributors', '#6E788C', '#282E42'),
    'ripgrep': ('Andrew Gallant', '#FFAA6E', '#C85028'),
    'jq': ('jq contributors', '#96A0E6', '#3C46A0'),
    'sqlite': ('SQLite', '#6EBEF0', '#1E5AAA'),
    'openssh': ('OpenBSD Project', '#6E7882', '#282E38'),
    'wget': ('GNU Project', '#B4BECD', '#5A6478'),
    'curl': ('Daniel Stenberg', '#5AC8C8', '#146E82'),
    'strace': ('strace contributors', '#FAC85A', '#C87814'),
    'gdb': ('GNU Project', '#F07878', '#961E32'),
    'geany': ('Geany contributors', '#6EC8EC', '#1F5F94'),
}
NAV = [('Discover', 'star', '/'), ('Create', 'pen-tool', '/create/'), ('Work', 'plane', '/work/'), ('Play', 'rocket', '/play/'),
       ('Develop', 'square-terminal', '/develop/'), ('Categories', 'layout-grid', '/categories/')]
ASSETS = os.path.join(HERE, '..', 'docs', 'apps')
OWN = {'firefox': os.path.join(HERE, '..', 'third_party', 'firefox-icon', 'default128.png'),   # an app's own picture
       'libreoffice': os.path.join(HERE, '..', 'third_party', 'libreoffice-icons', 'libreoffice-startcenter.png'),
       'vlc': os.path.join(HERE, '..', 'third_party', 'vlc-icon', 'vlc.png'),
       'geany': os.path.join(HERE, '..', 'third_party', 'geany-icon', 'geany.png')}


def squircle(size):
    S = size * 4
    m = Image.new('L', (S, S), 0)
    ImageDraw.Draw(m).rounded_rectangle([0, 0, S - 1, S - 1], radius=int(S * 0.23), fill=255)
    return m.resize((size, size), Image.LANCZOS)


def drawn_icon(size, glyph, c1, c2):
    S = size * 4
    grad = Image.new('RGBA', (S, S))
    for y in range(S):
        t = y / (S - 1)
        ImageDraw.Draw(grad).line([(0, y), (S, y)], fill=tuple(int(c1[i] * (1 - t) + c2[i] * t) for i in range(3)) + (255,))
    hl = Image.new('L', (S, S), 0)
    ImageDraw.Draw(hl).ellipse([-S * 0.3, -S * 0.9, S * 1.3, S * 0.45], fill=46)
    grad = Image.composite(Image.new('RGBA', (S, S), (255, 255, 255, 255)), grad, hl)
    f = ImageFont.truetype(os.path.join(UI, 'lucide.ttf'), int(S * 0.56))
    g = Image.new('L', (S, S), 0)
    ImageDraw.Draw(g).text((S / 2, S / 2), chr(CODES[glyph]), font=f, fill=255, anchor='mm')
    grad = Image.composite(Image.new('RGBA', (S, S), (255, 255, 255, 255)), grad, g)
    grad = grad.resize((size, size), Image.LANCZOS)
    grad.putalpha(squircle(size))
    return grad


def icon(key, size=256):
    if key in OWN and os.path.exists(OWN[key]):
        return Image.open(OWN[key]).convert('RGBA').resize((size, size), Image.LANCZOS)
    svg = os.path.join(WHITESUR, key + '.svg')
    if os.path.exists(svg):
        png = subprocess.run(['rsvg-convert', '-w', str(size * 2), '-h', str(size * 2), svg], capture_output=True, check=True).stdout
        return Image.open(io.BytesIO(png)).convert('RGBA').resize((size, size), Image.LANCZOS)
    g = GLYPH.get(key, GLYPH['appstore'])
    return drawn_icon(size, *g)


def mb(n):
    return '%.1f MB' % (n / 1048576)


def apps():
    out = []
    for line in open(STORE, encoding='utf-8'):
        line = line.rstrip('\n')
        if not line or line.startswith('#'):
            continue
        f = (line.split('|') + [''] * 8)[:8]
        name, title, cat, ic, cmd, short, shots, long_ = f
        try:
            m = json.load(open(os.path.join(PKGS, name, 'meta.json')))
        except OSError:
            continue
        out.append(dict(name=name, title=title, category=cat, icon=ic, command=cmd, short=short,
                        shots=[s for s in shots.split(',') if s], text=long_ or short,
                        version=m['version'], size=m['size'], min_build=m.get('min_build', 0),
                        publisher=META.get(name, ('tOS',))[0]))
    return out



def gl(name, tone='w'):
    return f'<img class="gl" src="/ui/{name}-{tone}.svg" alt="" width="16" height="16">'


UI_ICONS = {'star': 'w', 'pen-tool': 'w', 'plane': 'w', 'rocket': 'w', 'square-terminal': 'w', 'layout-grid': 'w', 'search': 'wg', 'user-round': 'w',
            'x': 'w', 'chevron-left': 'a', 'chevron-right': 'g', 'download': 'g'}
TONES = {'w': '#ffffff', 'a': '#3c8ef5', 'g': '#8e8e93'}


def write_ui_icons(out):
    """the glyphs of the sidebar and the lists as small SVG files (white, accent, grey): a picture works in every browser, a font does not"""
    from fontTools.ttLib import TTFont
    from fontTools.pens.svgPathPen import SVGPathPen
    from fontTools.pens.transformPen import TransformPen
    f = TTFont(os.path.join(UI, 'lucide.ttf'))
    gs, cmap = f.getGlyphSet(), f.getBestCmap()
    os.makedirs(os.path.join(out, 'ui'), exist_ok=True)
    for name, tones in UI_ICONS.items():
        pen = SVGPathPen(gs)
        gs[cmap[CODES[name]]].draw(TransformPen(pen, (1, 0, 0, -1, 0, 1000)))
        for t in tones.replace('wg', 'wg'):
            if t not in TONES:
                continue
            open(os.path.join(out, 'ui', f'{name}-{t}.svg'), 'w').write(
                f'<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="0 0 1000 1000"><path fill="{TONES[t]}" d="{pen.getCommands()}"/></svg>')


def slug(t):
    return re.sub(r'[^a-z0-9]+', '-', t.lower()).strip('-') or 'x'


def section_of(a):                 # as in tOS: which part of the sidebar an app is under
    c = a['category']
    return 'Develop' if c == 'Developer' else 'Play' if c == 'Games' else 'Create' if c in ('Graphics', 'Media') else 'Work'


def get_button(a, cls=''):
    n = html.escape(a['name'])
    return (f'<a class="get{cls}" href="tos-store:{n}" role="button" data-cmd="sudo tpkg install {n}" aria-label="Get {html.escape(a["title"], quote=True)}"><span>Get</span></a>')


def row(a):
    n = html.escape(a['name'])
    return (f'<div class="row"><a class="row-icon" href="/{n}/" tabindex="-1" aria-hidden="true"><img src="/icons/{a["icon"]}.png" alt="" width="56" height="56"></a>'
            f'<div class="row-body"><a class="row-t" href="/{n}/"><b>{html.escape(a["title"])}</b><span>{html.escape(a["short"])}</span></a>{get_button(a)}</div></div>')


def empty(glyph, title, sub):
    return f'<div class="empty">{gl(glyph, "g")}<b>{html.escape(title)}</b><span>{html.escape(sub)}</span></div>'


def hero(a):
    n = html.escape(a['name'])
    return (f'<div class="hero" data-app="{n}" data-href="/{n}/"><span class="c1"></span><span class="c2"></span><span class="c3"></span>'
            f'<img class="hero-icon" src="/icons/{a["icon"]}.png" alt="" width="140" height="140">'
            f'<span class="hero-cap">{html.escape(a["category"])}</span><span class="hero-title">{html.escape(a["title"])}</span>'
            f'<span class="hero-desc">{html.escape(a["short"])}</span>'
            f'<div class="lockup"><img src="/icons/{a["icon"]}.png" alt="" width="46" height="46"><span><b><a href="/{n}/">{html.escape(a["title"])}</a></b>'
            f'<small>{html.escape(a["publisher"])}</small></span>{get_button(a)}</div></div>')


def page(title, active, body, v):
    items = ''.join(f'<a href="{h}"' + (' aria-current="page"' if n == active else '') + f'>{gl(g)}{n}</a>' for n, g, h in NAV)
    return ('<!doctype html><html lang="en"><head><meta charset="utf-8">'
            '<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">'
            '<meta name="color-scheme" content="light dark"><meta name="theme-color" content="#241d57">'
            f'<title>{html.escape(title)} · tOS App Store</title>'
            '<meta name="description" content="The App Store of tOS, on the web: the apps you can get, with a page for each.">'
            '<link rel="icon" type="image/png" href="/icons/appstore.png">'
            '<link rel="preload" href="/fonts/Inter-Regular.woff2" as="font" type="font/woff2" crossorigin>'
                        f'<link rel="stylesheet" href="/tos.css?v={v}"><link rel="stylesheet" href="/app.css?v={v}"></head><body>'
            '<a class="skip" href="#page">Skip to the page</a>'
            '<div class="stage"><div class="window"><div class="titlebar glass"><span class="lights" aria-hidden="true"><i></i><i></i><i></i></span><span class="wtitle">App Store</span><span class="tspace"></span></div>'
            '<div class="body"><aside class="side">'
            f'<label class="search">{gl("search", "w")}<input id="q" type="search" placeholder="Search" autocomplete="off" spellcheck="false" aria-label="Search the App Store"><button class="clear" type="button" aria-label="Clear">{gl("x")}</button></label>'
            f'<nav class="nav" aria-label="App Store"><span class="pill" aria-hidden="true"></span>{items}</nav>'
            f'<a class="account" href="https://tos.artfical.com"><span class="av">{gl("user-round")}</span>Get tOS</a></aside>'
            f'<main class="page" id="page">{body}</main></div></div><div class="toast" role="status" aria-live="polite"></div></div>'
            f'<script src="/app.js?v={v}"></script></body></html>')


def main():
    os.makedirs(OUT, exist_ok=True)
    lst = apps()
    icons = {a['icon'] for a in lst} | {'appstore'}
    os.makedirs(os.path.join(OUT, 'icons'), exist_ok=True)
    for k in icons:
        icon(k).save(os.path.join(OUT, 'icons', k + '.png'))
    # the style sheet, the script, the tokens and the type
    for src, dst in (('app.css', 'app.css'), ('app.js', 'app.js'), (os.path.join('..', 'site', 'assets', 'tos.css'), 'tos.css')):
        shutil.copy(os.path.join(ASSETS, src), os.path.join(OUT, dst))
    with open(os.path.join(OUT, 'app.css'), 'a') as f:        # the colours of each app's card (an inline style is not allowed on the host)
        for name, (_, top, bot) in META.items():
            f.write(f'.hero[data-app="{name}"] {{ background: {bot} linear-gradient(180deg, {top}, {bot}); }}\n')
    shutil.copytree(os.path.join(ASSETS, '..', 'site', 'assets', 'fonts'), os.path.join(OUT, 'fonts'), dirs_exist_ok=True)
    write_ui_icons(OUT)
    h = hashlib.sha1()
    for f in ('app.css', 'app.js', 'tos.css'):
        h.update(open(os.path.join(OUT, f), 'rb').read())
    v = h.hexdigest()[:8]
    if os.path.exists(os.path.join(OUT, 'style.css')):
        os.remove(os.path.join(OUT, 'style.css'))
    shutil.copy(STORE, os.path.join(OUT, 'store.txt'))
    if SHOTS and os.path.isdir(SHOTS):
        for d in os.listdir(SHOTS):
            src = os.path.join(SHOTS, d)
            if os.path.isdir(src):
                shutil.copytree(src, os.path.join(OUT, 'shots', d), dirs_exist_ok=True)

    def write(path, title, active, body, extra_css=''):
        d = os.path.join(OUT, path)
        os.makedirs(d, exist_ok=True)
        open(os.path.join(d, 'index.html'), 'w', encoding='utf-8').write(page(title, active, body, v))

    # Discover: the featured card, then the rest in two columns
    feat = next((a for a in lst if a['name'] == 'firefox'), lst[0] if lst else None)
    body = '<h1>Discover</h1>'
    if feat:
        body += hero(feat)
        body += ('<div class="sub-row"><h2>Apps We Love</h2><a class="link" href="/develop/">See All</a></div><div class="rows">'
                 + ''.join(row(a) for a in lst if a is not feat) + '</div>')
    else:
        body += empty('download', 'No apps yet.', 'Apps come from apps.artfical.com.')
    body += '<p class="note">To install, open the App Store in tOS (the blue arrow in the Dock), or choose Get here to copy the command for the Terminal.</p>'
    write('', 'Discover', 'Discover', body)
    # the parts of the sidebar
    for name, _, href in NAV[1:5]:
        mine = [a for a in lst if section_of(a) == name]
        b = f'<h1>{name}</h1>' + ('<div class="rows one">' + ''.join(row(a) for a in mine) + '</div>' if mine else empty('download', 'Nothing here yet', 'More apps arrive with the next updates.'))
        write(href.strip('/'), name, name, b)
    # categories
    cats = []
    for a in lst:
        if a['category'] not in [c for c, _ in cats]:
            cats.append((a['category'], 0))
    counts = {c: sum(1 for a in lst if a['category'] == c) for c, _ in cats}
    b = '<h1>Categories</h1>' + (''.join(
        f'<a class="cat" href="/categories/{slug(c)}/"><span><b>{html.escape(c)}</b><small>{counts[c]} app{"" if counts[c] == 1 else "s"}</small></span>{gl("chevron-right", "g")}</a>' for c, _ in cats)
        or empty('layout-grid', 'No categories yet', 'Apps are grouped here once the store has them.'))
    write('categories', 'Categories', 'Categories', b)
    for c, _ in cats:
        b = f'<a class="back" href="/categories/">{gl("chevron-left", "a")}Back</a><h1>{html.escape(c)}</h1><div class="rows one">' + ''.join(row(a) for a in lst if a['category'] == c) + '</div>'
        write('categories/' + slug(c), c, 'Categories', b)
    # an app's page
    for a in lst:
        shots = ''.join(f'<img src="{html.escape(s)}" alt="" loading="lazy">' for s in a['shots'])
        facts = [('Developer', a['publisher']), ('Category', a['category']), ('Version', a['version']), ('Size', mb(a['size'])), ('Language', 'EN')]
        b = (f'<a class="back" href="/{slug(section_of(a))}/">{gl("chevron-left", "a")}Back</a>'
             f'<div class="app-top"><img src="/icons/{a["icon"]}.png" alt="" width="120" height="120"><div><h1>{html.escape(a["title"])}</h1>'
             f'<div class="d">{html.escape(a["short"])}</div><div class="by">{html.escape(a["publisher"])}</div>{get_button(a)}</div></div>'
             '<div class="facts">' + ''.join(f'<div><small>{k}</small><b>{html.escape(v_)}</b></div>' for k, v_ in facts) + '</div>'
             + (f'<h2 class="sect">Preview</h2><div class="shots wide">{shots}</div>' if shots else '')
             + f'<h2 class="sect">Description</h2><p class="t">{html.escape(a["text"])}</p>'
             f'<h2 class="sect">What’s New</h2><p class="t">Version {html.escape(a["version"])}</p>'
             '<h2 class="sect">Information</h2><div class="info">'
             f'<div><span>Seller</span>{html.escape(a["publisher"])}</div><div><span>Category</span>{html.escape(a["category"])}</div><div><span>Size</span>{mb(a["size"])}</div>'
             + (f'<div><span>Needs</span>tOS build {a["min_build"]}</div>' if a['min_build'] else '') + '</div>'
             f'<h2 class="sect">Install</h2><p class="t">In the App Store in tOS, choose <b>Get</b>. Or in the Terminal:</p><pre>sudo tpkg install {html.escape(a["name"])}</pre>')
        write(a['name'], a['title'], section_of(a), b)
    json.dump(lst, open(os.path.join(OUT, 'apps.json'), 'w'), indent=1)
    print(len(lst), 'apps in', OUT)


main()
