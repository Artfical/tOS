#!/system/pkg/busybox/bin/busybox sh
# tos-x without the MIT-SHM extension: the pictures go over the socket
X=/system/pkg/xorg
mkdir -p /tmp/.X11-unix && chmod 1777 /tmp/.X11-unix
$X/bin/Xfbdev :0 -nolisten tcp -ac -extension MIT-SHM -mouse evdev,,device=/dev/input/event0 -keybd evdev,,device=/dev/input/event1 2>/tmp/Xfbdev.log &
echo $! > /tmp/.tos-x.pid
sleep 3
/programs/xnoaccel
export DISPLAY=:0
if [ $# -gt 0 ]; then "$@"; kill $(cat /tmp/.tos-x.pid) 2>/dev/null; else wait; fi
