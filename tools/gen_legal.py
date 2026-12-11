#!/usr/bin/env python3
"""The English text of tOS's terms, privacy policy and EULA, as plain text files that go into the ISO
(assets/legal/), so they can be read and accepted offline.

    python3 tools/gen_legal.py LEGAL_SITE_DIR OUT_DIR

LEGAL_SITE_DIR is the artfical.com site's legal/ folder (it has tos/terms, tos/privacy and tos/eula, each an
index.html whose text is in <span class="en"> / <span class="tr"> pairs). Only the English half is used.
Output: OUT_DIR/tos-terms.txt, tos-privacy.txt, tos-eula.txt (ASCII only, lines of at most 78 columns)."""
import html, os, re, sys, textwrap

SRC, OUT = sys.argv[1:3]
URL = 'https://artfical.com/legal/tos/%s/'
ASCII = {'\u2018': "'", '\u2019': "'", '\u201c': '"', '\u201d': '"', '\u2013': '-', '\u2014': '-', '\u2026': '...',
         '\u2022': '*', '\u00a0': ' ', '\u2192': '->', '\u00a9': '(c)', '\u00e9': 'e', '\u00fc': 'u', '\u00f6': 'o',
         '\u00e7': 'c', '\u015f': 's', '\u011f': 'g', '\u0131': 'i', '\u00e4': 'a'}


def plain(s):
    s = html.unescape(re.sub(r'<[^>]+>', '', s))
    s = ''.join(ASCII.get(c, c) for c in s)
    s = s.encode('ascii', 'replace').decode()
    return re.sub(r'\s+', ' ', s).strip()


def english(block):
    m = re.search(r'<span class="en">(.*?)</span>', block, re.S)
    return plain(m.group(1)) if m else plain(block)


def convert(name):
    t = open(os.path.join(SRC, 'tos', name, 'index.html'), encoding='utf-8').read()
    title = english(re.search(r'<h1 class="page-title">(.*?)</h1>', t, re.S).group(1))
    upd = english(re.search(r'<p class="muted">(.*?)</p>', t, re.S).group(1))
    prose = re.search(r'<div class="prose[^"]*">(.*?)</section>', t, re.S).group(1)
    out = [title, '=' * min(len(title), 78), '', upd, 'Online: ' + URL % name, '']
    for tag, body in re.findall(r'<(h2|h3|p|li)[^>]*>(.*?)</\1>', prose, re.S):
        s = english(body)
        if not s or s.endswith('All legal documents'):
            continue
        if tag == 'h2':
            out += ['', s, '-' * min(len(s), 78), '']
        elif tag == 'h3':
            out += ['', s, '']
        elif tag == 'li':
            out += textwrap.wrap(s, 76, initial_indent='* ', subsequent_indent='  ')
        else:
            out += textwrap.wrap(s, 78) + ['']
    return '\n'.join(out).rstrip() + '\n'


os.makedirs(OUT, exist_ok=True)
for name in ('terms', 'privacy', 'eula'):
    text = convert(name)
    open(os.path.join(OUT, 'tos-%s.txt' % name), 'w').write(text)
    print('tos-%s.txt: %d bytes' % (name, len(text)))
