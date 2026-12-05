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
for v in ("material-lab.mp4", "material-lab-slow.mp4"):
    shutil.copy(os.path.join(src, v), os.path.join(out, v))
if os.path.isdir(os.path.join(src, "demos")):
    os.makedirs(os.path.join(out, "demos"), exist_ok=True)
    for f in os.listdir(os.path.join(src, "demos")):
        if f.endswith((".mp4", ".jpg")):
            shutil.copy(os.path.join(src, "demos", f), os.path.join(out, "demos", f))
if os.path.isdir(os.path.join(src, "appstore")):          # the App Store's videos and pages, beside the rest (no page of their own)
    os.makedirs(os.path.join(out, "appstore"), exist_ok=True)
    for f in os.listdir(os.path.join(src, "appstore")):
        if f.endswith((".mp4", ".jpg")):
            shutil.copy(os.path.join(src, "appstore", f), os.path.join(out, "appstore", f))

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
    "The glass is still slow under QEMU without KVM: a draw of the lab takes about 70 to 140 ms (it was 300 to 600 ms before the blurred backdrop was kept between draws), so the desktop shows 2 to 3 pictures a second there. That is why the video is recorded in capture mode (below) and not from the screen in real time. It has not been profiled on KVM or on real hardware yet.",
    "The press animation is small by design (a spring of about 100 ms, 3% of the size), so it is easy to miss at 1x: use the 0.25x video.",
    "Button sizes, spring constants and colours are tOS's own values, not measured from macOS 26. They are marked tunable in the code.",
    "Found and fixed while making this page: Clear glass had unreadable labels over bright parts of the backdrop (it now darkens bright parts, by up to 59%, and its labels are light), and Reduce Transparency in Dark mode showed the Light mode's white (the kept backdrop did not know the colour had changed).",
]

# the App Store: the animations still being chosen, a short video of each variant (and a 0.25x one), and the pages
GROUPS = [
    ("page", "Page change", "When another page opens: the old page leaves in 132 ms, the new one comes in over 220 ms.",
     [("crossfade", "Crossfade, the new page rises 10 px"), ("push", "Push: the new page slides in from the right"), ("rise", "Rise: a longer rise, 28 px"), ("instant", "Instant")]),
    ("side", "Sidebar selection", "The highlight that marks where you are.",
     [("glide", "Glide: one spring"), ("stretch", "Stretch: the leading edge is fast, the other follows"), ("instant", "Instant")]),
    ("hero", "Featured card, pressed", "Press and hold, then let go.",
     [("squish", "Squish: wider and shorter"), ("dip", "Dip: smaller, 0.97"), ("lift", "Lift: bigger, with a shadow")]),
    ("get", "Get button, installing", "A pretend install of 1.2 s (no network), to show the button's states.",
     [("ring", "Ring: the capsule becomes a progress ring"), ("fill", "Fill: the capsule fills from the left"), ("spinner", "Spinner: the label is replaced by a spinner")]),
]
APPSHOTS = [("as-discover", "Discover"), ("as-develop", "Develop"), ("as-categories", "Categories"), ("as-updates", "Updates"), ("as-search", "Search"), ("as-app", "An app's page")]

