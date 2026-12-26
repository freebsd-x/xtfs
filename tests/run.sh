#!/bin/sh
# The library and the tools on image files, about a minute; no root needed.  sh tests/run.sh [folder]
set -eu
T=$(cd "$(dirname "$0")" && pwd); B=${1:-$(mktemp -d -t xtfs)}; mkdir -p "$B"
L="$T/../lib/map.c $T/../lib/node.c $T/../lib/dir.c $T/../lib/volume.c $T/../lib/check.c"
S="-std=c11 -O1 -g -I$T/../lib -fsanitize=address,undefined -fno-sanitize-recover=undefined"
cc $S -DBLOCKS=100000 -o "$B/cuttest" "$T/cuttest.c" $L
cc $S -o "$B/hardtest" "$T/hardtest.c" $L
(cd "$T/../tools" && make B="$B" > /dev/null)
"$B/cuttest" 21 6
"$B/cuttest" 22 6
"$B/hardtest" pieces
"$B/hardtest" names
"$B/hardtest" memory 8
"$B/hardtest" harm 5
"$B/newfs_xtfs" -s 128m -L Stick "$B/test.img"
[ "$("$B/label_xtfs" "$B/test.img")" = Stick ]
"$B/label_xtfs" "$B/test.img" "사진 2026"
[ "$("$B/label_xtfs" "$B/test.img")" = "사진 2026" ]
! "$B/label_xtfs" "$B/test.img" "$(printf '%065d' 0)" 2> /dev/null
! "$B/label_xtfs" "$B/test.img" "$(printf 'two\nlines')" 2> /dev/null
[ "$("$B/label_xtfs" "$B/test.img")" = "사진 2026" ]
"$B/label_xtfs" "$B/test.img" ""
[ -z "$("$B/label_xtfs" "$B/test.img")" ]
"$B/servetest" "$B/test.img"
"$B/label_xtfs" "$B/test.img" "Full"
[ "$("$B/label_xtfs" "$B/test.img")" = Full ]
"$B/fsck_xtfs" "$B/test.img"
rm -f "$B/test.img"
echo "all right"
