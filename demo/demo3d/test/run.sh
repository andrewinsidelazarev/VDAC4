#!/bin/sh
# Кадры DEMO3D на ПК: сцена → ядро сопроцессора BL616 → модель растеризатора Tang → PNG.
# Сопроцессор BL616 и модель растеризатора берутся из этого репозитория VDAC4 (иначе — BL616_DIR,
# MODEL), нужны clang (или CC) и Python с Pillow (PYTHON). Картинки — в OUT (по умолчанию test/out).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
BL616_DIR=${BL616_DIR:-"$ROOT/Tang Nano 20k/BL616"}
MODEL=${MODEL:-"$ROOT/Tang Nano 20k/Firmware/scripts/ft_render_model.py"}
CC=${CC:-clang}
PYTHON=${PYTHON:-python}
OUT=${OUT:-$HERE/out}
FRAMES=${FRAMES:-"40 95"}
mkdir -p "$OUT"
C="$BL616_DIR/copro"
"$CC" -std=c11 -O2 -Wall -Wextra -D_CRT_SECURE_NO_WARNINGS -I"$C" -I"$HERE/../main" \
    "$HERE/frames.c" "$HERE/../main/scene.c" "$C/ft_copro.c" "$C/ft_inflate.c" "$C/ft_3d.c" "$C/ft_image.c" \
    -o "$OUT/frames.exe"
"$OUT/frames.exe" "$OUT" $FRAMES
for f in $FRAMES; do
    "$PYTHON" "$MODEL" "$OUT/frame$f.ramg" "$OUT/frame$f.dl" "$OUT/frame$f.png"
    echo "$OUT/frame$f.png"
done
