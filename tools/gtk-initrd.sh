#!/bin/bash
# initrd for trying GTK in QEMU: the repository's initrd.tar plus the packages (installed, as tpkg would) and the demo
#   mk-initrd.sh OUT.tar
set -e
R=/root/.local/share/opencode/worktree/79710d/x64; S=/root/tos-update/pkg; G=/root/gtk-build/out; B=/root/gtk-build
out=$1; w=$(mktemp -d)
mkdir -p $w/sys/system/pkg $w/programs
: > $w/sys/system/path.tmbl
inst() { # dir-with-meta
    local p=$(basename $1); mkdir -p $w/sys/system/pkg/$p
    f=$(sed -n 's/^ "file": "\(.*\)",$/\1/p' $1/meta.json)
    tar xzf $1/$f -C $w/sys/system/pkg/$p
    [ -f $w/sys/system/pkg/$p/tpkg.commands ] && while IFS='=' read -r n t; do [ -n "$n" ] && printf '%s=/system/pkg/%s/%s\n' "$n" "$p" "$t" >> $w/sys/system/path.tmbl; done < $w/sys/system/pkg/$p/tpkg.commands
    return 0
}
for p in gdb strace busybox openssl ca-certificates xorg xcb-libs fontconfig expat pcre2 libffi zlib xkbcommon xcb-util fonts-dejavu; do inst $S/$p; done
for p in libpng xlibs gtk3; do inst $B/$p; done
cp /tmp/opencode/gtkdemo /tmp/opencode/xrt /tmp/opencode/xtree /tmp/opencode/cairox /tmp/opencode/pixtest /tmp/opencode/tosx-noshm /tmp/opencode/xev /tmp/opencode/xnoaccel /tmp/opencode/xi2 $w/programs/
cp $R/initrd.tar $out
tar --append --format=ustar -f $out -C $w programs
tar --append --format=ustar -f $out -C $w/sys system
rm -rf $w
ls -la $out | awk '{print $5}'
