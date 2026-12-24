#!/usr/bin/env python3
"""Goes the way a person goes with each app of the App Store, each on a freshly booted tOS: find it, Get, wait for the installation, Open, Remove.

    store-test.py KERNEL INITRD OUTDIR [NAME ...]

NAMEs are the package names of https://apps.artfical.com/store.txt (none = all of them). The packages come from the real server, so this needs the
network and takes a while: a few minutes for each app under emulation. OUTDIR gets four pictures for each app (NAME-found, -installed, -open and
-removed) and the kernel's serial log. A line for each app says what failed:

    install   the App Store said something else than "Installed NAME" (its last words are printed)
    open      nothing appeared on the screen after Open, or a program ended with a crash
    remove    the App Store did not say "Removed NAME"
    kernel    a panic or a fault in the serial log

Exit status 0 = everything passed. Uses tools/qemu_drive.py, as app-smoke.py does.
"""
import os, re, subprocess, sys, tempfile, time, urllib.request
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qemu_drive

STORE = 'https://apps.artfical.com/store.txt'
KERNEL, INITRD, OUT = sys.argv[1:4]
ONLY = sys.argv[4:]
INSTALL_SECONDS = 2400
DOCK_ICONS = {'firefox': 1, 'vlc': 1, 'geany': 1, 'libreoffice': 5}      # how many icons an app adds to the Dock (it moves the others)
SLOW = {'firefox': 240, 'libreoffice': 240, 'vlc': 150, 'geany': 90, 'wine': 240}      # seconds until the first window (emulated)
CRASH = re.compile(r'segmentation fault|killed by a signal|could not start it|symbol lookup error|cannot open shared object')
PANIC = re.compile(r'PANIC|Unhandled exception|Kernel exception')


def apps():
    text = urllib.request.urlopen(urllib.request.Request(STORE, headers={'User-Agent': 'tOS store test'}), timeout=60).read().decode()
    rows = [l.split('|') for l in text.splitlines() if l and not l.startswith('#')]
    return [(r[0], r[1]) for r in rows if not ONLY or r[0] in ONLY]


class Machine:
    def __init__(self, name):
        self.name = name
        self.work = tempfile.mkdtemp(prefix='tos-store-')
        self.serial = os.path.join(OUT, name + '.log')
        sock, dbg = self.work + '/q.sock', self.work + '/dbg.log'
        if os.path.exists(self.serial):
            os.remove(self.serial)
        self.qemu = subprocess.Popen(['qemu-system-x86_64', '-kernel', KERNEL, '-initrd', INITRD, '-m', '4608', '-smp', '2', '-cpu', 'max',
                                      '-accel', 'tcg,thread=multi', '-vga', 'std', '-display', 'none', '-audiodev', 'none,id=a0',
                                      '-device', 'AC97,audiodev=a0', '-monitor', 'unix:%s,server,nowait' % sock,
                                      '-serial', 'file:' + self.serial, '-debugcon', 'file:' + dbg],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        while not os.path.exists(sock):
            time.sleep(0.1)
        open(dbg, 'a').close()
        self.d = qemu_drive.Drive(sock, dbg)

    def log(self):
        try:
            return open(self.serial, 'rb').read().decode('latin1')
        except OSError:
            return ''

    def said(self):
        """what the App Store reported so far"""
        return re.findall(r'App Store: ([^\n]*)', self.log())

    def shot(self, tag):
        ppm = os.path.join(self.work, tag + '.ppm')
        self.d.shot(ppm)
        time.sleep(1.5)
        png = os.path.join(OUT, '%s-%s.png' % (self.name, tag))
        subprocess.check_call(['convert', ppm, png])
        os.remove(ppm)
        return png

    def click(self, x, y, wait):
        self.d.move(x, y)
        self.d.click()
        time.sleep(wait)

    def wait_for(self, seen, done, seconds):
        """the first line after the first `seen` the App Store said that `done` accepts, or None"""
        end = time.time() + seconds
        while time.time() < end:
            for line in self.said()[seen:]:
                if done(line):
                    return line
            if PANIC.search(self.log()):
                return None
            time.sleep(2)
        return None


def changed(a, b):
    r = subprocess.run(['compare', '-metric', 'AE', '-fuzz', '6%', a, b, 'null:'], capture_output=True, text=True)
    try:
        return int(float((r.stderr or r.stdout).split()[0]))
    except (ValueError, IndexError):
        return -1


def test(name, title):
    """returns the list of what failed"""
    bad = []
    m = Machine(name)
    try:
        if not m.d.login(m.serial):
            return ['login']
        time.sleep(8)
        m.click(488, 678, 25)                                   # the App Store
        m.click(170, 93, 2)                                     # its search field
        m.d.type(title.lower())
        time.sleep(10)
        m.shot('found')
        seen = len(m.said())
        m.d.move(997, 176)
        m.d.click()                                             # Get, and the password (none in the live session)
        time.sleep(12)
        m.d.key('ret')
        failed = re.compile(r'could not|not installed|nothing was|too long|stopped|no package')
        end = lambda s: s.startswith('Installed %s ' % name) or (failed.search(s) and name in s) or s.startswith('tpkg: the download stopped')
        line = m.wait_for(seen, end, INSTALL_SECONDS)
        time.sleep(15)
        inst = m.shot('installed')
        if not line or not line.startswith('Installed '):
            return ['install: ' + ' / '.join(m.said()[-3:])]
        before = len(m.log())
        m.click(997, 176, 4)                                    # the same button: Open
        m.d.move(1240, 300)
        time.sleep(SLOW.get(name, 25))
        if changed(inst, m.shot('open')) < 20000:
            bad.append('open: nothing appeared')
        crash = CRASH.search(m.log()[before:])
        if crash:
            bad.append('open: ' + crash.group(0))
        m.click(488 - 29 * DOCK_ICONS.get(name, 0), 678, 8)     # back to the App Store, the app's page, Remove
        m.click(420, 176, 8)
        seen = len(m.said())
        m.d.move(603, 224)
        m.d.click()
        gone = lambda s: s.startswith('Removed ' + name)
        for _ in range(8):                                      # (the password sheet can take its time to come)
            time.sleep(12)
            m.d.key('ret')
            if m.wait_for(seen, gone, 15):
                break
        if not m.wait_for(seen, gone, 60):
            bad.append('remove: ' + ' / '.join(m.said()[-2:]))
        time.sleep(5)
        m.shot('removed')
        return bad
    finally:
        if PANIC.search(m.log()):
            bad.append('kernel: ' + PANIC.search(m.log()).group(0))
        m.qemu.kill()
        m.qemu.wait()


os.makedirs(OUT, exist_ok=True)
ok = True
for name, title in apps():
    t = time.time()
    bad = test(name, title)
    ok = ok and not bad
    print('%-4s %-12s %4d s  %s' % ('FAIL' if bad else 'PASS', name, time.time() - t, '; '.join(bad)), flush=True)
sys.exit(0 if ok else 1)
