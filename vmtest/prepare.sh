#!/bin/sh
# The tests in virtual machines, prepared (no root needed). Nothing is loaded here.
#   sh prepare.sh      then what it says at the end, as root
# They're put in $XTFS_VM (~/vm/xtfs if it isn't set). A kernel that checks itself is used too if
# it's there; it's built (from /usr/src, half an hour or so) by:
#   D=~/vm/xtfs/debug-kernel; mkdir -p $D; cp XTFSDEBUG $D/; cd /usr/src/sys/amd64/conf &&
#   config -s /usr/src/sys -d $D/obj $D/XTFSDEBUG && cd $D/obj && make depend && make kernel
set -eu
X=$(cd "$(dirname "$0")/.." && pwd); VM=${XTFS_VM:-$HOME/vm/xtfs}; DK=$VM/debug-kernel/obj
mkdir -p "$VM/build/tools"
(cd "$X/tools" && make B="$VM/build/tools" "$VM/build/tools/newfs_xtfs" "$VM/build/tools/fsck_xtfs" "$VM/build/tools/label_xtfs" "$VM/build/tools/mount_xtfs")
cc -O2 -w -o "$VM/build/tools/fsx" /usr/src/tools/regression/fsx/fsx.c
cc -O2 -Wall -Wextra -o "$VM/build/tools/racetest" "$X/vmtest/racetest.c"
cd_of() { # name, its module
	C=$VM/cd-$1; rm -rf "$C"; mkdir -p "$C"
	cp "$VM"/build/tools/newfs_xtfs "$VM"/build/tools/fsck_xtfs "$VM"/build/tools/label_xtfs "$VM"/build/tools/fsx "$VM"/build/tools/racetest "$C/"
	cp "$2" "$C/xtfs.ko"
	cp "$X/vmtest/kerneltest.sh" "$X/tests/stick.sh" "$C/"; cp "$X/vmtest/kernel-user-data" "$C/user-data"
	printf 'instance-id: xtfs-%s\nlocal-hostname: xtfs-%s\n' "$1" "$1" > "$C/meta-data"
	[ "$1" = checks ] && gzip -c "$DK/kernel" > "$C/kernel.gz"
	makefs -t cd9660 -o rockridge -o label=CIDATA "$VM/cd-$1.iso" "$C"
}
rm -f "$VM"/cd-*.iso
rm -rf "$VM/build/plain" "$VM/build/checks"      # (the builds of last time)
sh "$X/kernel/build.sh" "$VM/build/plain" > "$VM/build/plain.log" 2>&1 || { tail -5 "$VM/build/plain.log"; exit 1; }
cd_of plain "$(find "$VM/build/plain" -name xtfs.ko)"
if [ -f "$DK/kernel" ]; then
	sh "$X/kernel/build.sh" "$VM/build/checks" KERNBUILDDIR="$DK" > "$VM/build/checks.log" 2>&1 || { tail -5 "$VM/build/checks.log"; exit 1; }
	cd_of checks "$(find "$VM/build/checks" -name xtfs.ko)"
fi
C=$VM/cd-tools; rm -rf "$C"; mkdir -p "$C"
for t in newfs_xtfs fsck_xtfs mount_xtfs fsx; do cp "$VM/build/tools/$t" "$C/"; done
cp "$X/tests/stick.sh" "$C/"
cp "$X/vmtest/tools-user-data" "$C/user-data"
# (And the test of a real stick, with its programs, in a folder of its own.)
rm -rf "$VM/stick"; mkdir -p "$VM/stick"
for t in newfs_xtfs fsck_xtfs mount_xtfs fsx racetest; do cp "$VM/build/tools/$t" "$VM/stick/"; done
cp "$X/tests/stick.sh" "$VM/cd-plain/xtfs.ko" "$VM/stick/"
printf 'instance-id: xtfs-tools\nlocal-hostname: xtfs-tools\n' > "$C/meta-data"
makefs -t cd9660 -o rockridge -o label=CIDATA "$VM/cd-tools.iso" "$C"
cp "$X/vmtest/run.sh" "$VM/run.sh"
ls -l "$VM"/cd-*.iso
echo "ready: sudo sh $VM/run.sh"
