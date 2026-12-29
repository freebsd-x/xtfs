#!/bin/sh
# xtfs.ko in virtual machines (root: bhyve), one with FreeBSD's kernel and one with a kernel that
# checks itself, side by side; then the tools (mount_xtfs, by fusefs) in a third. Nothing is loaded, mounted or changed on this computer but bhyve's
# module (vmm) and this folder, where prepare.sh put it. It needs bhyve's UEFI firmware (the package
# edk2-bhyve) and FreeBSD's cloud image (BASIC-CLOUDINIT-ufs, raw), IMG.
#   sudo sh run.sh      or  sudo env IMG=/where/it/is.raw sh run.sh
set -u
VM=$(cd "$(dirname "$0")" && pwd)
IMG=${IMG:-$VM/../xdrm/FreeBSD-15.1-RELEASE-amd64-BASIC-CLOUDINIT-ufs.raw}
FW=/usr/local/share/uefi-firmware/BHYVE_UEFI.fd
[ "$(id -u)" -eq 0 ] || { echo "run as root: sudo sh $0" >&2; exit 1; }
for f in "$FW" "$IMG"; do [ -f "$f" ] || { echo "missing: $f" >&2; exit 1; }; done
# All of them, or those named:  run.sh tools  (desktop: only if the desktop's own test was prepared,
# core/xserver/tests/vm in github.com/freebsd-x/xserver)
WHICH=" ${*:-plain checks tools desktop} "
wants() { case "$WHICH" in *" $1 "*) [ -f "$VM/cd-$1.iso" ];; *) false;; esac; }
kldstat -q -m vmm || kldload vmm || exit 1
one() { # name, port, seconds at most
	NAME=xtfs$1 OUT=$VM/run-$1 LOG=$VM/run-$1/serial.log
	rm -rf "$OUT"; mkdir -p "$OUT"; cp "$IMG" "$OUT/disk.raw"; : > "$LOG"
	# (A machine that wants an empty second disk: vtbd1.)
	SECOND=; [ ! -f "$VM/second-$1" ] || { truncate -s 3g "$OUT/second.raw"; SECOND="-s 5,virtio-blk,$OUT/second.raw"; }
	end=$(( $(date +%s) + $3 )) seen=0 starts=0
	# (A guest that restarts itself ends bhyve with 0: it's started again.)
	while [ $starts -lt 4 ] && [ "$(date +%s)" -lt $end ] && ! grep -q 'XTFS-VM: end' "$LOG"; do
		starts=$((starts + 1))
		bhyvectl --destroy --vm=$NAME 2>/dev/null
		bhyve -c 2 -m 1G -H -w -A -s 0,hostbridge -s 3,ahci-cd,"$VM/cd-$1.iso" -s 4,virtio-blk,"$OUT/disk.raw" $SECOND \
		    -s 29,fbuf,tcp=127.0.0.1:$2,w=800,h=600 -s 31,lpc -l com1,stdio -l bootrom,$FW $NAME >> "$LOG" 2>&1 < /dev/null &
		PID=$!
		while kill -0 $PID 2>/dev/null && [ "$(date +%s)" -lt $end ]; do
			sleep 1
			n=$(grep -c 'XTFS-VM:' "$LOG")
			[ "$n" -gt $seen ] && { grep 'XTFS-VM:' "$LOG" | tail -n +$((seen + 1)) | tr -d '\r' | sed "s/^.*XTFS-VM:/$1:/"; seen=$n; }
			grep -q 'XTFS-VM: end' "$LOG" && { sleep 8; break; }
		done
		kill $PID 2>/dev/null; wait $PID 2>/dev/null
	done
	bhyvectl --destroy --vm=$NAME 2>/dev/null
	rm -f "$OUT/disk.raw" "$OUT/second.raw"
	chown -R "$(stat -f %u "$VM")" "$OUT"
}
# (The user-space tools after that: two machines at a time.)
{ wants plain && one plain 5979 1500; wants tools && one tools 5979 900; wants desktop && one desktop 5979 900; } &
wants checks && one checks 5980 1800 &
wait
for k in plain checks tools desktop; do
	L=$VM/run-$k/serial.log; wants $k || continue
	echo "=> $k: wrong $(grep -c 'XTFS-VM: WRONG' "$L"), ok $(grep -c 'XTFS-VM: ok' "$L"), panics $(grep -c '^panic:' "$L")$(grep -q 'XTFS-VM: end' "$L" || echo ', and it did NOT get to the end')"
done
