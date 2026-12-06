#!/usr/bin/env python3
"""Builds the tOS home page (tos.artfical.com) from docs/home.

    tools/gen_home_site.py OUTDIR

docs/home/index.html, home.css, home.js, img/   the page
docs/site/assets/tos.css and fonts/            the tokens and the type, the same ones the docs use
"""
import os, shutil, sys

HERE = os.path.dirname(os.path.abspath(__file__))
HOME = os.path.join(HERE, '..', 'docs', 'home')
ASSETS = os.path.join(HERE, '..', 'docs', 'site', 'assets')

if len(sys.argv) < 2:
    print(__doc__)
    sys.exit(1)
out = sys.argv[1]
os.makedirs(out, exist_ok=True)
for f in ('index.html', 'home.css', 'home.js'):
    shutil.copy(os.path.join(HOME, f), os.path.join(out, f))
shutil.copy(os.path.join(ASSETS, 'tos.css'), os.path.join(out, 'tos.css'))
shutil.copytree(os.path.join(HOME, 'img'), os.path.join(out, 'img'), dirs_exist_ok=True)
shutil.copytree(os.path.join(ASSETS, 'fonts'), os.path.join(out, 'fonts'), dirs_exist_ok=True)
print('home page in', out)
