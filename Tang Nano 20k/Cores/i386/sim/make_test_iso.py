#!/usr/bin/env python3
# Маленький образ компакт-диска для проверок модели ПК VDAC4 (22.12.2026): ISO 9660, в корне — файлы,
# которые легко узнать в выводе команды DIR. Настоящего диска под рукой может не быть, а проверить надо
# всю цепочку: привод ATAPI в слое ESP → драйвер UDVD2 → SHSUCDX → буква диска в DOS.
#   python sim/make_test_iso.py ФАЙЛ.ISO
# Секторы по 2048 байт: 16 — описатель тома, 17 — конец описателей, 18 и 19 — таблицы путей,
# 20 — корневой каталог, дальше — данные файлов.
import struct
import sys
from pathlib import Path

SECTOR = 2048
FILES = [('HELLO.TXT', b'VDAC4 PC 386: this file is read from the CD-ROM image.\r\n'),
         ('README.TXT', b'Test ISO made by sim/make_test_iso.py\r\n' * 40)]


def both32(v):
    return struct.pack('<I', v) + struct.pack('>I', v)


def both16(v):
    return struct.pack('<H', v) + struct.pack('>H', v)


def record(name, lba, size, is_dir):
    """Запись каталога: где лежит и какой длины; имя — байтами (00 и 01 — сам каталог и родитель)."""
    body = bytes([0]) + both32(lba) + both32(size) + bytes([126, 12, 22, 12, 0, 0, 0]) + \
        bytes([2 if is_dir else 0, 0, 0]) + both16(1) + bytes([len(name)]) + name
    if len(body) % 2 == 0:
        body += b'\0'                               # запись — чётной длины (с байтом длины впереди)
    return bytes([len(body) + 1]) + body


out = Path(sys.argv[1])
lba = 21
root = record(b'\0', 20, SECTOR, True) + record(b'\1', 20, SECTOR, True)
data = b''
for name, content in FILES:
    root += record(name.encode() + b';1', lba, len(content), False)
    blocks = (len(content) + SECTOR - 1) // SECTOR
    data += content.ljust(blocks * SECTOR, b'\0')
    lba += blocks
total = lba

pvd = bytearray(SECTOR)
pvd[0:7] = b'\x01CD001\x01'
pvd[8:40] = b'VDAC4'.ljust(32)
pvd[40:72] = b'VDAC4TEST'.ljust(32)
pvd[80:88] = both32(total)
pvd[120:124] = both16(1)
pvd[124:128] = both16(1)
pvd[128:132] = both16(SECTOR)
pvd[132:140] = both32(10)                           # длина таблицы путей: одна запись корня
pvd[140:144] = struct.pack('<I', 18)
pvd[148:152] = struct.pack('>I', 19)
pvd[156:190] = record(b'\0', 20, SECTOR, True)
pvd[190:813] = b' ' * 623                           # имена набора, издателя и прочие — пробелами
for at in (813, 830, 847, 864):
    pvd[at:at + 17] = b'2026122212000000\0'
pvd[881] = 1
end = bytearray(SECTOR)
end[0:7] = b'\xffCD001\x01'
path_l = (bytes([1, 0]) + struct.pack('<I', 20) + struct.pack('<H', 1) + b'\0\0').ljust(SECTOR, b'\0')
path_m = (bytes([1, 0]) + struct.pack('>I', 20) + struct.pack('>H', 1) + b'\0\0').ljust(SECTOR, b'\0')
image = bytes(16 * SECTOR) + bytes(pvd) + bytes(end) + path_l + path_m + root.ljust(SECTOR, b'\0') + data
out.write_bytes(image)
print(f'{out.name}: {len(image)} байт, {total} секторов, файлов {len(FILES)}')
