#!/usr/bin/env python3
"""Makes the tOS package tree of Mesa (software OpenGL: llvmpipe) from the Ubuntu 22.04 packages installed in a build jail -> stage
(what goes under /system/pkg/mesa). Everything it needs but the C library, the C++ runtime, and the X libraries (the xorg, xcb-libs and xlibs
packages) is in its folder."""
import os, re, shutil, subprocess, sys

JAIL = '/root/vlc-src-jail'
STAGE = '/root/mesa-build/stage'
LIBD = '/usr/lib/x86_64-linux-gnu'
# what tOS's Linux runtime already has, and what the X packages have
SKIP = re.compile(r'^(ld-linux-x86-64\.so\.2|libc\.so\.6|libdl\.so\.2|libpthread\.so\.0|librt\.so\.1|libm\.so\.6|libresolv\.so\.2|libutil\.so\.1|'
                  r'libnss_.*|libstdc\+\+\.so\.6|libgcc_s\.so\.1|linux-vdso\.so\.1|'
                  r'libX11\.so\.6|libX11-xcb\.so\.1|libXau\.so\.6|libXdmcp\.so\.6|libXext\.so\.6|libXfixes\.so\.3|libxcb.*\.so\.\d+)$')
ROOTS = [f'{LIBD}/{n}' for n in ('libEGL.so.1', 'libEGL_mesa.so.0', 'libGL.so.1', 'libGLX.so.0', 'libGLX_mesa.so.0', 'libGLESv2.so.2', 'libGLESv1_CM.so.1',
                                 'libOpenGL.so.0', 'libGLdispatch.so.0', 'libgbm.so.1', 'libglapi.so.0', 'dri/swrast_dri.so', 'dri/kms_swrast_dri.so')]

def jail(cmd):
    return subprocess.run(['chroot', JAIL, '/bin/bash', '-c', cmd], capture_output=True, text=True, check=True).stdout

def real(path):                                   # the file a path in the jail leads to (following links inside the jail)
    out = jail(f'readlink -f {path}').strip()
    return JAIL + out

if os.path.exists(STAGE):
    shutil.rmtree(STAGE)
os.makedirs(STAGE + '/lib/dri')
needed = {}
for f in ROOTS:
    for line in jail(f'ldd {f}').splitlines():
        m = re.match(r'\s*(\S+) => (/\S+)', line)
        if m and not SKIP.match(m.group(1)):
            needed[m.group(1)] = m.group(2)
for root in ROOTS:                                # the libraries asked for by name, one real file under each name (no symbolic links in a package)
    n = os.path.basename(root)
    if '/dri/' in root:
        shutil.copy2(real(root), STAGE + '/lib/dri/' + n)
    else:
        needed.setdefault(n, root)
for name, path in sorted(needed.items()):
    if os.path.exists(STAGE + '/lib/' + name): continue
    shutil.copy2(real(path), STAGE + '/lib/' + name)
for n in os.listdir(STAGE + '/lib/dri'):          # the drivers that are only links to the same file stay one file each (no links in a package)
    pass
