#!/bin/sh
# Сборка прошивки BL616. bouffalo_sdk не собирает проект из пути с пробелами, поэтому app и copro
# копируются в WORK (по умолчанию — во временный каталог) и собираются там; готовый образ —
# в out/vdac4_copro_bl616.bin. Нужны BL_SDK_BASE и в PATH: riscv64-unknown-elf-gcc (T-Head), make,
# ninja, cmake, python3 — см. README.md.
# VDAC4_TANG_3921=1 — сборка для Tang Nano 20K rev 3920/3921 (другие выводы SPI, app/board_rev.h):
# свой каталог сборки (флаги компиляции другие) и образ out/vdac4_copro_bl616_3921.bin.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
NAME=vdac4_copro_bl616
if [ -n "$VDAC4_TANG_3921" ]; then
    WORK=${WORK:-${TMP:-/tmp}/vdac4_copro_build_3921}
    NAME=vdac4_copro_bl616_3921
fi
WORK=${WORK:-${TMP:-/tmp}/vdac4_copro_build}
mkdir -p "$WORK/app" "$WORK/copro"
cp -p "$HERE"/CMakeLists.txt "$HERE"/Makefile "$HERE"/Kconfig "$HERE"/defconfig "$HERE"/*.c "$HERE"/*.h "$WORK/app/"
cp -p "$HERE/../copro/"*.c "$HERE/../copro/"*.h "$WORK/copro/"
cp -rp "$HERE/../copro/third_party" "$WORK/copro/"
(cd "$WORK/app" && make CHIP=bl616 BOARD=bl616dk)
mkdir -p "$HERE/out"
cp "$WORK/app/build/build_out/vdac4_copro_bl616.bin" "$HERE/out/$NAME.bin"
ls -l "$HERE/out/$NAME.bin"
