#!/bin/sh
# build.sh BEFORE AFTER OUT : the comparison programs for two versions of the tracker, on a lab machine.
# BEFORE and AFTER are source folders (each with core/ScrollTracker.* and core/UnevenLines.*), OUT is a new folder.
set -eu
here=$(cd "$(dirname "$0")" && pwd); mkdir -p "$3"
flags="-std=c++20 -O2 -fPIC -I$here"
for pair in "A $1" "B $2"; do
  letter=${pair%% *}; src=${pair#* }
  for f in "$src/core/ScrollTracker.cpp" "$src/core/UnevenLines.cpp" "$here/adapt.cpp"; do
    # shellcheck disable=SC2086
    g++ $flags -I"$src" -Dputgd="putgd$letter" -DV="$letter" -c "$f" -o "$3/$letter-$(basename "$f" .cpp).o"
  done
done
# shellcheck disable=SC2086
g++ $flags "$here/scenes.cpp" "$3"/[AB]-*.o -o "$3/scenes"
# shellcheck disable=SC2086,SC2046
g++ $flags $(pkg-config --cflags Qt6Gui) "$here/both.cpp" "$3"/[AB]-*.o -o "$3/both" $(pkg-config --libs Qt6Gui)
# shellcheck disable=SC2086
g++ $flags -I"$1" "$here/play.cpp" "$1"/core/ScrollTracker.cpp "$1"/core/UnevenLines.cpp -o "$3/play-before"
# shellcheck disable=SC2086
g++ $flags -I"$2" "$here/play.cpp" "$2"/core/ScrollTracker.cpp "$2"/core/UnevenLines.cpp -o "$3/play-after"
