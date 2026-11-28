#!/bin/sh
# What each retro_run tells the frontend. Builds swdraw and avtrace,
# skips when the core is absent, and holds every run to timeout 300.
# The trace without the last frame hash is expect/<case>.off.txt.
# Recorded fps is 59.9401. Interlaced cases record frame 640x448.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) CORE="$ROOT/pcsx2_libretro.dll";   LIBS="" ;;
	Darwin)               CORE="$ROOT/pcsx2_libretro.dylib"; LIBS="" ;;
	*)                    CORE="$ROOT/pcsx2_libretro.so";    LIBS="-ldl" ;;
esac
CORE=${LRPS2_CORE:-$CORE}

RUN=""
case "$("${CC:-cc}" -dumpmachine 2>/dev/null)" in
	aarch64*)
		if [ "$(uname -m 2>/dev/null)" != aarch64 ]; then
			RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"
		fi ;;
esac

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

cc_one() {
	if ! ${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
		-I "$ROOT/libretro/libretro-common/include" \
		-o "$1" "$2" $LIBS >"$TMP/cc.log" 2>&1; then
		cat "$TMP/cc.log"
		exit 1
	fi
	if grep -E 'warning:|error:' "$TMP/cc.log" >/dev/null; then
		cat "$TMP/cc.log"
		exit 1
	fi
}
cc_one "$TMP/swdraw" "$ROOT/tests/swdraw/main.c"
cc_one "$TMP/avtrace" "$DIR/main.c"

if [ ! -f "$CORE" ]; then
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi

CASES="present scan_field scan_noninterlaced interlace_frame_fade interlace_field_fade frame_low display_large"
for c in $CASES; do
	timeout 300 $RUN "$TMP/swdraw" --bios "$TMP/$c.bin" "$c" >"$TMP/$c.meta"
	frames=$(sed -n 's/^frames //p' "$TMP/$c.meta")
	if [ -z "$frames" ] || [ ! -f "$TMP/$c.bin" ]; then
		echo "avtrace: $c: swdraw --bios printed no frame count"
		cat "$TMP/$c.meta"
		exit 1
	fi
	d=$(mktemp -d "$TMP/run.XXXXXX")
	if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/$c.bin" "$frames" >"$TMP/$c.trace" 2>"$TMP/$c.err"; then
		echo "avtrace: $c: run failed"
		cat "$TMP/$c.err" "$TMP/$c.trace"
		exit 1
	fi
	sed 's/ last [0-9a-f][0-9a-f]*$//' "$TMP/$c.trace" >"$TMP/$c.got"
	if ! diff -u "$DIR/expect/$c.off.txt" "$TMP/$c.got"; then
		echo "avtrace: $c: trace differs from expect/$c.off.txt"
		exit 1
	fi
	echo "avtrace: $c ok"
done

# 16/9 prints as 1.7778. These images' first announce is system av info.
frames=$(sed -n 's/^frames //p' "$TMP/present.meta")
d=$(mktemp -d "$TMP/wide.XXXXXX")
if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/present.bin" "$frames" \
	'pcsx2_widescreen_hint=enabled (16:9)' >"$TMP/wide.trace" 2>"$TMP/wide.err"; then
	echo "avtrace: geometry: run failed"
	cat "$TMP/wide.err" "$TMP/wide.trace"
	exit 1
fi
if ! grep -Eq '^run [0-9]+ geometry 640x448 aspect 1\.7778$' "$TMP/wide.trace"; then
	echo "avtrace: geometry: expected 'run N geometry 640x448 aspect 1.7778'"
	cat "$TMP/wide.trace"
	exit 1
fi
echo "avtrace: geometry ok"
