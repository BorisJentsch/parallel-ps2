#!/bin/sh
# One short sequence from the software present path (GSDeviceSW.c).
# No BIOS, no game image, no display: a 64x48 frame, then a 32x16 one,
# and the frontend callback must report each width and height with a
# non-empty buffer of that picture. GSDeviceSW.c built as C89.
# Sanitized when this compiler can link the sanitizers (gcc on Linux x86
# does; a clang without compiler-rt still runs the check).
# Runnable from ANY directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
LRC="$ROOT/libretro/libretro-common"
CC=${CC:-cc}
SAN="${SANFLAGS:-}"
EXE=""
RUN=""
ARCH=""
LDSTATIC=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; ARCH=-msse4.1; LDSTATIC=-static; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) ARCH=-msse4.1 ;;
  *) case "$(uname -m 2>/dev/null)" in x86_64|i?86) ARCH=-msse4.1 ;; esac ;;
esac
# The sanitizers where this compiler can link them. clang without
# compiler-rt still runs the check; CI's gcc links them.
if [ -z "$SAN" ] && [ -z "$RUN" ] && [ -z "$EXE" ]; then
	probe=${TMPDIR:-/tmp}/swframe-san.$$
	if echo 'int main(void){return 0;}' | "$CC" -x c -fsanitize=address,undefined -o "$probe" - >/dev/null 2>&1; then
		SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
	fi
	rm -f "$probe"
fi
TMP=${TMPDIR:-/tmp}/swframe.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

CF="-O1 -g -DNDEBUG -DPCSX2_CORE $ARCH $SAN -ffunction-sections -fdata-sections"
C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
for u in GS/Renderers/SW/GSTextureSW GS/Renderers/Common/GSTextureBase GS/Renderers/Common/GSScratch; do
	"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/$u.c" -o "$TMP/c_$(basename "$u").o"
done
"$CC" $CF -w -I"$LRC/include" -c "$LRC/memmap/memalign.c" -o "$TMP/c_memalign.o"
"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
	-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC \
	-c "$ROOT/pcsx2/GS/Renderers/SW/GSDeviceSW.c" -o "$TMP/dev.o" 2> "$TMP/dev.log" || { cat "$TMP/dev.log"; exit 1; }
grep -E "GSDeviceSW\.[ch]:[0-9]+:[0-9]+: (warning|error)" "$TMP/dev.log" && exit 1
# The GS register headers use anonymous structs. -pedantic reports those
# from the includes; the harness itself stays declaration-before-statement.
"$CC" $CF -std=c89 -Wall -Wextra -Wno-long-long -Wno-variadic-macros \
	-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC \
	-c "$DIR/main.c" -o "$TMP/main.o"
"$CC" $SAN $LDSTATIC -Wl,--gc-sections "$TMP/main.o" "$TMP/dev.o" "$TMP"/c_*.o -lm -o "$TMP/swframe$EXE"
$RUN "$TMP/swframe$EXE"
