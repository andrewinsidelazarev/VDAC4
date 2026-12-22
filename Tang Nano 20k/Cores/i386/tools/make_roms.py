#!/usr/bin/env python3
# ПЗУ для ядра «ПК 386» (22.12.2026): из скачанных открытых образов делает файлы для папки PC карты Tang.
#
#   python tools/make_roms.py --bios BIOS.ROM --vga VGABIOS.ROM [--out ПАПКА]
#
# ЧТО НУЖНО СКАЧАТЬ САМОМУ (те же два файла берёт сборка автора порта, tools/BuildUSB.ps1):
#   BIOS.ROM     https://raw.githubusercontent.com/alfikpl/ao486/master/sd/bios/bochs_legacy     65 536 байт
#   VGABIOS.ROM  https://raw.githubusercontent.com/alfikpl/ao486/master/sd/vgabios/vgabios-lgpl  32 768 байт
# Это BIOS и VGA BIOS эмулятора Bochs (LGPL) из проекта ao486. В репозитории VDAC4 их нет.
#
# ЧТО ДЕЛАЕТ СЦЕНАРИЙ.
#   1. Сверяет оба файла с суммами, которые проверяет и автор (сумма git blob SHA-1).
#   2. BIOS.ROM идёт как есть: у нашего ядра обычный контроллер IDE на портах 1F0h, и BIOS Bochs сам находит
#      на нём диск и привод. Автору пришлось вставлять в BIOS свой обработчик диска — нам не нужно.
#   3. К VGA BIOS добавляет вторую половину — расширение автора bios/vbe_rom.bin (713 байт, лежит в его
#      архиве рядом с этим ядром). Оно сообщает видеоблоку в ПЛИС номер режима BIOS (порт 548h) и даёт
#      режимы VBE 100h/101h. Получается ПЗУ в 64 КБ для адреса C0000h. Правило склейки — то же, что в
#      tools/make_vgabios.py автора: вход ПЗУ ведёт в расширение, оно зовёт прежний вход.
# Итог — BIOS.ROM и VGABIOS.ROM в папке --out (по умолчанию release/PC): их слой ESP кладёт в память ПК.
import argparse
import hashlib
import struct
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BIOS_HASH = '792743c519e141361eb79b28e2805bad91d226a1'
VGA_HASH = 'd8bae66b292295db60d1b48c31607d58cd124aee'
ARCHIVE = ROOT / 'Nano386_Pipe_v003_g2_BL616_v141_DUAL_BUILD_full.zip'


def git_hash(data):
    """Сумма файла, как её считает git (git hash-object)."""
    return hashlib.sha1(f'blob {len(data)}\0'.encode() + data).hexdigest()


def vbe_extension():
    """Расширение VGA BIOS из архива автора."""
    with zipfile.ZipFile(ARCHIVE) as z:
        names = [n for n in z.namelist() if n.endswith('bios/vbe_rom.bin')]
        if len(names) != 1:
            raise SystemExit('в архиве автора нет bios/vbe_rom.bin')
        return z.read(names[0])


def integrate(original, extension):
    """VGA BIOS 32 КБ + расширение → ПЗУ 64 КБ с верной контрольной суммой."""
    if original[3] == 0xe9:                         # вход ПЗУ: длинный переход
        target = (6 + int.from_bytes(original[4:6], 'little', signed=True)) & 0xffff
    elif original[3] == 0xeb and original[5] == 0:  # короткий переход и пустой байт за ним
        target = (5 + int.from_bytes(original[4:5], 'little', signed=True)) & 0xffff
    else:
        raise SystemExit('вход VGA BIOS не такой, как ждём')
    if not extension.startswith(b'\x0e\xe8\x34\x12'):
        raise SystemExit('расширение не такое, как ждём')
    rom = bytearray(original) + bytearray(32768)
    rom[2] = 128                                    # длина ПЗУ: 128 блоков по 512 байт
    rom[3:6] = b'\xe9' + struct.pack('<H', (0x8000 - 6) & 0xffff)       # вход → расширение
    rom[0x8000:0x8000 + len(extension)] = extension
    rom[0x8002:0x8004] = struct.pack('<H', (target - 0x8004) & 0xffff)  # расширение → прежний вход
    rom[-1] = (-sum(rom)) & 255                     # сумма всех байт ПЗУ должна быть нулём
    return bytes(rom)


ap = argparse.ArgumentParser()
ap.add_argument('--bios', type=Path, required=True)
ap.add_argument('--vga', type=Path, required=True)
ap.add_argument('--out', type=Path, default=ROOT / 'release' / 'PC')
args = ap.parse_args()

bios = args.bios.read_bytes()
vga = args.vga.read_bytes()
if len(bios) != 65536 or git_hash(bios) != BIOS_HASH:
    raise SystemExit('BIOS.ROM не тот: ждём 65 536 байт, git SHA-1 ' + BIOS_HASH)
if len(vga) != 32768 or git_hash(vga) != VGA_HASH:
    raise SystemExit('VGABIOS.ROM не тот: ждём 32 768 байт, git SHA-1 ' + VGA_HASH)
rom = integrate(vga, vbe_extension())
args.out.mkdir(parents=True, exist_ok=True)
(args.out / 'BIOS.ROM').write_bytes(bios)
(args.out / 'VGABIOS.ROM').write_bytes(rom)
for name, data in (('BIOS.ROM', bios), ('VGABIOS.ROM', rom)):
    print(f'{name:12} {len(data):6} байт  SHA-256 {hashlib.sha256(data).hexdigest()}')
