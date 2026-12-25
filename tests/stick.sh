#!/bin/sh
# XTFS on a real USB stick, by the tools (fusefs) or the kernel's driver. EVERYTHING ON THE STICK
# IS LOST.
#   sudo sh stick.sh             which sticks are there; nothing is changed
#   sudo sh stick.sh da0         the test: it says what's on it and asks first
#   sudo sh stick.sh -k da0      the same by xtfs.ko, loaded for the test and unloaded after it.
#                                A mistake in it can stop the whole computer: save your work first.
# The programs (newfs_xtfs, fsck_xtfs, fsx, and mount_xtfs or xtfs.ko and racetest) are beside this
# script or in $TOOLS.
#
# Only a USB disk (daN) that isn't in use is taken. It's formatted, files are copied and compared,
# and it's pulled out three times while it's written to, when you're told to.
# XTFS_PRETEND=image: in a virtual machine only, with mdN for the stick and the pulls made here.
set -u
HERE=$(cd "$(dirname "$0")" && pwd); TOOLS=${TOOLS:-$HERE}; PRETEND=${XTFS_PRETEND:-}
[ "$(id -u)" -eq 0 ] || { echo "run as root: sudo sh $0" >&2; exit 1; }
[ -z "$PRETEND" ] || [ "$(sysctl -n kern.vm_guest)" != none ] || { echo "XTFS_PRETEND is for virtual machines" >&2; exit 1; }
fail() { echo "stick: $*" >&2; exit 1; }

