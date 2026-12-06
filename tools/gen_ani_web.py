#!/usr/bin/env python3
"""Puts the screenshots of tOS's web sites (and of the new Launchpad and Mission Control) on the main page of ani.artfical.com.

    python3 tools/gen_ani_web.py OUT_DIR SHOTS_DIR

SHOTS_DIR: <site>-desktop.jpg, <site>-mobile.jpg and <site>-tfire.jpg for home, docs, apps, apps-app and update, and tos-handoff.jpg, tos-launchpad.jpg, tos-mission-control.jpg.
The section goes into OUT_DIR/index.html between <!--web--> and <!--/web--> (before Tokens the first time); the pictures into OUT_DIR/web/."""
import os, re, shutil, sys, time

out, src = sys.argv[1], sys.argv[2]
os.makedirs(os.path.join(out, 'web'), exist_ok=True)
for f in os.listdir(src):
    if f.endswith('.jpg'):
        shutil.copy(os.path.join(src, f), os.path.join(out, 'web', f))

SITES = [
    ('home', 'tos.artfical.com', 'The home page'),
    ('docs', 'docs.artfical.com/tos', 'The docs'),
    ('apps', 'apps.artfical.com', 'The App Store on the web'),
    ('apps-app', 'apps.artfical.com/firefox', 'An app\'s page'),
    ('update', 'update.artfical.com', 'Software Update'),
]

def fig(name, w, h, cap):
    return ('<figure><a href="web/%s.jpg"><img src="web/%s.jpg" width="%d" height="%d" alt="%s" loading="lazy"></a><figcaption>%s</figcaption></figure>'
            % (name, name, w, h, cap, cap))

parts = ['<!--web--><h2>The web</h2>'
         '<p>The sites of tOS use the same glass, the same type (Inter) and the same motion as the desktop: a press makes a control a little wider and lower (Squish) and springs back, '
         'the selection in a sidebar glides to the item you chose, and another page is a crossfade. They follow Light and Dark, Reduce Transparency, Increase Contrast and Reduce Motion. '
         'Each is shown in a browser, on a phone, and in tFire, tOS\'s own browser (drawn here by its engine; tFire has no blur, so the glass is a plain tint there). '
         'In tFire, <b>Get</b> on the App Store site opens the App Store of that system on the app\'s page.</p>']
for key, host, title in SITES:
    cells = []
    if os.path.exists(os.path.join(src, key + '-desktop.jpg')):
        cells.append(fig(key + '-desktop', 1280, 800, 'In a browser'))
    if os.path.exists(os.path.join(src, key + '-tfire.jpg')):
        cells.append(fig(key + '-tfire', 960, 640, 'In tFire'))
    if cells:
        parts.append('<h3>%s <span class="dim">%s</span></h3><div class="grid">%s</div>' % (title, host, ''.join(cells)))
        if os.path.exists(os.path.join(src, key + '-mobile.jpg')):
            parts.append('<div class="phone"><figure><a href="web/%s-mobile.jpg"><img src="web/%s-mobile.jpg" width="390" height="800" alt="%s on a phone" loading="lazy"></a><figcaption>On a phone</figcaption></figure></div>' % (key, key, title))
tos = [(n, c) for n, c in (('tos-handoff', 'Get in tFire on apps.artfical.com: the App Store of the system opens in front, on the app\'s page'),
                           ('tos-launchpad', 'Launchpad: a sheet of Clear glass, and glass under the app the pointer is on'),
                           ('tos-mission-control', 'Mission Control: glass under the Spaces, a glass pane for a new Space, and glass capsules for the titles of windows'))
       if os.path.exists(os.path.join(src, n + '.jpg'))]
if tos:
    parts.append('<h3>On the desktop</h3><div class="grid">%s</div>' % ''.join(fig(n, 1280, 720, c) for n, c in tos))
parts.append('<!--/web-->')
section = ''.join(parts)

p = os.path.join(out, 'index.html')
s = open(p, encoding='utf-8').read()
s = re.sub(r'\?v=\d+"', '"', s)                                                 # (the page puts a version on its files again below)
if '<!--web-->' in s:
    s = re.sub(r'<!--web-->.*?<!--/web-->', lambda m: section, s, flags=re.S)
else:
    s = s.replace('<h2>Tokens</h2>', section + '<h2>Tokens</h2>', 1)
VER = str(int(time.time()))
s = re.sub(r'((?:src|poster|href)=")([^"?:]+\.(?:mp4|jpg|js|css))"', lambda m: m.group(1) + m.group(2) + '?v=' + VER + '"', s)
open(p, 'w', encoding='utf-8').write(s)
css = os.path.join(out, 'style.css')
c = open(css).read()
if '.phone' not in c:
    open(css, 'a').write('\n.phone{margin-top:20px}.phone img{max-width:260px}.phone figure{display:inline-block}\n')
print('web section in', out)
