#!/bin/sh
# What each picture tells the frontend. Builds swdraw and avtrace,
# skips when the core is absent, and holds every run to timeout 300.
# The trace without "null N" and the last frame hash is expect/<case>.off.txt.
# Recorded fps is 59.9401. Interlaced cases record frame 640x448.
# The crt_* cases record today's trace with the option off.
# expect/<case>.on.txt is the same run with pcsx2_crt_native=enabled.
# Frame sizes there are the mode table: 640x448, 640x224, 640x512, 640x256.
# frame_low and display_large are 640x480: they write no video mode.
# crt_letterbox is 640x448. Bars and weave are checked on that run.
# crt_switch is 480i, then 240p, then 480i. Its expect files are the
# mode table and the BIOS full grids.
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
	out=$1
	src=$2
	shift 2
	if ! ${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
		-I "$ROOT/libretro/libretro-common/include" \
		-o "$out" "$src" $LIBS "$@" >"$TMP/cc.log" 2>&1; then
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
# A null frame must not change the compared trace. No PS2 core required.
cc_one "$TMP/stub.so" "$DIR/stub.c" -shared -fPIC
: > "$TMP/empty"
stub_run() {
	d=$(mktemp -d -p "$TMP")
	AVTRACE_NULL=$1 timeout 300 $RUN "$TMP/avtrace" "$TMP/stub.so" "$d" "$TMP/empty" "$2" >"$3" 2>"$TMP/stub.err"
}
stub_run 0 1 "$TMP/plain" && stub_run 1 1 "$TMP/late" || { echo "avtrace: stub run failed"; exit 1; }
sed 's| null [0-9][0-9]*||; s| last [0-9a-f][0-9a-f]*||' "$TMP/plain" >"$TMP/plain.s"
sed 's| null [0-9][0-9]*||; s| last [0-9a-f][0-9a-f]*||' "$TMP/late" >"$TMP/late.s"
diff -q "$TMP/plain.s" "$TMP/late.s" >/dev/null || { echo "avtrace: a null frame changed the trace"; diff -u "$TMP/plain.s" "$TMP/late.s"; exit 1; }
echo "avtrace: null ok"
# A null between two pictures must not change the compared trace.
stub_run 0 2 "$TMP/two" && stub_run 4 2 "$TMP/mid" || { echo "avtrace: stub run failed"; exit 1; }
sed 's| null [0-9][0-9]*||; s| last [0-9a-f][0-9a-f]*||' "$TMP/two" >"$TMP/two.s"
sed 's| null [0-9][0-9]*||; s| last [0-9a-f][0-9a-f]*||' "$TMP/mid" >"$TMP/mid.s"
diff -q "$TMP/two.s" "$TMP/mid.s" >/dev/null || { echo "avtrace: a null frame changed the trace"; diff -u "$TMP/two.s" "$TMP/mid.s"; exit 1; }
grep -q 'null 0 last' "$TMP/two" && grep -q 'null 1 last' "$TMP/mid" || { echo "avtrace: no null between pictures"; cat "$TMP/two" "$TMP/mid"; exit 1; }
echo "avtrace: between ok"
stub_run 2 30 "$TMP/none" || { echo "avtrace: null-only run did not end"; exit 1; }
grep -q 'null 8' "$TMP/none" && grep -q 'end pics 0' "$TMP/none" || { echo "avtrace: null-only bound"; cat "$TMP/none"; exit 1; }
echo "avtrace: nodisplay ok"
stub_run 3 2 "$TMP/bound" && { echo "avtrace: a missing picture was not a failure"; exit 1; }
grep -q 'picture 2 did not arrive' "$TMP/stub.err" || { echo "avtrace: bound had no picture line"; exit 1; }
echo "avtrace: bound ok"
# A picture from retro_load_game is not inside retro_run.
d=$(mktemp -d -p "$TMP")
if AVTRACE_NULL=5 timeout 300 $RUN "$TMP/avtrace" "$TMP/stub.so" "$d" "$TMP/empty" 1 avtrace_inside=1 \
	>"$TMP/outside.trace" 2>"$TMP/outside.err"; then
	echo "avtrace: a frame outside retro_run was accepted"
	exit 1
fi
grep -q 'avtrace: frame outside retro_run' "$TMP/outside.err" || {
	echo "avtrace: outside: missing failure line"
	cat "$TMP/outside.err"
	exit 1
}
echo "avtrace: outside ok"
if [ ! -f "$CORE" ]; then
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi
# pcsx2_crt_native: values disabled and enabled, default disabled.
timeout 300 $RUN "$TMP/avtrace" --crt-native "$CORE"
CASES="present scan_field scan_noninterlaced interlace_frame_fade interlace_field_fade frame_low display_large \
	crt_ntsc_480i crt_ntsc_240p crt_pal_576i crt_pal_288p crt_letterbox crt_switch"
for c in $CASES; do
	timeout 300 $RUN "$TMP/swdraw" --bios "$TMP/$c.bin" "$c" >"$TMP/$c.meta"
	frames=$(sed -n 's/^frames \(.*\)/\1/p' "$TMP/$c.meta")
	if [ -z "$frames" ] || [ ! -f "$TMP/$c.bin" ]; then
		echo "avtrace: $c: swdraw --bios printed no frame count"
		cat "$TMP/$c.meta"
		exit 1
	fi
	d=$(mktemp -d -p "$TMP")
	opt=
	[ "$c" = display_large ] && opt=pcsx2_deinterlace_mode=Off
	[ "$c" = crt_switch ] && opt=avtrace_inside=1
	if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/$c.bin" "$frames" $opt >"$TMP/$c.trace" 2>"$TMP/$c.err"; then
		echo "avtrace: $c: run failed"
		cat "$TMP/$c.err" "$TMP/$c.trace"
		exit 1
	fi
	sed 's| null [0-9][0-9]*||; s| last [0-9a-f][0-9a-f]*||' "$TMP/$c.trace" >"$TMP/$c.got"
	if ! diff -u "$DIR/expect/$c.off.txt" "$TMP/$c.got"; then
		echo "avtrace: $c: trace differs from expect/$c.off.txt"
		exit 1
	fi
	echo "avtrace: $c ok"
done
# The option on. Frame sizes are the mode table. Bars and weave are
# named on stderr when they fail; the trace is still compared.
for c in $CASES; do
	frames=$(sed -n 's/^frames \(.*\)/\1/p' "$TMP/$c.meta")
	d=$(mktemp -d -p "$TMP")
	on=pcsx2_crt_native=enabled
	[ "$c" = crt_switch ] && on="$on;avtrace_inside=1"
	case $c in
		crt_letterbox) on="$on;avtrace_check=bars" ;;
		interlace_frame_fade|interlace_field_fade) on="$on;avtrace_check=weave" ;;
	esac
	[ "$c" = display_large ] && on="pcsx2_deinterlace_mode=Off;$on"
	rc=0
	timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/$c.bin" "$frames" "$on" >"$TMP/$c.on.trace" 2>"$TMP/$c.on.err" || rc=$?
	sed 's| null [0-9][0-9]*||; s| last [0-9a-f][0-9a-f]*||' "$TMP/$c.on.trace" >"$TMP/$c.on.got"
	if [ "$rc" -ne 0 ]; then
		echo "avtrace: $c on: run failed"
		if ! grep -E '^avtrace: (bars|weave|check):' "$TMP/$c.on.err"; then
			cat "$TMP/$c.on.err" "$TMP/$c.on.trace"
		fi
	fi
	if ! diff -u "$DIR/expect/$c.on.txt" "$TMP/$c.on.got"; then
		echo "avtrace: $c: trace differs from expect/$c.on.txt"
		rc=1
	fi
	if [ "$rc" -ne 0 ]; then
		exit 1
	fi
	echo "avtrace: $c on ok"
