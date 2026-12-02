#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# libweb's native checks, built with the host compiler and the sanitizers.
#   sh tools/tests/web/run.sh OUTDIR [WPT_PARSING_DIR] [FUZZ_ITERATIONS]
# OUTDIR: a new directory for the binaries and the generated images.
# WPT_PARSING_DIR: web-platform-tests' html/syntax/parsing (the html5lib
#   tree-construction tests); without it that part is skipped. To get it:
#   git clone --depth 1 --filter=blob:none --sparse https://github.com/web-platform-tests/wpt.git
#   git -C wpt sparse-checkout set html/syntax/parsing
set -e
O=${1:?usage: run.sh OUTDIR [WPT_PARSING_DIR] [FUZZ_ITERATIONS]}
W=$2
N=${3:-20000}
CC=${HOSTCC:-cc}
F="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Ilibweb -Ilibgfx -Ilibarc -Ilibui -Ilibuconf"
WEB="libweb/dom.c libweb/html.c libweb/entities.c libweb/css.c libweb/net.c libweb/style.c libweb/image.c libweb/layout.c libweb/paint.c libgfx/gfx.c libgfx/ttf.c libarc/*.c"
T=tools/tests/web
mkdir -p "$O"
export ASAN_OPTIONS=detect_leaks=0
$CC $F -o "$O/html5lib" $T/html5lib.c $T/stubs.c $WEB -lm
$CC $F -o "$O/fuzz" $T/fuzz.c $T/stubs.c $WEB -lm
$CC $F -o "$O/imgfuzz" $T/imgfuzz.c $T/stubs.c $WEB -lm
$CC $F -o "$O/imgdump" $T/imgdump.c $T/stubs.c $WEB -lm
if [ -n "$W" ]; then find "$W" -name '*.dat' | sort | xargs "$O/html5lib" | tail -1; fi
"$O/fuzz" "$N"
python3 $T/imggen.py "$O/img"
python3 $T/imgcompare.py "$O/imgdump" "$O"/img/*.png "$O"/img/*.jpg
"$O/imgfuzz" 1500 "$O"/img/*.png "$O"/img/*.jpg