def appstore_section():
    d = os.path.join(src, "appstore")
    if not os.path.isdir(d):
        return ""
    out = ['<h2>App Store</h2><p>The tOS App Store laid out as the Mac App Store is (sidebar with Search, Discover, Create, Work, Play, Develop, Categories, Updates; a featured card; an app\'s page with its developer, a Get button and a strip of facts). '
           'It uses the Clear glass and the Squish press chosen in the Material Lab. Below, each animation still to be chosen, in every variant it has. Every frame is one step of 1/60 s of the app\'s own clock, as above.</p>']
    shots = [n for n, _ in APPSHOTS if os.path.exists(os.path.join(d, n + ".jpg"))]
    if shots:
        out.append('<div class="grid">' + "".join('<figure><a href="appstore/%s.jpg"><img src="appstore/%s.jpg" width="1280" height="720" alt="%s" loading="lazy"></a><figcaption><b>%s</b></figcaption></figure>' % (n, n, t, t) for n, t in APPSHOTS if n in shots) + "</div>")
    for gid, title, note, variants in GROUPS:
        cells = []
        for i, (vid, label) in enumerate(variants):
            f = "%s-%d" % (gid, i)
            if not os.path.exists(os.path.join(d, f + ".mp4")):
                continue
            slow = os.path.exists(os.path.join(d, f + "-slow.mp4"))
            cells.append('<figure><video class="auto" src="appstore/%s.mp4" controls muted playsinline loop preload="metadata" width="1280" height="720"></video>'
                         '<figcaption><b>%s</b> &mdash; %s <span class="dim">(%s)</span></figcaption>%s</figure>' % (
                             f + ("-slow" if slow else ""), "ABCD"[i], label, "0.25x" if slow else "1x",
                             ('<details><summary>1x</summary><video src="appstore/%s.mp4" controls muted playsinline loop preload="none" width="1280" height="720"></video></details>' % f) if slow else ""))
        if cells:
            out.append('<h3>%s</h3><p class="note">%s</p><div class="vids">%s</div>' % (title, note, "".join(cells)))
    return "".join(out)

# the previews: what System Settings > Animations plays under the pointer, one clean video each (src/demos/demo-<animation>-<variant>.mp4)
PREVIEWS = [("page", "Page change", ["Crossfade", "Push", "Rise", "Instant"]), ("select", "Selection", ["Glide", "Stretch", "Instant"]),
            ("card", "Card press", ["Squish", "Dip", "Lift"]), ("get", "Get button", ["Ring", "Fill", "Spinner"])]

def previews_section():
    d = os.path.join(src, "demos")
    if not os.path.isdir(d):
        return ""
    out = ['<h2>Previews</h2><p>What System Settings &rsaquo; Animations plays when the pointer is over an option. Point at one to play it (tap on a phone). '
           'The movements are a little larger than in the real thing so they show in a small box.</p>']
    shots = [f for f in ("settings-animations", "settings-hover-push", "settings-hover-stretch") if os.path.exists(os.path.join(d, f + ".jpg"))]
    if shots:
        out.append('<div class="grid">' + "".join('<figure><a href="demos/%s.jpg"><img src="demos/%s.jpg" width="820" height="574" alt="System Settings, Animations" loading="lazy"></a></figure>' % (f, f) for f in shots) + "</div>")
    for an, title, names in PREVIEWS:
        cells = []
        for nm in names:
            f = "demo-%s-%s" % (an, nm.lower())
            if os.path.exists(os.path.join(d, f + ".mp4")):
                cells.append('<figure><video class="hv" src="demos/%s.mp4" poster="demos/%s.jpg" muted loop playsinline preload="metadata" width="660" height="420"></video><figcaption><b>%s</b></figcaption></figure>' % (f, f, nm))
        if cells:
            out.append('<h3>%s</h3><div class="vids">%s</div>' % (title, "".join(cells)))
    return "".join(out)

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
<p>Four looks of the one glass material (Clear is the one picked so far) (blur, saturation, edge lensing, a specular rim that follows the light, adaptive tint), two drops that merge and split, and four ways a button can answer a press.
Screenshots and the video come from tOS running in QEMU.</p>
<div class="vids">
<figure><video src="material-lab.mp4" controls muted playsinline loop preload="metadata" width="980" height="570"></video><figcaption><b>1x</b> &mdash; 60 frames a second</figcaption></figure>
<figure><video src="material-lab-slow.mp4" controls muted playsinline loop preload="metadata" width="980" height="570"></video><figcaption><b>0.25x</b> &mdash; slow motion</figcaption></figure>
</div>
<p class="note">Hold and release of each of the four buttons (Dip, Deep, Squish, Inset), then the two drops merging and splitting.
Every frame is one step of 1/60 s of the lab's own clock: a capture mode moves the clock only when asked, so the machine running tOS can be as slow as it likes and no frame is lost.
The values in the frames are the real ones; the speed is not real time.</p>

<h2>Modes</h2>
<div class="grid">%s</div>

