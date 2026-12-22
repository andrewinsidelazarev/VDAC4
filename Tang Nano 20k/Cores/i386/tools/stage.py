#!/usr/bin/env python3
# Плоская копия исходников ядра для сборки Gowin (22.12.2026): все файлы fpga и fpga/gen — в одну папку.
# Зачем: блоки процессора читают свои таблицы ($readmemh) и вставки (`include) по имени без пути.
# Запуск: python tools/stage.py ПАПКА   — папка новая или уже своя стадия (в ней есть build.tcl ядра).
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
dest = Path(sys.argv[1])
if dest.exists() and any(dest.iterdir()) and not (dest / 'build.tcl').is_file():
    raise SystemExit(f'stage.py: {dest} не пуста и не похожа на стадию ядра — не трогаю')
dest.mkdir(parents=True, exist_ok=True)
count = 0
for folder in (ROOT / 'fpga' / 'gen', ROOT / 'fpga'):
    for f in sorted(folder.iterdir()):
        if f.is_file():
            shutil.copyfile(f, dest / f.name)
            count += 1
shutil.copyfile(ROOT / 'build.tcl', dest / 'build.tcl')
print(f'stage.py: {count} файлов -> {dest}')