# The disks that are USB sticks, a line each: name and model.
sticks() {
	if [ -n "$PRETEND" ]; then for m in $(mdconfig -l); do echo "$m pretend"; done; return; fi
	camcontrol devlist -v 2>/dev/null | awk '
	    /^scbus[0-9]+ on / { usb = $3 ~ /^umass-sim/; next }
	    usb && match($0, /[(,]da[0-9]+[,)]/) { d = substr($0, RSTART + 1, RLENGTH - 2); m = $0; sub(/^[^<]*</, "", m); sub(/>.*/, "", m); print d, m }'
}
if [ $# -eq 0 ]; then
	echo "USB sticks here:"; sticks | while read -r d m; do echo "  $d  $m  $(($(diskinfo "/dev/$d" | cut -f3) / 1000000000)) GB"; done
	echo "To test one (everything on it is lost):  sudo sh $0 NAME"; exit 0
fi
KERNEL=; [ "$1" = -k ] && { KERNEL=yes; shift; }
[ $# -eq 1 ] || fail "one stick at a time, by its name"
D=$1
case $D in *[!a-z0-9]*) fail "$D: the name only, like da0";; esac
MODEL=$(sticks | awk -v d="$D" '$1 == d { $1 = ""; print substr($0, 2) }')
[ -n "$MODEL" ] || fail "$D isn't a USB stick that's plugged in. Without a name I list them"
for t in newfs_xtfs fsck_xtfs fsx $([ -n "$KERNEL" ] && echo racetest || echo mount_xtfs); do [ -x "$TOOLS/$t" ] || fail "$TOOLS/$t is missing"; done
if [ -n "$KERNEL" ]; then
	[ -f "$TOOLS/xtfs.ko" ] || fail "$TOOLS/xtfs.ko is missing"
	kldstat -q -m xtfs && fail "xtfs.ko is loaded already: kldunload xtfs first"
fi

# In use? (One mounted by a label is noticed below, as GEOM doesn't let it be written to.)
used() { mount -p | awk '{print $1}'; swapinfo | awk 'NR > 1 {print $1}'; zpool status -P 2>/dev/null | awk '$1 ~ "^/dev/" {print $1}'; }
used | grep -qE "^/dev/$D([ps][0-9]|\$)" && fail "$D is in use: unmount it first"
what() { diskinfo -s "/dev/$D" 2>/dev/null; diskinfo "/dev/$D" | cut -f2-4; }
IS=$(what)
echo "This is $D: $MODEL, $(($(diskinfo "/dev/$D" | cut -f3) / 1000000000)) GB"
gpart show "$D" 2>/dev/null
for p in /dev/"$D" /dev/"$D"[ps][0-9]*; do [ -c "$p" ] && f=$(fstyp -l "$p" 2>/dev/null) && echo "  on $p: $f"; done
echo
[ -n "$KERNEL" ] && echo "XTFS's KERNEL DRIVER IS LOADED for this test. A mistake in it can stop the whole computer:
save your work and close what matters before you go on."
echo "EVERYTHING ON IT WILL BE LOST. If that's meant, type:  erase $D"
read -r yes || yes=
[ "$yes" = "erase $D" ] || fail "nothing was changed"
[ "$(what)" = "$IS" ] || fail "that's another stick now. Nothing was changed"

W=$(mktemp -d /var/tmp/xtfs-stick.XXXXXX) || exit 1; X=$W/x; mkdir "$X"; LOG=$W/log; : > "$LOG"
bad=0 good=0 NAME=XTFS$(od -An -N4 -tx1 /dev/random | tr -d ' \n')
# (On the disk at once: it's to be there after a crash.)
say() { echo "$*" | tee -a "$LOG"; [ -z "$KERNEL" ] || fsync "$LOG"; }
ok() { w=$1; shift; if "$@" > "$W/out" 2>&1; then good=$((good + 1)); say "ok    $w"; else bad=$((bad + 1)); say "WRONG $w"; (head -5; echo ...; tail -5) < "$W/out" | tee -a "$LOG"; fi; }
now() { date +%s; }
mounted() { mount -p | awk '{print $2}' | grep -qx "$X"; }
ended() { i=0; while kill -0 "$1" 2>/dev/null && [ $i -lt "$2" ]; do sleep 0.5; i=$((i + 1)); done; ! kill -0 "$1" 2>/dev/null; }
off() { # [-f]
	mounted || return 0
	umount "$@" "$X" & U=$!
	ended $U 60 || { say "WRONG unmounting is stuck"; return 1; }
	i=0; while pgrep -qf "mount_xtfs.* $X\$" && [ $i -lt 120 ]; do sleep 0.5; i=$((i + 1)); done
	! mounted && ! pgrep -qf "mount_xtfs.* $X\$"
}
# A crash is kept in the swap partition, for savecore to fetch; only while this runs, and only if
# nothing was set up for it already.
DUMP=
dumps() {
	[ "$(dumpon -l 2>/dev/null)" = /dev/null ] || return 0
	d=$(swapinfo | awk 'NR > 1 && $1 ~ "^/dev/" && $1 !~ /eli$/ {print $1; exit}')
	[ -n "$d" ] && dumpon -z "$d" 2>/dev/null && DUMP=$d
	say "      a crash would be kept in: ${DUMP:-nothing}"
	[ -z "$DUMP" ] || say "      (after one: sudo savecore -v /var/crash $DUMP)"
}
held() { vmstat -m | awk '$1 == "xtfs" { n = $2 } END { print n + 0 }'; }
unload() {
	kldstat -q -m xtfs || return 0
	mounted && { say "WRONG it's mounted still, so the driver stays: restart the computer"; bad=$((bad + 1)); return 1; }
	ok "no memory is held"  [ "$(held)" -eq 0 ]
	ok "unload the driver"  kldunload xtfs
}
WR=; CP=
finish() {
	trap - EXIT INT TERM
	[ -n "$WR" ] && kill $WR 2>/dev/null; [ -n "$CP" ] && kill $CP 2>/dev/null
	mounted && { off || off -f; }
	[ -z "$KERNEL" ] || unload
	[ -z "$DUMP" ] || dumpon off
	if [ $bad -eq 0 ] && [ "${whole:-no}" = yes ]; then say "=> all right: $good checks"; else say "=> NOT all right: $bad wrong, $good ok${whole:+}$([ "${whole:-no}" = yes ] || echo ', and it did not get to the end')"; bad=1; fi
	mounted || rm -rf "$X" "$W/large" "$W/out" "$W/last" "$W/ref"
	[ -n "${SUDO_UID:-}" ] && chown -R "$SUDO_UID" "$W"
	echo "The log: $LOG"
	exit $bad
}
trap finish EXIT; trap 'exit 1' INT TERM

# ── Formatted, and used ──
say "stick: $MODEL, $(diskinfo "/dev/$D" | cut -f3) bytes, $(uname -r), by $([ -n "$KERNEL" ] && echo "the kernel's driver" || echo "the tools")"
if [ -n "$KERNEL" ]; then
	dumps
	sync
	ok "load the driver"    kldload "$TOOLS/xtfs.ko"
	[ $bad -eq 0 ] || exit 1
fi
gpart show "$D" > /dev/null 2>&1 && ok "its partitions go" gpart destroy -F "$D"
ok "format"                     "$TOOLS/newfs_xtfs" -f -L "$NAME" "/dev/$D"
[ $bad -eq 0 ] || exit 1
on() { if [ -n "$KERNEL" ]; then mount -t xtfs "$@" "/dev/$D" "$X"; else "$TOOLS/mount_xtfs" "$@" "/dev/$D" "$X"; fi; }
ok "mount"                      on
[ $bad -eq 0 ] || exit 1
mkdir "$W/ref"; cp -R /usr/share/man/man3 /usr/share/man/man4 /usr/share/zoneinfo "$W/ref/"
dd if=/dev/random of="$W/large" bs=1m count=200 2>/dev/null; SUM=$(sha256 -q "$W/large")
s=$(now); ok "copy $(find "$W/ref" -type f | wc -l | tr -d ' ') files" cp -R "$W/ref" "$X/ref"; ok "sync" fsync "$X/ref/man3"
say "      in $(($(now) - s)) s"
s=$(now); ok "one of 200 MB" sh -c "cp '$W/large' '$X/large' && fsync '$X/large'"; t=$(($(now) - s)); say "      in $t s, $((200 / (t ? t : 1))) MB a second"
ok "a Korean name"              sh -c "echo 안녕 > '$X/한글 이름.txt' && [ \"\$(cat '$X/한글 이름.txt')\" = 안녕 ]"
ok "fsx: 5,000 random steps"    "$TOOLS/fsx" -N 5000 -S 7 -q "$X/fsx"
[ -z "$KERNEL" ] || { ok "many at once, 20 s" "$TOOLS/racetest" "$X" 20; rm -rf "$X"/d? "$X"/new*; }
ok "unmount"                    off
ok "fsck"                       "$TOOLS/fsck_xtfs" "/dev/$D"
ok "mount again"                on
s=$(now); ok "the 200 MB are the same" sh -c "[ \$(sha256 -q '$X/large') = $SUM ]"; t=$(($(now) - s)); say "      read in $t s, $((200 / (t ? t : 1))) MB a second"
ok "and all the others"         diff -r "$W/ref" "$X/ref"
ok "unmount"                    off
[ $bad -eq 0 ] || exit 1

# ── Pulled out ──
# The stick with our volume on it: its name may be another when it's back.
find_it() {
	for d in $(sticks | cut -d' ' -f1); do
		for b in 1 2048; do dd if="/dev/$d" bs=4096 skip=$b count=1 2>/dev/null | grep -qa "$NAME" && { echo "$d"; return 0; }; done
	done
	return 1
}
gone() { ! dd if="/dev/$D" of=/dev/null bs=4096 count=1 2>/dev/null; }
for n in 1 2 3; do
	# (Waits for as long as it takes: nothing is mounted yet.)
	echo; echo ">>> Pull $n of 3. Take hold of the stick (or the card reader's plug), but leave it in."; printf '\a'
	echo ">>> Press Enter when you're ready. A few seconds later you're told to pull it out."
	[ -n "$PRETEND" ] || read -r _
	ok "mount"              on
	mkdir "$X/pull$n" || exit 1
	echo 0 > "$W/last"
	# One after another, each noted here once it's said to be safe on the stick. Others are copied meanwhile.
	(k=1; while echo "round $n, file $k" > "$X/pull$n/$k" && fsync "$X/pull$n/$k"; do echo $k > "$W/last.new"; mv "$W/last.new" "$W/last"; k=$((k + 1)); done) 2>/dev/null & WR=$!
	(k=0; while [ -d "$X/pull$n" ] && cp -R "$W/ref/man3" "$X/more$k"; do rm -rf "$X/more$k"; k=$((k + 1)); done) > /dev/null 2>&1 & CP=$!
	sleep $((n + 2))
	echo; echo ">>> PULL IT OUT NOW ($n of 3)."; printf '\a'
	[ -n "$PRETEND" ] && mdconfig -d -o force -u "$D"
	i=0; while ! gone && [ $i -lt 600 ]; do
		sleep 0.5; i=$((i + 1)); [ $((i % 20)) -eq 0 ] && { echo ">>> It's still in: pull it out."; printf '\a'; }
	done
	gone || { say "WRONG it wasn't pulled out for five minutes"; bad=$((bad + 1)); exit 1; }
	echo ">>> It's out. Keep it out until you're told."
	ok "what writes to it is told" ended $WR 60
	ok "and what copies"    ended $CP 60
	WR=; CP=; last=$(cat "$W/last")
	if [ -n "$KERNEL" ]; then
		i=0; while mounted && [ $i -lt 40 ]; do sleep 0.5; i=$((i + 1)); done
		ok "it's unmounted by itself" sh -c "! mount -p | awk '{print \$2}' | grep -qx '$X'"
		off -f
	else
		ok "unmount without it" off -f
	fi
	mounted && exit 1
	say "      pulled out after $last files were safe"
	echo; echo ">>> PUT IT BACK IN."; printf '\a'
	[ -n "$PRETEND" ] && mdconfig -a -t vnode -f "$PRETEND" > /dev/null
	i=0; D=; while ! D=$(find_it) && [ $i -lt 180 ]; do sleep 1; i=$((i + 1)); done
	[ -n "$D" ] || { say "WRONG no stick with our volume came back in three minutes"; bad=$((bad + 1)); exit 1; }
	echo "It's back, as $D. Leave it in."
	ok "fsck after pull $n" "$TOOLS/fsck_xtfs" "/dev/$D"
	ok "mount it, read-only" on -o ro
	ok "some were safe"     [ "$last" -gt 0 ]
	ok "all $last are there, and right" sh -c "k=1; while [ \$k -le $last ]; do [ \"\$(cat '$X/pull$n/'\$k)\" = \"round $n, file \$k\" ] || { echo \"file \$k\"; exit 1; }; k=\$((k + 1)); done"
	ok "the 200 MB are the same" sh -c "[ \$(sha256 -q '$X/large') = $SUM ]"
	ok "and all the others" diff -r "$W/ref" "$X/ref"
	ok "unmount"            off
done
whole=yes
echo; echo "You can take it out now. It's an XTFS stick: other computers can't read it."