%s
%s
<h2>Tokens</h2>
<table><thead><tr><th>Token</th><th>Value</th><th>Measured</th></tr></thead><tbody>%s</tbody></table>
<p class="note">The springs and easings are measured on the same integer code the kernel runs (<code>kernel/display/ds.c</code>); the values themselves are tOS's own and tunable.
Where a value comes from a real site (regards.design records), the link is next to it in the catalog.</p>

<h2>Known problems</h2>
<ul>%s</ul>
<p class="note">Updated with every build. Not an Apple product: no Apple fonts, icons or sounds are used.</p>
</main><script src="ani.js"></script></body></html>
""" % ("".join(fig(*s) for s in SHOTS), appstore_section(), previews_section(),
       "".join("<tr><td>%s</td><td><code>%s</code></td><td>%s</td></tr>" % t for t in TOKENS),
       "".join("<li>%s</li>" % p for p in PROBLEMS))
import re, time                          # a version on every file the page loads: the CDN keeps the old ones for an hour
VER = str(int(time.time()))
html = re.sub(r'((?:src|poster|href)=")([^"?:]+\.(?:mp4|jpg|js|css))"', lambda m: m.group(1) + m.group(2) + "?v=" + VER + '"', html)
open(os.path.join(out, "index.html"), "w").write(html)

open(os.path.join(out, "ani.js"), "w").write("""
if ('IntersectionObserver' in window) {                    // the videos that are not played by the pointer play while they are on screen
  var io = new IntersectionObserver(function (es) { es.forEach(function (e) { if (e.isIntersecting) e.target.play().catch(function () {}); else e.target.pause(); }); }, { threshold: 0.5 });
  document.querySelectorAll('video.auto').forEach(function (v) { io.observe(v); });
}
document.querySelectorAll('video.hv').forEach(function (v) {
  v.addEventListener('mouseenter', function () { v.play(); });
  v.addEventListener('mouseleave', function () { v.pause(); v.currentTime = 0; });
  v.addEventListener('click', function () { if (v.paused) v.play(); else { v.pause(); v.currentTime = 0; } });
});
""")
open(os.path.join(out, "style.css"), "w").write("""
:root{color-scheme:light dark;--bg:#f5f5f7;--fg:#1d1d1f;--dim:#6e6e73;--line:#0000001f}
@media (prefers-color-scheme:dark){:root{--bg:#101014;--fg:#f5f5f7;--dim:#a1a1a6;--line:#ffffff24}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.55 Inter,system-ui,sans-serif}
main{max-width:1040px;margin:0 auto;padding:48px 20px 80px}
h1{font-size:40px;letter-spacing:-.02em;margin:0 0 8px}
h2{font-size:24px;letter-spacing:-.015em;margin:48px 0 12px}
h3{font-size:18px;margin:32px 0 6px}
video.auto{background:#000}\n.dim{color:var(--dim)}\nvideo.hv{cursor:pointer;opacity:.94;transition:opacity .15s ease-out}\nvideo.hv:hover{opacity:1}\ndetails{margin-top:6px;font-size:14px;color:var(--dim)}
details video{margin-top:8px}
.sub{color:var(--dim);max-width:65ch;margin:0 0 8px}
.note{color:var(--dim);font-size:14px;max-width:70ch}
video,img{max-width:100%;height:auto;border-radius:12px;box-shadow:0 0 0 1px var(--line),0 12px 32px #0003;display:block}
.vids{display:grid;grid-template-columns:repeat(auto-fit,minmax(440px,1fr));gap:20px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(440px,1fr));gap:20px}
figure{margin:0}figcaption{font-size:14px;color:var(--dim);margin-top:8px}figcaption b{color:var(--fg)}
table{width:100%;border-collapse:collapse;font-size:15px}
th,td{text-align:left;padding:8px 10px;border-bottom:1px solid var(--line);vertical-align:top}
code{font:13px ui-monospace,Menlo,monospace}
li{margin:6px 0;max-width:75ch}
@media (max-width:520px){.grid{grid-template-columns:1fr}}
""")
print("ani site:", out)