done
# A null on every try means the switch dropped a vsync. Stop at the
# first end line that says null 0. The compare above is the first try.
frames=$(sed -n 's/^frames \(.*\)/\1/p' "$TMP/crt_switch.meta")
null_ok=0
if grep -Eq '^end pics [0-9]+ null 0 ' "$TMP/crt_switch.on.trace"; then
	null_ok=1
fi
n=1
while [ "$null_ok" -eq 0 ] && [ "$n" -le 4 ]; do
	d=$(mktemp -d -p "$TMP")
	if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/crt_switch.bin" "$frames" \
		'pcsx2_crt_native=enabled;avtrace_inside=1' >"$TMP/crt_switch.null.$n" 2>"$TMP/crt_switch.null.$n.err"; then
		echo "avtrace: crt_switch on: null run failed"
		cat "$TMP/crt_switch.null.$n.err" "$TMP/crt_switch.null.$n"
		exit 1
	fi
	if grep -Eq '^end pics [0-9]+ null 0 ' "$TMP/crt_switch.null.$n"; then
		null_ok=1
	fi
	n=$((n + 1))
done
if [ "$null_ok" -eq 0 ]; then
	echo "avtrace: crt_switch presents a null frame with the option on"
	exit 1
fi
echo "avtrace: crt_switch null ok"
# Twenty option-on runs. Nulls aside, one early or late announce fails.
n=1
while [ "$n" -le 20 ]; do
	d=$(mktemp -d -p "$TMP")
	if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/crt_switch.bin" "$frames" \
		'pcsx2_crt_native=enabled;avtrace_inside=1' >"$TMP/crt_switch.same.$n" 2>"$TMP/crt_switch.same.$n.err"; then
		echo "avtrace: crt_switch: run $n failed"
		cat "$TMP/crt_switch.same.$n.err"
		exit 1
	fi
	sed 's| null [0-9][0-9]*||; s| last [0-9a-f][0-9a-f]*||' "$TMP/crt_switch.same.$n" >"$TMP/crt_switch.same.$n.got"
	if ! diff -q "$DIR/expect/crt_switch.on.txt" "$TMP/crt_switch.same.$n.got" >/dev/null; then
		echo "avtrace: crt_switch: run $n trace differs"
		diff -u "$DIR/expect/crt_switch.on.txt" "$TMP/crt_switch.same.$n.got"
		exit 1
	fi
	n=$((n + 1))
