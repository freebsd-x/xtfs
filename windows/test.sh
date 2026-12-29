#!/bin/sh
# SPDX-License-Identifier: MIT
# What can be tested of the Windows version on FreeBSD: sh windows/test.sh [FOLDER-FOR-THE-PROGRAMS]
set -eu
cd "$(dirname "$0")"
O=${1:-$(mktemp -d)}
F="-std=c11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined"
cc $F -o "$O/namestest" namestest.c names.c ../lib/*.c
cc $F -fshort-wchar -include fake/wchar16.h -Wno-incompatible-library-redeclaration -Dwcscspn=t_cspn -Dwcscpy=t_cpy -Dwcscat=t_cat -Ifake \
    -o "$O/winfstest" winfstest.c winfs.c names.c ../lib/*.c
cc $F -o "$O/watchtest" watchtest.c watch.c
cc $F -o "$O/gpttest" gpttest.c gpt.c
"$O/namestest"
"$O/gpttest"
"$O/watchtest"
for seed in 1 2 3; do "$O/winfstest" $seed; done
