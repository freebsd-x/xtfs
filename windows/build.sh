#!/bin/sh
# SPDX-License-Identifier: MIT
# xtfs.exe for 64-bit Windows, made on FreeBSD (or anywhere): sh windows/build.sh ZIG WINFSP-INC [OUT]
# ZIG: the compiler from https://ziglang.org (it has MinGW's headers and libraries in it).
# WINFSP-INC: the `inc` folder of https://github.com/winfsp/winfsp (its headers only, GPLv3 with
# an exception for free software; nothing of it is copied here).
set -eu
[ $# -ge 2 ] || { sed -n '3,6s/^# //p' "$0"; exit 2; }
cd "$(dirname "$0")"
exec "$1" cc -target x86_64-windows-gnu -std=c11 -O2 -Wall -Wextra -Werror -municode -s \
    -isystem "$2" -o "${3:-xtfs.exe}" xtfs.c service.c watch.c winfs.c windisk.c gpt.c names.c ../lib/*.c -ladvapi32 -luser32 -lshell32