os.makedirs(STAGE + '/share/glvnd/egl_vendor.d')
shutil.copy2(JAIL + '/usr/share/glvnd/egl_vendor.d/50_mesa.json', STAGE + '/share/glvnd/egl_vendor.d/50_mesa.json')
os.makedirs(STAGE + '/share/drirc.d')
shutil.copy2(JAIL + '/usr/share/drirc.d/00-mesa-defaults.conf', STAGE + '/share/drirc.d/00-mesa-defaults.conf')
os.makedirs(STAGE + '/bin')
shutil.copy2(JAIL + '/gl/gltest', STAGE + '/bin/gltest.bin')
shutil.copy2(JAIL + '/gl/gltest-x', STAGE + '/bin/gltest-x.bin')
ENV = '''P=/system/pkg/mesa
export LD_LIBRARY_PATH=$P/lib:/system/pkg/xorg/lib:/system/pkg/xcb-libs/lib:/system/pkg/xlibs/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export LIBGL_DRIVERS_PATH=$P/lib/dri __EGL_VENDOR_LIBRARY_FILENAMES=$P/share/glvnd/egl_vendor.d/50_mesa.json GBM_BACKENDS_PATH=$P/lib/gbm
export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe MESA_LOADER_DRIVER_OVERRIDE=swrast MESA_SHADER_CACHE_DISABLE=true
export LP_NUM_THREADS=${LP_NUM_THREADS:-1} LP_NATIVE_VECTOR_WIDTH=128
'''
open(STAGE + '/bin/mesa-env', 'w').write('#!/system/pkg/busybox/bin/busybox sh\n# source this (". mesa-env") to give a shell what OpenGL programs need: Mesa\'s software renderer (llvmpipe)\n' + ENV)
open(STAGE + '/bin/mesa-run', 'w').write('#!/system/pkg/busybox/bin/busybox sh\n# mesa-run PROGRAM ARGS...: runs a program with Mesa\'s software OpenGL\n' + ENV + 'exec "$@"\n')
open(STAGE + '/bin/gltest', 'w').write('#!/system/pkg/busybox/bin/busybox sh\n# gltest: draws a triangle with OpenGL ES 2 (no window), reads it back, and says what drew it\n' + ENV + 'export EGL_PLATFORM=surfaceless\nexec $P/bin/gltest.bin "$@"\n')
open(STAGE + '/bin/gltest-x', 'w').write('#!/system/pkg/busybox/bin/busybox sh\n# gltest-x [SECONDS]: a window with a triangle drawn by OpenGL ES 2 through EGL (the X server starts in a window of the desktop)\n' + ENV + 'export EGL_PLATFORM=x11\nexec /system/pkg/xorg/bin/tos-x $P/bin/gltest-x.bin "$@"\n')
os.chmod(STAGE + '/bin/gltest-x.bin', 0o755)
for n in ('mesa-env', 'mesa-run', 'gltest', 'gltest-x'):
    os.chmod(STAGE + '/bin/' + n, 0o755)
os.chmod(STAGE + '/bin/gltest.bin', 0o755)
os.makedirs(STAGE + '/licenses')
for d in ('libgl1-mesa-dri', 'libegl-mesa0', 'libegl1', 'libgbm1', 'libgles2', 'libgl1', 'libglx-mesa0', 'libglapi-mesa', 'libllvm15', 'libdrm2', 'libelf1', 'libedit2', 'libxml2', 'libicu70', 'libbsd0', 'libmd0', 'libsensors5', 'libwayland-client0', 'libwayland-server0', 'libzstd1', 'libxshmfence1', 'libpciaccess0', 'libxxf86vm1', 'libglvnd0', 'libtinfo6', 'libdrm-amdgpu1', 'libdrm-intel1', 'libdrm-nouveau2', 'libdrm-radeon1', 'liblzma5'):
    c = f'{JAIL}/usr/share/doc/{d}/copyright'
    if os.path.isfile(c):
        shutil.copy2(c, f'{STAGE}/licenses/{d}.copyright')
PKGS = ['libgl1-mesa-dri', 'libegl-mesa0', 'libegl1', 'libgbm1', 'libgles2', 'libgl1', 'libglx-mesa0', 'libglapi-mesa', 'libllvm15', 'libdrm2', 'libelf1', 'libedit2', 'libxml2', 'libicu70', 'libbsd0', 'libmd0', 'libsensors5', 'libwayland-client0', 'libwayland-server0', 'libzstd1', 'libxshmfence1', 'libpciaccess0', 'libxxf86vm1', 'libglvnd0', 'libtinfo6', 'libdrm-amdgpu1', 'libdrm-intel1', 'libdrm-nouveau2', 'libdrm-radeon1', 'liblzma5']
vers = subprocess.run(['chroot', JAIL, 'dpkg-query', '-W', '-f=${Package} ${Version}\\n'] + PKGS, capture_output=True, text=True).stdout
open(STAGE + '/PACKAGES.txt', 'w').write('The Ubuntu 22.04 (jammy) packages this package is made of, with their versions:\n\n' + vers)
tot = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(STAGE) for f in fs)
print('stage: %d MB, %d libraries' % (tot >> 20, len(os.listdir(STAGE + '/lib')) - 1))
