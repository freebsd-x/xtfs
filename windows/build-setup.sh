#!/bin/sh
# SPDX-License-Identifier: MIT
# xtfs-setup.exe, the installer for 64-bit Windows: sh windows/build-setup.sh ZIG WINFSP-INC WINFSP-MSI WINFSP-LICENSE [OUT]
# ZIG, WINFSP-INC: as for build.sh.
# WINFSP-MSI: WinFsp's own installer (winfsp-2.x.msi from https://github.com/winfsp/winfsp/releases).
# WINFSP-LICENSE: its License.txt. Both are carried in the installer unchanged, and neither is kept
# here: WinFsp is GPLv3, so whoever gives the installer to others has to say where its source is
# (https://github.com/winfsp/winfsp; the installed WinFsp-License.txt says so).
set -eu
[ $# -ge 4 ] || { sed -n '3,8s/^# //p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
zig=$1 inc=$2 msi=$(realpath "$3") lic=$(realpath "$4") out=${5:-xtfs-setup.exe}
case $out in /*) ;; *) out=$PWD/$out ;; esac
S=$(mktemp -d)
trap 'rm -rf "$S"' EXIT
F="-target x86_64-windows-gnu -std=c11 -O2 -Wall -Wextra -Werror -municode -s"
sh "$here/build.sh" "$zig" "$inc" "$S/xtfs.exe"
(cd "$here" && "$zig" cc $F -Wl,--subsystem,windows -o "$S/xtfs-tray.exe" tray.c -ladvapi32 -luser32 -lshell32)
cp "$msi" "$S/winfsp.msi"
cp "$here/../LICENSE" "$S/LICENSE.txt"
{ printf 'WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos.\r\nXTFS installs it unchanged, for its drives. Its source: https://github.com/winfsp/winfsp\r\nIts licence follows.\r\n\r\n'; cat "$lic"; } > "$S/WinFsp-License.txt"
(cd "$S" && "$zig" cc $F -Wl,--subsystem,windows -o "$out" "$here/setup.c" -ladvapi32 -luser32 -lshell32)
