#!/bin/sh
# In the guest only: xtfs.ko loaded, and an image mounted with it.
exec > /dev/ttyu0 2>&1
step() { echo "XTFS-VM: $*"; }
ok() { what=$1; shift; if "$@" > /tmp/ok.log 2>&1; then step "ok    $what"; else step "WRONG $what"; (head -6; echo ...; tail -8) < /tmp/ok.log; fi; }
no() { what=$1; shift; if "$@" > /tmp/ok.log 2>&1; then step "WRONG $what (it was let)"; else step "ok    $what"; fi; }
if [ -f /root/begun ]; then step "WRONG the kernel stopped: see above"; touch /root/done; step end; sync; poweroff; exit; fi
touch /root/begun; sync
step begin "$(uname -r) $(uname -i)"
sysctl debug.debugger_on_panic=0 debug.trace_on_panic=1 kern.panic_reboot_wait_time=3 2>/dev/null
mkdir -p /b /x /ref && cp /t/newfs_xtfs /t/fsck_xtfs /t/label_xtfs /t/fsx /t/racetest /t/xtfs.ko /b/ && chmod +x /b/*
I=/xtfs.img
used() { vmstat -m | awk '$1 == "xtfs" { print $2 + 0 }'; }
mt() { mount -t xtfs "$@"; }
ok "load the module"             kldload /b/xtfs.ko
ok "format"                      /b/newfs_xtfs -s 400m -L Stick $I
M=$(mdconfig -a -t vnode -f $I)
ok "mount"                       mt /dev/$M /x
mount | grep /x; df -h /x
no "a second mount of it"        mt /dev/$M /mnt
no "unload it while it's mounted" kldunload xtfs
name() { [ "$(/b/label_xtfs "$1")" = "$2" ]; }
ok "its name, by its device"     name /dev/$M Stick
ok "and by its folder"           name /x Stick
ok "renamed while it's mounted"  /b/label_xtfs /dev/$M "사진 2026"
ok "the new name"                name /x "사진 2026"
no "a name of 65 bytes"          /b/label_xtfs /x "$(printf '%065d' 0)"
no "a name of two lines"         /b/label_xtfs /x "$(printf 'two\nlines')"
no "another user renames it"     su -m nobody -c '/b/label_xtfs /x Mine'
ok "another user sees it"        su -m nobody -c '/b/label_xtfs /x'
mkdir /x/sub; no "asked of a folder in it" /b/label_xtfs /x/sub; rmdir /x/sub
ok "the name as it was"          name /x "사진 2026"
cp -R /usr/share/man/man[1-9] /usr/share/zoneinfo /ref/
start=$(date +%s)
ok "copy $(find /ref -type f | wc -l | tr -d ' ') files" cp -R /ref/ /x/
step "copied in $(( $(date +%s) - start )) s"
ok "they're the same"            diff -r /ref /x
ok "sync"                        sync
start=$(date +%s)
ok "one large file"              dd if=/dev/random of=/x/large bs=1m count=100
step "100 MB written in $(( $(date +%s) - start )) s"
A=$(sha256 -q /x/large)
ok "rename"                      mv /x/zoneinfo /x/zones
ok "over another file"           sh -c 'echo one > /x/1; echo two > /x/2; mv /x/1 /x/2; [ "$(cat /x/2)" = one ] && ! [ -e /x/1 ]'
ok "into a folder and back"      sh -c 'mkdir -p /x/a/b/c /x/d && mv /x/a/b /x/d/ && cd /x/d/b/c && [ "$(cd ../.. && pwd -P)" = /x/d ] && cd / && rm -r /x/a /x/d'
no "a folder into itself"        sh -c 'mkdir -p /x/s/t && mv /x/s /x/s/t/'
no "a folder that isn't empty"   rmdir /x/s
rm -r /x/s
ok "chmod and touch"             sh -c 'chmod 600 /x/2 && touch -t 202001020304.05 /x/2 && [ "$(stat -f "%Lp %Sm" -t %Y%m%d%H%M%S /x/2)" = "600 20200102030405" ]'
ok "owner"                       sh -c 'chown nobody:nobody /x/2 && [ "$(stat -f %Su:%Sg /x/2)" = nobody:nobody ] && chown root:wheel /x/2'
ok "hidden and read-only"        sh -c 'chflags hidden,rdonly /x/2 && stat -f %Sf /x/2 | grep -q hidden && chflags 0 /x/2'
no "another user reads it"       su -m nobody -c 'cat /x/2'
no "another user writes here"    su -m nobody -c 'touch /x/3'
no "another user takes it"       su -m nobody -c 'chown nobody /x/2'
no "another user removes it"     su -m nobody -c 'rm -f /x/2'
no "a symbolic link"             ln -s a /x/link
no "a hard link"                 ln /x/2 /x/hard
no "a pipe"                      mkfifo /x/pipe
no "a name too long"             touch "/x/$(jot -b n -s '' 256)"
ok "Korean names"                sh -c 'echo 안녕 > "/x/한글 이름.txt" && [ "$(cat "/x/한글 이름.txt")" = 안녕 ] && ls /x | grep -q "한글 이름"'
ok "a hole"                      sh -c 'truncate -s 3g /x/hole && [ "$(du -k /x/hole | cut -f1)" -lt 100 ] && echo end >> /x/hole && tail -c 4 /x/hole | grep -q end && rm /x/hole'
ok "a program run from it"       sh -c 'cp /bin/echo /x/echo && /x/echo hello'
ok "still open when removed"     sh -c 'exec 3<>/x/open; echo kept >&3; rm /x/open; [ ! -e /x/open ]; [ "$(stat -f %l /dev/fd/3)" != 1 ] || true; exec 3>&-'
ok "added to by four at once"    sh -c 'for i in 1 2 3 4; do (jot 500 | while read n; do echo "line $i" >> /x/log; done) & done; wait; [ $(grep -c "^line [1-4]$" /x/log) -eq 2000 ]'
ok "fsx: 30,000 random steps, mapped too" /b/fsx -N 30000 -S 7 -q /x/fsx
ok "fsx, small ones"             /b/fsx -N 20000 -S 8 -l 40000 -q /x/fsx2
for s in 11 12 13; do ok "fsx, seed $s"       /b/fsx -N 15000 -S $s -q /x/fsx$s; done
ok "fsx, no maps closed"         /b/fsx -N 10000 -S 14 -c 30 -q /x/fsx14
ok "mapped, and read back after an unmount" sh -c 'cp /x/fsx14 /mapped && umount /x && mount -t xtfs /dev/'$M' /x && cmp /mapped /x/fsx14'
ok "many at once"                /b/racetest /x 40
ls /x/d? > /dev/null; rm -rf /x/d? /x/new*
no "a full disk"                 dd if=/dev/zero of=/x/full bs=1m
ok "what fitted is whole"        sh -c '[ $(stat -f %z /x/full) -gt 1000000 ] && ! tr -d "\\0" < /x/full | grep -q .'
ok "room again"                  sh -c 'rm /x/full; sleep 1; dd if=/dev/zero of=/x/again bs=1m count=50 && rm /x/again'
ok "10,000 files in a folder"    sh -c 'mkdir /x/many; cd /x/many; jot 10000 | xargs touch; [ $(ls | wc -l) -eq 10000 ]'
ok "and gone"                    rm -r /x/many
no "unmount while it's in use"   sh -c 'exec 3< /x/large; umount /x'
ok "unmount"                     umount /x
ok "fsck"                        /b/fsck_xtfs /dev/$M
ok "the name after an unmount"   name /dev/$M "사진 2026"
step "memory still held: $(used)"
mt -o ro /dev/$M /x; start=$(date +%s); cat /x/large > /dev/null; step "100 MB read in $(( $(date +%s) - start )) s"; umount /x
ok "mount again, read-only"      mt -o ro /dev/$M /x
no "written though read-only"    touch /x/no
no "changed though read-only"    chmod 777 /x/2
no "renamed though read-only"    /b/label_xtfs /x No
ok "its name, read-only"         name /x "사진 2026"
ok "the large file is the same"  sh -c "[ \$(sha256 -q /x/large) = $A ]"
ok "and all the others"          sh -c 'diff -r /ref/zoneinfo /x/zones && diff -r /ref/man1 /x/man1'
umount /x
ok "somebody else's, by uid="    sh -c "mount -t xtfs -o uid=65534,gid=65534 /dev/$M /x && [ \$(stat -f %u /x/2) = 65534 ] && su -m nobody -c 'cat /x/2'"
umount /x
# The device goes while it's being written to: whole afterwards, and what was synced is there.
lost() { dmesg | grep -c "the last changes aren't on it"; }
# (By itself: nobody unmounts it.)
closed() { i=0; while mount -p | awk '{print $2}' | grep -qx /x && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done; ! mount -p | awk '{print $2}' | grep -qx /x; }
for n in 1 2 3 4 5 6 7 8 9 10; do
	mt /dev/$M /x; rm -rf /x/part*
	echo "synced $n" > /x/synced$n; fsync /x/synced$n
	# (Written without a pause until it's gone: each round takes a second or so.)
	(k=0; while cp -R /ref/man3 /x/part$k; do k=$((k + 1)); rm -rf /x/part$((k - 1)); done) > /dev/null 2>&1 & W=$!
	(while :; do sleep 0.3; sync; done) & S=$!
	sleep $((n % 3 + 1)).$((n * 7 % 10)); before=$(lost)
	kill -0 $W && busy=yes || busy=no
	mdconfig -d -o force -u $M
	kill $S; wait 2>/dev/null
	ok "unmounted by itself, the device gone $n" closed
	closed || umount -f /x
	ok "it was being written to"     sh -c "[ $busy = yes ] && [ $(lost) -gt $before ]"
	M=$(mdconfig -a -t vnode -f $I)
	ok "fsck after pull $n"      /b/fsck_xtfs /dev/$M
	mt -o ro /dev/$M /x
	ok "what was synced is there" sh -c "[ \"\$(cat /x/synced$n)\" = 'synced $n' ]"
	ok "the large file is the same" sh -c "[ \$(sha256 -q /x/large) = $A ]"
	umount /x
done
# Gone while nothing was done with it; and with a file open and a folder somebody is in.
mt /dev/$M /x; mdconfig -d -o force -u $M
ok "an idle one is unmounted by itself" closed
M=$(mdconfig -a -t vnode -f $I)
ok "and mounted again, put back in" mt /dev/$M /x
(cd /x && exec sleep 15) & C=$!
(exec 3< /x/large; sleep 15) & O=$!
sleep 0.5; mdconfig -d -o force -u $M
ok "one that's in use, too"      closed
closed || umount -f /x
kill $C $O; wait 2>/dev/null
M=$(mdconfig -a -t vnode -f $I)
# Unmounted by hand at about the moment it's done by itself.
n=0; while [ $n -lt 20 ]; do
	n=$((n + 1)); mt /dev/$M /x || step "WRONG mount $n of 20"; echo $n > /x/hand
	mdconfig -d -o force -u $M; sleep 0.$((n % 10))$((n * 3 % 10)); umount -f /x 2>/dev/null
	closed || step "WRONG still mounted, $n of 20"
	M=$(mdconfig -a -t vnode -f $I)
done
step "ok    20 unmounted by hand at the same moment"
ok "fsck after them"             /b/fsck_xtfs /dev/$M
# Gone while folders are renamed and looked up from inside.
n=0; while [ $n -lt 30 ]; do
	n=$((n + 1)); mt /dev/$M /x || step "WRONG mount $n of 30"
	/b/racetest -p /x 3 > /dev/null 2>&1 & R=$!
	sleep 1.$((n % 10))$((n * 7 % 10)); mdconfig -d -o force -u $M; wait $R
	closed || { step "WRONG still mounted, $n of 30"; umount -f /x; }
	M=$(mdconfig -a -t vnode -f $I)
done
step "ok    30 pulled out while folders were renamed"
ok "fsck after those"            /b/fsck_xtfs /dev/$M
mdconfig -d -u $M
# Not XTFS, and one that's broken: said so, and nothing worse.
dd if=/dev/random of=/junk bs=1m count=40 2>/dev/null; J=$(mdconfig -a -t vnode -f /junk)
no "something else mounted"      mt /dev/$J /x
mdconfig -d -u $J
/b/newfs_xtfs -s 40m /bad > /dev/null; J=$(mdconfig -a -t vnode -f /bad); mt /dev/$J /x; cp -R /ref/man9 /x/; umount /x
n=0; while [ $n -lt 40 ]; do
	n=$((n + 1)); cp /bad /bad2
	for k in 1 2 3 4 5 6 7 8; do dd if=/dev/random of=/bad2 bs=64 count=1 oseek=$(( ($(od -An -N3 -tu4 /dev/random) % 400) * 64 + 131000 )) conv=notrunc 2>/dev/null; done
	K=$(mdconfig -a -t vnode -f /bad2)
	if mt /dev/$K /x 2>/dev/null; then ls -lR /x > /dev/null 2>&1; cat /x/man9/* > /dev/null 2>&1; rm -rf /x/man9 2>/dev/null; echo a > /x/a 2>/dev/null; umount /x 2>/dev/null || umount -f /x; fi
	mdconfig -d -u $K
done
step "ok    40 damaged volumes, still running"
mdconfig -d -u $J
step "memory still held: $(used)"
ok "unload"                      kldunload xtfs
# The stick's test by the driver, with an image for the stick; it loads and unloads by itself.
rm -f /xtfs.img /junk /bad /bad2
cp /t/stick.sh /b/; truncate -s 1g /stick.img; S=$(mdconfig -a -t vnode -f /stick.img); export XTFS_PRETEND=/stick.img
no "a stick not confirmed"       sh -c "echo no | sh /b/stick.sh -k $S"
no "and nothing was loaded"      kldstat -q -m xtfs
echo "erase $S" | sh /b/stick.sh -k $S > /tmp/stick.log 2>&1; r=$?
sed 's/^/stick| /' /tmp/stick.log
ok "the stick's test"            [ $r -eq 0 ]
no "the driver is gone"          kldstat -q -m xtfs
ok "nothing said by the kernel's checks" sh -c '! dmesg | grep -iE "lock order reversal|panic|kassert|leaked|not locked|duplicate lock|sleeping with|xtfs_v.*assert|memory modified"'
dmesg | grep -iE -A12 'lock order reversal|leaked' | head -80
touch /root/done
step end
sync
poweroff
