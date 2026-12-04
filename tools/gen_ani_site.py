#!/usr/bin/env python3
"""ani.artfical.com: the tOS design system's animations and material, as a static page.

    python3 tools/gen_ani_site.py OUT_DIR SHOTS_DIR

SHOTS_DIR holds the PNG screenshots of the Material Lab (light.png, dark.png, ...) and material-lab.mp4, as made by a QEMU
run. This is the first preview, not the full catalog."""
import os, shutil, subprocess, sys

out, src = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)

SHOTS = [
    ("light", "Light", "The four looks of the glass: Frosted, Regular, Clear, Tinted."),
    ("dark", "Dark", ""),
    ("tinted", "Tinted", ""),
    ("clear", "Clear", ""),
    ("light-reduce-transparency", "Light, Reduce Transparency", "Glass turns into an opaque surface; the shadow stays."),
    ("dark-reduce-transparency", "Dark, Reduce Transparency", ""),
    ("light-increase-contrast", "Light, Increase Contrast", "Edges get a border."),
    ("dark-increase-contrast", "Dark, Increase Contrast", ""),
]
for name, _, _ in SHOTS:   # the window only, as a JPEG
    subprocess.check_call(["convert", os.path.join(src, name + ".png"), "-crop", "960x520+90+60", "+repage", "-quality", "86",
                           os.path.join(out, name + ".jpg")])
shutil.copy(os.path.join(src, "material-lab.mp4"), os.path.join(out, "material-lab.mp4"))

TOKENS = [  # measured by tools/ds_selftest.c on the same fixed-point code the kernel runs
    ("spring snappy", "stiffness 500, damping 40, mass 1", "settles in 405 ms, overshoot 0.1%"),
    ("spring smooth", "stiffness 170, damping 26, mass 1", "settles in 730 ms, no overshoot"),
    ("spring bouncy", "stiffness 300, damping 18, mass 1", "settles in 804 ms, overshoot 14.6%"),
    ("ease-out", "cubic-bezier(0.23, 1, 0.32, 1)", "y(0.25) = 0.775, the same as the CSS reference"),
    ("ease-in-out", "cubic-bezier(0.77, 0, 0.175, 1)", "y(0.5) = 0.596"),
    ("duration base", "200 ms in, 120 ms out", "an exit is 60% of its entrance"),
    ("press scale", "0.97", "not final: chosen from the four prototypes"),
]

PROBLEMS = [
    "Clear glass in Light mode over a dark backdrop: the label is dark on dark and hard to read. Clear needs a light label (or a dimming layer) when what is under it is dark.",
    "The glass blur is computed on every draw. Under QEMU without KVM a frame of the lab takes about 0.4 to 0.6 s, so the video below is a slideshow of what a real machine would play smoothly. It needs a cache of the blurred backdrop; it has not been profiled on KVM yet.",
    "Button sizes, spring constants and colours are tOS's own values, not measured from macOS 26. They are marked tunable in the code.",
]

def fig(name, title, note):
    return ('<figure><a href="%s.jpg"><img src="%s.jpg" width="960" height="520" alt="%s" loading="lazy"></a>'
            '<figcaption><b>%s</b>%s</figcaption></figure>') % (name, name, title, title, (" &mdash; " + note) if note else "")

html = """<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>tOS animations</title><link rel="stylesheet" href="style.css"></head>
<body><main>
<h1>tOS animations</h1>
<p class="sub">The motion and the glass material of the tOS design system. This is a first preview of the Material Lab, not the full catalog yet:
the catalog will list every animation with its trigger, beats, easing or spring, duration and token, and a release will not ship an animation that is not on it.</p>

<h2>Material Lab</h2>
<p>Four looks of the one glass material (blur, saturation, edge lensing, a specular rim that follows the light, adaptive tint), two drops that merge and split, and four ways a button can answer a press.
Screenshots and the video come from tOS running in QEMU.</p>
<video src="material-lab.mp4" controls muted playsinline preload="metadata" width="1280" height="720"></video>
<p class="note">The video shows the four press feedbacks (hold and release each button), the two drops merging and splitting, and the light following the pointer.
It is a slideshow of about 4 frames a second: see "Known problems".</p>

<h2>Modes</h2>
<div class="grid">%s</div>

<h2>Tokens</h2>
<table><thead><tr><th>Token</th><th>Value</th><th>Measured</th></tr></thead><tbody>%s</tbody></table>
<p class="note">The springs and easings are measured on the same integer code the kernel runs (<code>kernel/display/ds.c</code>); the values themselves are tOS's own and tunable.
Where a value comes from a real site (regards.design records), the link is next to it in the catalog.</p>

<h2>Known problems</h2>
<ul>%s</ul>
<p class="note">Updated with every build. Not an Apple product: no Apple fonts, icons or sounds are used.</p>
</main></body></html>
""" % ("".join(fig(*s) for s in SHOTS),
       "".join("<tr><td>%s</td><td><code>%s</code></td><td>%s</td></tr>" % t for t in TOKENS),
       "".join("<li>%s</li>" % p for p in PROBLEMS))
open(os.path.join(out, "index.html"), "w").write(html)

open(os.path.join(out, "style.css"), "w").write("""
:root{color-scheme:light dark;--bg:#f5f5f7;--fg:#1d1d1f;--dim:#6e6e73;--line:#0000001f}
@media (prefers-color-scheme:dark){:root{--bg:#101014;--fg:#f5f5f7;--dim:#a1a1a6;--line:#ffffff24}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.55 Inter,system-ui,sans-serif}
main{max-width:1040px;margin:0 auto;padding:48px 20px 80px}
h1{font-size:40px;letter-spacing:-.02em;margin:0 0 8px}
h2{font-size:24px;letter-spacing:-.015em;margin:48px 0 12px}
.sub{color:var(--dim);max-width:65ch;margin:0 0 8px}
.note{color:var(--dim);font-size:14px;max-width:70ch}
video,img{max-width:100%;height:auto;border-radius:12px;box-shadow:0 0 0 1px var(--line),0 12px 32px #0003;display:block}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(440px,1fr));gap:20px}
figure{margin:0}figcaption{font-size:14px;color:var(--dim);margin-top:8px}figcaption b{color:var(--fg)}
table{width:100%;border-collapse:collapse;font-size:15px}
th,td{text-align:left;padding:8px 10px;border-bottom:1px solid var(--line);vertical-align:top}
code{font:13px ui-monospace,Menlo,monospace}
li{margin:6px 0;max-width:75ch}
@media (max-width:520px){.grid{grid-template-columns:1fr}}
""")
print("ani site:", out)