done
echo "avtrace: crt_switch same ok"
# A lent buffer is taken back when the rate is announced. The trace
# is the same file either way. Pitch is the width times four.
lend_case() {
	c=$1
	side=$2
	frames=$(sed -n 's/^frames \(.*\)/\1/p' "$TMP/$c.meta")
	d=$(mktemp -d -p "$TMP")
	if [ "$side" = on ]; then
		opt="pcsx2_crt_native=enabled;avtrace_lend=1"
		exp="$DIR/expect/$c.on.txt"
	else
		opt="avtrace_lend=1"
		exp="$DIR/expect/$c.off.txt"
	fi
	if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/$c.bin" "$frames" "$opt" \
		>"$TMP/lend.$c.$side" 2>"$TMP/lend.$c.$side.err"; then
		echo "avtrace: lend: $c $side failed"
		cat "$TMP/lend.$c.$side.err"
		exit 1
	fi
	sed 's| null [0-9][0-9]*||; s| last [0-9a-f][0-9a-f]*||' "$TMP/lend.$c.$side" >"$TMP/lend.$c.$side.got"
	if ! diff -q "$exp" "$TMP/lend.$c.$side.got" >/dev/null; then
		echo "avtrace: lend: $c $side trace differs"
		diff -u "$exp" "$TMP/lend.$c.$side.got"
		exit 1
	fi
	echo "avtrace: lend $c $side ok"
}
lend_case crt_switch on
lend_case crt_switch off
lend_case crt_pal_288p on
lend_case crt_pal_288p off
# A second load in this process must announce the emulated rate again.
d=$(mktemp -d -p "$TMP")
if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/crt_ntsc_240p.bin" 4 \
	'pcsx2_crt_native=enabled;avtrace_reload=1' >"$TMP/reload.trace" 2>"$TMP/reload.err"; then
	echo "avtrace: reload: run failed"
	cat "$TMP/reload.err"
	exit 1
