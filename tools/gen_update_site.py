#!/usr/bin/env python3
"""The style of update.artfical.com (tOS Software Update): its sheet, the tokens and the type it shares with the docs and the home page.

    tools/gen_update_site.py OUTDIR      (the server serves OUTDIR at /web)
"""
import os, shutil, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.join(HERE, '..', 'docs', 'site', 'assets')
if len(sys.argv) < 2:
    print(__doc__)
    sys.exit(1)
out = sys.argv[1]
os.makedirs(out, exist_ok=True)
shutil.copy(os.path.join(HERE, '..', 'docs', 'update', 'update.css'), os.path.join(out, 'update.css'))
shutil.copy(os.path.join(ASSETS, 'tos.css'), os.path.join(out, 'tos.css'))
shutil.copytree(os.path.join(ASSETS, 'fonts'), os.path.join(out, 'fonts'), dirs_exist_ok=True)
print('update site style in', out)
