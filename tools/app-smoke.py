#!/usr/bin/env python3
"""Boots tOS in QEMU, opens the apps of the Dock one after the other and checks that each one shows a window and that the kernel did not fall over.

    app-smoke.py KERNEL INITRD OUTDIR [vga]

For each app it clicks the Dock icon, waits, takes OUTDIR/<name>.png and counts how many pixels changed from the picture before: a window that
opened changes a good part of the screen. The kernel's serial log is searched for panics and faults after every app. Exit status 0 = every app passed.
Uses tools/qemu_drive.py (the same pointer driving as take-screenshots.py). vga: std (default), vmware, virtio-vga-gl (virgl).
"""
import os, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qemu_drive

kernel, initrd, out = sys.argv[1:4]
vga = sys.argv[4] if len(sys.argv) > 4 else 'std'
os.makedirs(out, exist_ok=True)
work = tempfile.mkdtemp(prefix='tos-smoke-')
sock, dbg, ser = work + '/q.sock', work + '/dbg.log', work + '/serial.txt'
if vga == 'virgl':
    dev = ['-device', 'virtio-vga-gl', '-display', 'egl-headless']
else:
    dev = ['-vga', vga, '-display', 'none']
qemu = subprocess.Popen(['qemu-system-x86_64', '-kernel', kernel, '-initrd', initrd, '-m', '2560', '-smp', '2', '-cpu', 'max',
                         '-accel', 'tcg,thread=multi', '-audiodev', 'none,id=a0', '-device', 'AC97,audiodev=a0'] + dev +
                        ['-monitor', 'unix:%s,server,nowait' % sock, '-serial', 'file:' + ser, '-debugcon', 'file:' + dbg],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for _ in range(200):
    if os.path.exists(sock):
        break
    time.sleep(0.1)
open(dbg, 'a').close()
d = qemu_drive.Drive(sock, dbg)

# (name, the Dock icon's x, seconds to wait): the Dock sits at y 678
APPS = [('files', 292, 10), ('terminal', 372, 8), ('appstore', 482, 14), ('notepad', 546, 8), ('calculator', 604, 8),
        ('paint', 673, 10), ('settings', 895, 12), ('activity', 843, 8), ('tfire', 419, 20)]


def shot(name):
    ppm = '%s/%s.ppm' % (work, name)
    d.hmp('screendump ' + ppm, 0.2)
    end = time.time() + 3
    last = -1
    while time.time() < end:
        sz = os.path.getsize(ppm) if os.path.exists(ppm) else 0
        if sz > 100000 and sz == last:
            break
        last = sz
        time.sleep(0.05)
    png = '%s/%s.png' % (out, name)
    subprocess.check_call(['convert', ppm, png])
    return png


def changed(a, b):
    """how many pixels differ noticeably between two pictures"""
    r = subprocess.run(['compare', '-metric', 'AE', '-fuzz', '6%', a, b, 'null:'], capture_output=True, text=True)
    try:
        return int(float((r.stderr or r.stdout).split()[0]))
    except (ValueError, IndexError):
        return -1


def trouble():
    try:
        log = open(ser, errors='replace').read()
    except OSError:
        return ''
    for word in ('PANIC', 'panic', 'Page fault', 'page fault', 'General protection', 'Unhandled exception', 'Kernel exception'):
        if word in log:
            return word
    return ''


ok = True
try:
    if not d.login(ser):
        print('FAIL login', flush=True)
        sys.exit(1)
    time.sleep(6)
    prev = shot('00-desktop')
    for name, x, wait in APPS:
        d.move(x, 678)
        d.click()
        time.sleep(wait)
        d.move(640, 300)
        time.sleep(1)
        png = shot(name)
        n = changed(prev, png)
        bad = trouble()
        passed = n > 4000 and not bad
        print('%-4s %-11s %7d pixels changed%s' % ('PASS' if passed else 'FAIL', name, n, ('  kernel: ' + bad) if bad else ''), flush=True)
        ok = ok and passed
        prev = png
finally:
    qemu.kill()
sys.exit(0 if ok else 1)
