#!/system/pkg/busybox/bin/busybox sh
# four writers at once, 400 rounds each: every one makes, reads back and removes its own files, and says what goes wrong (a file that stays open is
# found after 768 of them: the system then opens nothing). Run it from a Terminal; "bad 0" four times is a pass
cd
w() {
  bad=0; i=0
  while [ $i -lt 400 ]; do
    f=$HOME/race.$1.$((i % 7))
    echo "writer $1 round $i" > $f || bad=$((bad+1))
    r=$(cat $f 2>/dev/null)
    [ "$r" = "writer $1 round $i" ] || { bad=$((bad+1)); echo "BAD $1 $i: '$r'"; }
    rm -f $f
    i=$((i+1))
  done
  echo "writer $1 done, bad $bad"
}
w 1 & w 2 & w 3 & w 4 &
wait
echo "fsrace finished"
