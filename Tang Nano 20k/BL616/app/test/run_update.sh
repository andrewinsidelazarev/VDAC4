#!/bin/sh
# Сквозная проверка обновления BL616 по сети на ПК: код ESP + код BL616 + модель ПЛИС.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
# прошивка ESP: в репозитории VDAC4 — рядом с «Tang Nano 20k», в рабочем дереве — в VDAC4/
ESP="$ROOT/../ESP32 S3 Zero N8R8/Firmware"
[ -d "$ESP" ] || ESP="$ROOT/VDAC4/ESP32 S3 Zero N8R8/Firmware"
CC=${CC:-clang}
CXX=${CXX:-clang++}
OUT=${OUT:-$HERE/update_test}
WORK=$(dirname "$OUT")
cc1() {
    "$1" -O2 -Wall -Wextra -Wno-unused-but-set-global -D_CRT_SECURE_NO_WARNINGS -DFPGA_LINK_HOST_TEST -DLINK_MODEL_ONLY $EXTRA \
        -I"$HERE/stub" -I"$HERE/.." -I"$HERE/../../copro" -I"$ESP/include" "$2" -c "$3" -o "$4"
}
# Две сборки BL616: для Tang Nano 20K rev 3923 (основная) и для rev 3920/3921 (VDAC4_TANG_3921,
# app/board_rev.h: другие выводы SPI, по сети — только образ со строкой своей ревизии)
for rev in 3923 3921; do
    EXTRA=
    [ $rev = 3921 ] && EXTRA=-DVDAC4_TANG_3921
    for f in link_test fpga_link fw_update sha256; do
        src="$HERE/$f.c"
        [ -f "$src" ] || src="$HERE/../$f.c"
        cc1 "$CC" -std=c11 "$src" "$WORK/upd${rev}_$f.o"
    done
    cc1 "$CXX" -std=c++17 "$ESP/src/bl616_push.cpp" "$WORK/upd${rev}_bl616_push.o"
    cc1 "$CXX" -std=c++17 "$HERE/update_test.cpp" "$WORK/upd${rev}_update_test.o"
    "$CXX" "$WORK"/upd${rev}_*.o -o "$OUT$rev"
    "$OUT$rev"
done
