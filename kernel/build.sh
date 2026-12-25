#!/bin/sh
# Builds xtfs.ko in the folder given (nothing is loaded): sh build.sh FOLDER [make's arguments]
set -eu
K=$(cd "$(dirname "$0")" && pwd); O=$1; shift
mkdir -p "$O"
exec env MAKEOBJDIRPREFIX="$O" sh -c 'cd "$1" && shift && make obj >/dev/null && exec make "$@"' sh "$K" "$@"