fi
echo "avtrace: reload ok"
# A reset must announce the emulated rate, not the boot rate.
d=$(mktemp -d -p "$TMP")
if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/crt_ntsc_240p.bin" 4 \
	'pcsx2_crt_native=enabled;avtrace_reset=1' >"$TMP/reset.trace" 2>"$TMP/reset.err"; then
	echo "avtrace: reset: run failed"
	cat "$TMP/reset.err"
	exit 1
fi
echo "avtrace: reset ok"
# 16/9 prints as 1.7778. These images' first announce is system av info.
frames=$(sed -n 's/^frames \(.*\)/\1/p' "$TMP/present.meta")
d=$(mktemp -d -p "$TMP")
if ! timeout 300 $RUN "$TMP/avtrace" "$CORE" "$d" "$TMP/present.bin" "$frames" \
	'pcsx2_widescreen_hint=enabled (16:9)' >"$TMP/wide.trace" 2>"$TMP/wide.err"; then
	echo "avtrace: geometry: run failed"
	cat "$TMP/wide.err" "$TMP/wide.trace"
	exit 1
fi
if ! grep -Eq '^av0 base 640x448 max 720x576 aspect 1\.7778 fps 59\.9401 rate 48000$' "$TMP/wide.trace"; then
	echo "avtrace: geometry: av0 aspect is not 1.7778"
	cat "$TMP/wide.trace"
	exit 1
fi
if ! grep -Eq '^pic [0-9]+ geometry 640x448 aspect 1\.7778$' "$TMP/wide.trace"; then
	echo "avtrace: geometry: expected 'pic N geometry 640x448 aspect 1.7778'"
	cat "$TMP/wide.trace"
	exit 1
fi
echo "avtrace: geometry ok"
# The reported maximum holds a 711-wide frame and a 576-tall PAL
# overscan frame, with the option off and on. Base stays 640x448 NTSC
# and 640x512 PAL. These traces are the runs above.
av_max_line() {
	label=$1
	file=$2
	pattern=$3
	want_bw=$4
	want_bh=$5
	line=$(grep -E "$pattern" "$file" | head -n 1 || true)
	if [ -z "$line" ]; then
		echo "avtrace: max: $label: no line"
		return 1
	fi
	set -- $(printf '%s\n' "$line" | sed -n 's/.*base \([0-9][0-9]*\)x\([0-9][0-9]*\) max \([0-9][0-9]*\)x\([0-9][0-9]*\).*/\1 \2 \3 \4/p')
	bw=$1
	bh=$2
	mw=$3
	mh=$4
	if [ -z "$mw" ] || [ "$bw" != "$want_bw" ] || [ "$bh" != "$want_bh" ] \
		|| [ "$mw" -lt 720 ] || [ "$mh" -lt 576 ] || [ "$mw" -lt 711 ]; then
		echo "avtrace: max: $label: base ${bw}x${bh} max ${mw}x${mh}, expected base ${want_bw}x${want_bh} and max at least 720x576 (a 711-wide frame and a 576-tall frame fit)"
		return 1
	fi
	return 0
}
av_max_line "option off NTSC" "$TMP/present.trace" '^av0 ' 640 448 \
	&& av_max_line "option on NTSC" "$TMP/crt_ntsc_480i.on.trace" '^av0 ' 640 448 \
	&& av_max_line "option off PAL" "$TMP/crt_pal_576i.trace" '^pic 2 avinfo ' 640 512 \
	&& av_max_line "option on PAL" "$TMP/crt_pal_576i.on.trace" '^pic 1 avinfo ' 640 512 \
	|| exit 1
echo "avtrace: max ok"
