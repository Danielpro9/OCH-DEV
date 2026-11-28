#!/bin/sh
# Builds the GBA prototype ROM: gba/build/opticraft_gba.gba
#   sh gba/build.sh <assets dir holding terrain.png and font/default.png>
# The assets are converted at build time (build/assets.h is not committed).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ASSETS=${1:?usage: build.sh <assets dir>}
TC=${GBA_TOOLCHAIN:-/opt/wonderful/toolchain/gcc-arm-none-eabi/bin}
CC="$TC/arm-none-eabi-g++"
OBJCOPY="$TC/arm-none-eabi-objcopy"
B="$HERE/build"
mkdir -p "$B"
python3 "$HERE/tools/convert_assets.py" "$ASSETS" "$B/assets.h"
FLAGS="-mcpu=arm7tdmi -mtune=arm7tdmi -mthumb -mthumb-interwork -mlong-calls -O2 \
 -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-unwind-tables \
 -fno-asynchronous-unwind-tables -nostdlib -Wall -Wno-unused-function"
"$CC" $FLAGS -c "$HERE/src/crt0.s" -o "$B/crt0.o"
"$CC" $FLAGS -I"$B" -c "$HERE/src/main.cpp" -o "$B/main.o"
"$CC" $FLAGS -T "$HERE/gba.ld" -Wl,--gc-sections -Wl,-Map,"$B/opticraft_gba.map" \
	"$B/crt0.o" "$B/main.o" -lgcc -o "$B/opticraft_gba.elf"
"$OBJCOPY" -O binary "$B/opticraft_gba.elf" "$B/opticraft_gba.gba"
python3 "$HERE/tools/gbafix.py" "$B/opticraft_gba.gba"
