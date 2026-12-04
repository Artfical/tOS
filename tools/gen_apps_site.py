#!/usr/bin/env python3
"""Builds apps.artfical.com, the App Store's web page: the same list and app pages as tOS's App Store.

    tools/gen_apps_site.py OUTDIR [STORE_TXT] [PACKAGE_DIR] [SHOTS_DIR]

STORE_TXT    the package server's store.txt (name|title|category|icon|command|short text|screenshots|long text)
PACKAGE_DIR  the package server's folder: each package's meta.json gives the version and size
SHOTS_DIR    pictures to publish under /shots/<app>/ (copied as they are)
OUTDIR gets index.html, <app>/index.html, icons, style.css, store.txt (what tOS's App Store fetches) and apps.json.
"""
import html, io, json, os, shutil, subprocess, sys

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
}
OWN = {'firefox': os.path.join(HERE, '..', 'third_party', 'firefox-icon', 'default128.png')}   # an app's own picture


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


def icon(key, size=128):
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
                        version=m['version'], size=m['size'], min_build=m.get('min_build', 0)))
    return out


CSS = '''
:root{--bg:#fff;--card:#f2f2f5;--line:#d9d9de;--text:#1d1d1f;--dim:#6e6e73;--accent:#3c8ef5}
@media (prefers-color-scheme:dark){:root{--bg:#1e1f25;--card:#2a2b33;--line:#3a3c46;--text:#f2f3f5;--dim:#a1a4ae;--accent:#4d9bff}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text);font:15px/1.5 Inter,-apple-system,system-ui,"Segoe UI",sans-serif}
main{max-width:860px;margin:0 auto;padding:32px 24px 64px}
header{display:flex;align-items:center;gap:16px;padding-bottom:18px;border-bottom:1px solid var(--line)}
header img{width:56px;height:56px}
h1{font-size:28px;line-height:1.1;margin:0}
.sub{color:var(--dim);margin:4px 0 0}
a{color:inherit;text-decoration:none}
.row{display:flex;align-items:center;gap:16px;padding:12px 8px;border-bottom:1px solid var(--line);border-radius:10px}
.row:hover{background:var(--card)}
.row img{width:56px;height:56px;flex:none}
.row .t{flex:1;min-width:0}
.row b{display:block;font-weight:600}
.row span{display:block;color:var(--dim);font-size:14px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.row small{color:var(--dim);font-size:12px}
.btn{display:inline-block;background:var(--accent);color:#fff;border-radius:7px;padding:5px 22px;font-weight:600;font-size:14px}
.back{color:var(--accent);display:inline-block;margin-bottom:18px}
.top{display:flex;gap:20px;align-items:flex-start}
.top img{width:96px;height:96px}
.top h1{margin-top:4px}
pre{background:var(--card);border-radius:8px;padding:12px 14px;overflow:auto;font:14px/1.4 "JetBrains Mono",ui-monospace,monospace}
.shots{display:grid;gap:14px;margin-top:22px}
.shots img{width:100%;max-width:720px;border-radius:8px;border:1px solid var(--line);display:block}
.note{color:var(--dim);font-size:13px;margin-top:28px}
'''


def page(title, body, depth=0):
    root = '../' * depth
    return ('<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">'
            f'<title>{html.escape(title)}</title><link rel="stylesheet" href="{root}style.css"></head><body><main>{body}</main></body></html>')


def main():
    os.makedirs(OUT, exist_ok=True)
    lst = apps()
    icons = {a['icon'] for a in lst} | {'appstore'}
    os.makedirs(os.path.join(OUT, 'icons'), exist_ok=True)
    for k in icons:
        icon(k).save(os.path.join(OUT, 'icons', k + '.png'))
    open(os.path.join(OUT, 'style.css'), 'w').write(CSS)
    shutil.copy(STORE, os.path.join(OUT, 'store.txt'))
    if SHOTS and os.path.isdir(SHOTS):
        for d in os.listdir(SHOTS):
            src = os.path.join(SHOTS, d)
            if os.path.isdir(src):
                shutil.copytree(src, os.path.join(OUT, 'shots', d), dirs_exist_ok=True)
    rows = ''.join(
        f'<a class="row" href="{a["name"]}/"><img src="icons/{a["icon"]}.png" alt=""><div class="t"><b>{html.escape(a["title"])}</b>'
        f'<span>{html.escape(a["short"])}</span><small>{html.escape(a["category"])} · {html.escape(a["version"])} · {mb(a["size"])}</small></div>'
        f'<div class="btn">Get</div></a>' for a in lst)
    head = ('<header><img src="icons/appstore.png" alt=""><div><h1>App Store</h1><p class="sub">Apps for tOS · '
            '<a href="https://tos.artfical.com" style="color:var(--accent)">tos.artfical.com</a></p></div></header>')
    open(os.path.join(OUT, 'index.html'), 'w').write(page('App Store · tOS', head + rows + '<p class="note">Open the App Store in tOS (the blue arrow in the Dock) to install with one click, or type the command shown on an app\'s page in the Terminal.</p>'))
    for a in lst:
        d = os.path.join(OUT, a['name'])
        os.makedirs(d, exist_ok=True)
        shots = ''.join(f'<img src="{html.escape(s)}" alt="" loading="lazy">' for s in a['shots'])
        body = (f'<a class="back" href="../">‹ All apps</a><div class="top"><img src="../icons/{a["icon"]}.png" alt=""><div>'
                f'<h1>{html.escape(a["title"])}</h1><p class="sub">{html.escape(a["category"])} · version {html.escape(a["version"])} · {mb(a["size"])}'
                + (f' · needs tOS build {a["min_build"]}' if a['min_build'] else '') + '</p></div></div>'
                f'<p>{html.escape(a["text"])}</p><h3>Install</h3><p>In the App Store, click <b>Get</b>. Or in the Terminal:</p>'
                f'<pre>sudo tpkg install {html.escape(a["name"])}</pre>' + (f'<div class="shots">{shots}</div>' if shots else ''))
        open(os.path.join(d, 'index.html'), 'w').write(page(a['title'] + ' · tOS App Store', body, 1))
    json.dump(lst, open(os.path.join(OUT, 'apps.json'), 'w'), indent=1)
    print(len(lst), 'apps in', OUT)


main()
