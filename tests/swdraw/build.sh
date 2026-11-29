#!/bin/sh
# GS draws on the software renderer, through the built core on a
# synthetic BIOS image: each case's packet is drawn while 30 frames run,
# and the process must survive and keep presenting. Against a core built
# with SANITIZER=address,undefined (LRPS2_CORE=...), an out-of-bounds
# access in the renderer fails the case too.
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one the harness is still compiled and the
# run is skipped.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) CORE="$ROOT/pcsx2_libretro.dll";   LIBS="" ;;
	Darwin)               CORE="$ROOT/pcsx2_libretro.dylib"; LIBS="" ;;
	*)                    CORE="$ROOT/pcsx2_libretro.so";    LIBS="-ldl" ;;
esac
CORE=${LRPS2_CORE:-$CORE}

# An AArch64 harness (CC an AArch64 compiler) runs an AArch64 core: under
# qemu off AArch64 hardware, and given longer there.
RUN=""
LIMIT=300
case "$("${CC:-cc}" -dumpmachine 2>/dev/null)" in
	aarch64*)
		if [ "$(uname -m 2>/dev/null)" != aarch64 ]; then
			RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"
			LIMIT=1800
		fi ;;
esac

# (one case, the build's own: build.sh --one case[:threads], SCRATCH set;
# its output is $SCRATCH/case.out, or case.mt.out on extra rasterizers,
# and case.out.fail or case.mt.out.fail marks a failure)
if [ "${1:-}" = --one ]; then
	c=${2%%:*}
	t=${2#*:}
	suffix=""
	if [ -n "${SWDRAW_CRT:-}" ]; then suffix=".crt"; fi
	if [ "$t" = "$2" ]; then t=""; out="$SCRATCH/$c$suffix.out"; else out="$SCRATCH/$c$suffix.mt.out"; fi
	d=$(mktemp -d "$SCRATCH/run.XXXXXX")
	if ! timeout $LIMIT $RUN "$DIR/swdraw" "$CORE" "$d" "$c" $t > "$out" 2>&1; then
		: > "$out.fail"
	fi
	rm -rf "$d"
	exit 0
fi

${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$DIR/swdraw" "$DIR/main.c" $LIBS
echo "built: $DIR/swdraw"

if [ ! -f "$CORE" ]; then
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
failed=0
# The picture line stays "swdraw:" unless the option is on. The GS-block
# line is printed only when this is set, under "swdraw-crt:".
unset SWDRAW_CRT
export SWDRAW_GS_HASH=1

JOBS=${SWDRAW_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)}
CASES="aa1_small aa1_triangle aa1_triangle_2x aa1_line aa1_line_2x mip_tw8 mip_tw11 mip_tw11_2x \
	display_large display_large_2x frame_ct32 frame_after_t4 frame_ct32_2x frame_after_t4_2x copy_then_upload readback_t4hh dest_alpha many_copies upload_short upload_whole upload_split upload_clut_between upload_busy upload_busy_blocks many_textures many_textures_loop readback_parts column_passes alpha_under_depth alpha_under_depth_wide alpha_under_depth_strip alpha_under_depth_big mip_shaded alpha_dirtied_parked depth_narrowed width_overwritten blur_in_place fbfx_field_blur fbfx_field_blur_2x palette_engulfed block_offset_read engulfed_alpha palette_bilinear palette_bilinear_drawn palette_shaded big_triangles culled_strip culled_fan many_sprites present points nine_frames fb_wrap uv_huge offset_reload vram_wrap_read frame_on_depth dirty_whole_target wrap_gradient depth_texture_far move_width_change frame_on_depth32 depth_states shuffle_left_of_offset split_clear_no_display frame_low frame_low_odd frame_low_odd_2x \
	gif_nloop_past_data dual_blend date_no_depth_full t4_from_target t4_from_target_page t4_from_target_shaded texture_rewind draw_once \
	feedback_chain feedback_own_pixel feedback_runs \
	ram_code_rewind ram_code_reset"
# (a few again on four rasterizers)
MT="aa1_triangle mip_tw8 mip_shaded frame_ct32_2x display_large wrap_gradient"
# Each case in a directory of its own, as many at a time as there are
# processors (SWDRAW_JOBS); "case:3" runs it on three extra rasterizers,
# which split the rows between them.
export SCRATCH
{
	for c in $CASES; do echo "$c"; done
	for c in $MT; do echo "$c:3"; done
} | xargs -P "$JOBS" -I{} sh "$DIR/build.sh" --one {}

for c in $CASES; do
	if [ -f "$SCRATCH/$c.out.fail" ]; then
		cat "$SCRATCH/$c.out"
		echo "  FAIL: $c"
		failed=1
	else
		grep '^swdraw:' "$SCRATCH/$c.out"
	fi
done
for c in $MT; do
	if [ -f "$SCRATCH/$c.mt.out.fail" ]; then
		cat "$SCRATCH/$c.mt.out"
		echo "  FAIL: $c on four rasterizers"
		failed=1
	fi
done

# The same cases again with the option on. A case's own checks still
# have to pass, and the GS block has to hash the same as the run above.
export SWDRAW_CRT=enabled
{
	for c in $CASES; do echo "$c"; done
	for c in $MT; do echo "$c:3"; done
} | xargs -P "$JOBS" -I{} sh "$DIR/build.sh" --one {}
unset SWDRAW_CRT

gs_of() {
	sed -n "s/^swdraw-crt: $2 gs \([0-9a-f]*\)\$/\1/p" "$1" | head -n 1
}
for c in $CASES; do
	if [ -f "$SCRATCH/$c.crt.out.fail" ]; then
		cat "$SCRATCH/$c.crt.out"
		echo "  FAIL: $c"
		failed=1
		continue
	fi
	off=$(gs_of "$SCRATCH/$c.out" "$c")
	on=$(gs_of "$SCRATCH/$c.crt.out" "$c")
	if [ -z "$off" ] || [ "$off" != "$on" ]; then
		echo "  FAIL: $c GS block differs"
		failed=1
	fi
done
for c in $MT; do
	if [ -f "$SCRATCH/$c.crt.mt.out.fail" ]; then
		cat "$SCRATCH/$c.crt.mt.out"
		echo "  FAIL: $c on four rasterizers"
		failed=1
		continue
	fi
	off=$(gs_of "$SCRATCH/$c.mt.out" "$c")
	on=$(gs_of "$SCRATCH/$c.crt.mt.out" "$c")
	if [ -z "$off" ] || [ "$off" != "$on" ]; then
		echo "  FAIL: $c GS block differs on four rasterizers"
		failed=1
	fi
done

# Pairs that must draw the same picture: the last frame's hash.
same() {
	a=$(sed -n 's/^swdraw: .* last \([0-9a-f]*\)$/\1/p' "$SCRATCH/$1.out")
	b=$(sed -n 's/^swdraw: .* last \([0-9a-f]*\)$/\1/p' "$SCRATCH/$2.out")
	if [ -z "$a" ] || [ "$a" != "$b" ]; then
		echo "  FAIL: $2 draws a different picture from $1"
		failed=1
	fi
}
same frame_ct32    frame_after_t4
same frame_ct32_2x frame_after_t4_2x
# A frame that wraps local memory, rows a band apart at one address:
# the picture on four rasterizers is the one drawn on one.
same wrap_gradient wrap_gradient.mt
# A mipmapped texture at a constant LOD under shaded triangles: the
# picture on four rasterizers is the one drawn on one.
same mip_shaded mip_shaded.mt

# A vsync that misses the core's one-second wedge has to hash the same
# picture as a run it did not miss. The helper holds the EE thread past
# that second once the frame loop has started. Linux only: it stops that
# one thread with ptrace. $RUN is the aarch64 qemu prefix the cases use;
# the helper is built with the same compiler, so it runs under it too.
if [ "$(uname -s)" = Linux ]; then
	${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -D_GNU_SOURCE \
		-o "$DIR/wedge" "$DIR/wedge.c"
	# A running VU worker, and the EE blocked in the eventcount, is not
	# a thread to hold. The parked worker is op 137 (0x89), timeout 0.
	printf '%s\n' '1' '2 0 0 0' '3 1 128 1' > "$SCRATCH/pick-running"
	got=$(timeout 10 $RUN "$DIR/wedge" --pick < "$SCRATCH/pick-running")
	if [ "$got" != "-1" ]; then
		echo "  FAIL: a running VU worker was chosen to hold (got ${got:-nothing})"
		failed=1
	fi
	printf '%s\n' '1' '2 1 137 0' '3 0 0 0' > "$SCRATCH/pick-parked"
	got=$(timeout 10 $RUN "$DIR/wedge" --pick < "$SCRATCH/pick-parked")
	if [ "$got" != "3" ]; then
		echo "  FAIL: the other thread was not held once the VU worker was parked (got ${got:-nothing})"
		failed=1
	fi
	if ! timeout 5 $RUN "$DIR/wedge" --nostop; then
		echo "  FAIL: a thread that did not stop was not given up"
		failed=1
	fi
	for c in block_offset_read palette_bilinear_drawn; do
		if ! timeout 60 $RUN "$DIR/wedge" "$DIR/swdraw" "$CORE" "$c"; then
			echo "  FAIL: $c changed when a vsync was late"
			failed=1
		fi
	done
fi
exit $failed
