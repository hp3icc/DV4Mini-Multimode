#!/bin/sh
# Copyright (C) 2026 MW0MWZ
# SPDX-License-Identifier: GPL-2.0-only
# Build the DV4mini firmware image.
#
#   firmware/build.sh             release image
#   DEBUG=1 firmware/build.sh     release + diagnostic commands (see README)
#   JAPAN=1 firmware/build.sh     channels capped at 440 MHz (Japan's band plan)
#   VHF=1 firmware/build.sh       2 m (VHF) DV4mini: 144-148 MHz
#
# Needs the AVR32 tool chain (see tools/README.md): avr32-gcc on PATH, or
# AVR32_PREFIX pointing at its install prefix. If neither is found and Docker
# has an image called dv4-avr32:4.4.7, the build runs in that instead.
#
# BUILD_DATE (YYYYMMDD) and GIT_ID override the date and commit id baked into
# the version string, to reproduce an earlier image byte for byte.
#
# Output: firmware/build/dv4mini-multimode.fw2, flashed at 0x80004000.
set -eu
cd "$(dirname "$0")"

BUILD_DATE=${BUILD_DATE:-$(date -u +%Y%m%d)}
GIT_ID=${GIT_ID:-$(git rev-parse --short=7 HEAD 2>/dev/null || echo 0000000)}
DEBUG=${DEBUG:-0}
JAPAN=${JAPAN:-0}
VHF=${VHF:-0}
IMAGE=dv4-avr32:4.4.7

[ -n "${AVR32_PREFIX:-}" ] && PATH="$AVR32_PREFIX/bin:$PATH"

if ! command -v avr32-gcc >/dev/null 2>&1; then
	if [ -z "${IN_DOCKER:-}" ] && command -v docker >/dev/null 2>&1 &&
	   docker image inspect "$IMAGE" >/dev/null 2>&1; then
		echo "avr32-gcc not found: building in Docker image $IMAGE"
		exec docker run --rm -u "$(id -u):$(id -g)" -v "$PWD:/w" -w /w \
			-e IN_DOCKER=1 -e BUILD_DATE="$BUILD_DATE" -e GIT_ID="$GIT_ID" \
			-e DEBUG="$DEBUG" -e JAPAN="$JAPAN" -e VHF="$VHF" "$IMAGE" sh ./build.sh
	fi
	echo "avr32-gcc not found: build the tool chain first (tools/README.md)" >&2
	exit 1
fi

C_SRC="main system usb_cdc adf7021 radio libmin"
CXX_SRC="board modem/modem modem/DStarRX modem/DStarTX modem/DMRDMORX
	modem/DMRDMOTX modem/DMRSlotType modem/YSFRX modem/YSFTX modem/P25RX
	modem/P25TX modem/NXDNRX modem/NXDNTX modem/M17RX modem/M17TX
	modem/DPMRRX modem/DPMRTX modem/SerialRB modem/Utils"

DEFS="-DDV4MINI"
[ "$DEBUG" = 1 ] && DEFS="$DEFS -DDV4MINI_DEBUG"
[ "$JAPAN" = 1 ] && DEFS="$DEFS -DDV4MINI_JAPAN"
[ "$VHF" = 1 ] && DEFS="$DEFS -DDV4MINI_VHF"
if [ "$VHF" = 1 ] && [ "$JAPAN" = 1 ]; then
	echo "VHF=1 and JAPAN=1 cannot be combined" >&2
	exit 1
fi

rm -rf build
mkdir -p build/modem
printf '#define BUILD_DATE "%s"\n#define GIT_ID "%s"\n#define GITDATE BUILD_DATE\n#define GITVERSION GIT_ID\n#define DV4MINI_VERSION "1.6.7"\n' \
	"$BUILD_DATE" "$GIT_ID" > build/version.h

COMMON="-mpart=uc3b064 -Os -fno-strict-aliasing -ffunction-sections -fdata-sections -include build/version.h -Wall -Wextra $DEFS"

OBJS=build/crt0.o
avr32-gcc -mpart=uc3b064 -c crt0.S -o build/crt0.o
for f in $C_SRC; do
	avr32-gcc $COMMON -Werror -std=gnu99 -fno-common -c "$f.c" -o "build/$f.o"
	OBJS="$OBJS build/$f.o"
done
for f in $CXX_SRC; do
	# The protocol classes in modem/ are upstream code: warnings stay warnings.
	case $f in modem/*) W="" ;; *) W="-Werror" ;; esac
	avr32-g++ $COMMON $W -std=gnu++0x -fno-exceptions -fno-rtti -fno-threadsafe-statics \
		-include modem/compat44.h -Imodem -I. -c "$f.cpp" -o "build/$f.o"
	OBJS="$OBJS build/$f.o"
done

avr32-gcc -mpart=uc3b064 -nostartfiles -nostdlib -T link.ld \
	-Wl,--gc-sections -Wl,-Map=build/dv4mini-multimode.map \
	$OBJS -lgcc -o build/dv4mini-multimode.elf
avr32-objcopy -O binary build/dv4mini-multimode.elf build/dv4mini-multimode.fw2
avr32-size build/dv4mini-multimode.elf
ls -l build/dv4mini-multimode.fw2
