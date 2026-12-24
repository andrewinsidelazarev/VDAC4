#!/usr/bin/env python3
# Установочный компакт-диск ядра «ПК 386» — release/PC/I386.ISO (24.12.2026).
#
#   python tools/make_iso.py --fd13 FD13LITE.img [--hdd release/PC/HDD.IMG] [--out release/PC/I386.ISO]
#
# ЗАЧЕМ. Пункт меню ядра NEW HARD DISK создаёт новый диск C: и ставит на него DOS и DOS Navigator. Брать их с
# рабочего диска нельзя: на нём программы могли что-то испортить, а на диске, созданном раньше, DOS Navigator
# может и не быть. Образ компакт-диска — только для чтения, испортить его нечем. Тот же образ можно вставить
# в привод ПК (F11, CD-ROM) и посмотреть, что на нём.
#
# ЧТО НА ДИСКЕ. Всё, что лежит в корне, кроме папки BOOT, слой ESP (esp/main/pc_fat.c) переносит в корень
# нового диска C: как есть:
#   KERNEL.SYS, COMMAND.COM, FDCONFIG.SYS, FDAUTO.BAT — ядро FreeDOS 1.3, командный процессор и файлы запуска;
#   FREEDOS\   — программы FreeDOS; в BIN добавлены KEYB.EXE (драйвер клавиатуры) и KEYBRU.SYS — русская
#                раскладка с переключением по Ctrl + Shift (её делает tools/keyb_ru.py);
#   DN\        — DOS Navigator 1.51 с его уведомлением об авторских правах (README.TXT);
#   BOOT\      — на диск C: не идёт: MBR.BIN и FAT16.BIN — загрузочный код для первого сектора диска и для
#                раздела FAT16; README.TXT — что это за диск и чьи на нём программы.
# ПРАВКИ ДЛЯ WINDOWS делаются здесь же, каким бы старым ни был исходный образ: HIMEMX.EXE (tools/himemx.py — без неё
# установщик Windows 95 отвечает, что нет HIMEM.SYS), NOSWAP.COM (tools/noswap.py — DOS не просит дискету в B:) и строки
# NOSWAP, CTMOUSE, SET BLASTER в FDAUTO.BAT. Первый I386.ISO (24.12.2026) был собран из образа без этих правок, и на
# новом диске Windows не ставилась (плата).
# Файлы DOS и DOS Navigator берутся из готового образа release/PC/HDD.IMG (его собирает tools/make_hdd.py из
# скачанных FD13LITE.img и dn151.zip) — кроме игры и проверочных программ; драйвер клавиатуры — из пакетов
# FD13LITE.img (PACKAGES\BASE\KEYB.ZIP и KEYB_LAY.ZIP).
#
# ФОРМАТ — ISO 9660 с короткими именами 8.3 (их понимает и DOS). Секторы по 2048 байт: 16 — описатель тома,
# 17 — конец описателей, 18 и 19 — таблицы путей (список папок, в двух порядках байтов), дальше каталоги
# (по записи на файл: где лежит и какой длины), за ними — содержимое файлов.
import argparse
import io
import struct
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fat16 import Fat16  # noqa: E402
import himemx  # noqa: E402
import keyb_ru  # noqa: E402
import noswap  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SECTOR = 2048
ROOT_FILES = ('KERNEL.SYS', 'COMMAND.COM', 'FDCONFIG.SYS', 'FDAUTO.BAT')
ROOT_FOLDERS = ('FREEDOS', 'DN')
README = '''VDAC4 PC 386 - installation disc

The core menu (F11, NEW HARD DISK) makes a new hard disk image and copies
everything from the root of this disc to it, except the BOOT folder.

FreeDOS 1.3 (kernel, FreeCOM, tools): free software, most of it under the
GNU General Public License. Sources and licences: www.freedos.org
KEYB.EXE and the keyboard layouts: GNU GPL 2. KEYBRU.SYS is the Russian
layout of KEYBRD2.SYS changed to switch with Ctrl + Shift by the script
tools/keyb_ru.py of the VDAC4 PC 386 core.
HIMEMX.EXE: one byte is changed so that Windows sees the upper memory
(tools/himemx.py).
DOS Navigator 1.51: Copyright (C) 1991-99 RIT Research Labs. Its licence
is in DN\\README.TXT. Based on Dos Navigator by RIT Research Labs.
'''


def both32(v):
    return struct.pack('<I', v) + struct.pack('>I', v)


def both16(v):
    return struct.pack('<H', v) + struct.pack('>H', v)


class Node:
    """Папка или файл будущего диска."""

    def __init__(self, name, data=None, stamp=(2026, 12, 24, 12, 0, 0)):
        self.name, self.data, self.stamp = name, data, stamp
        self.items = []                 # у папки: её содержимое
        self.lba = self.size = 0

    @property
    def is_dir(self):
        return self.data is None

    def add(self, node):
        self.items.append(node)
        return node


def fat_stamp(entry):
    """Дата и время файла из записи папки FAT."""
    t, d = struct.unpack_from('<HH', entry, 22)
    if d == 0:
        return (2026, 12, 24, 12, 0, 0)
    return (1980 + (d >> 9), d >> 5 & 15, d & 31, t >> 11, t >> 5 & 63, (t & 31) * 2)


def fat_tree(fs, folder, node):
    """Папка раздела FAT16 со всем содержимым — в дерево."""
    for at in fs.slots(folder):
        e = bytes(fs.d[at:at + 32])
        if e[0] == 0:
            break
        if e[0] == 0xe5 or e[11] == 0x0f or e[11] & 8 or e[0:1] == b'.':
            continue
        base, ext = e[:8].decode('ascii').rstrip(), e[8:11].decode('ascii').rstrip()
        name = base + ('.' + ext if ext else '')
        first, size = struct.unpack_from('<HI', e, 26)
        if e[11] & 0x10:
            fat_tree(fs, first, node.add(Node(name, stamp=fat_stamp(e))))
        else:
            data = b''.join(bytes(fs.d[fs.offset(c):fs.offset(c) + fs.csize]) for c in fs.chain(first))[:size]
            node.add(Node(name, data, fat_stamp(e)))


def record(name, node):
    """Запись каталога ISO: где лежит и какой длины; имя — байтами (00 и 01 — сам каталог и его родитель)."""
    y, mo, d, h, mi, s = node.stamp
    body = bytes([0]) + both32(node.lba) + both32(node.size) + bytes([y - 1900, mo, d, h, mi, s, 0]) + \
        bytes([2 if node.is_dir else 0, 0, 0]) + both16(1) + bytes([len(name)]) + name
    if len(body) % 2 == 0:
        body += b'\0'                               # запись — чётной длины (с байтом длины впереди)
    return bytes([len(body) + 1]) + body


def directory(node, parent):
    """Содержимое каталога: записи не переходят через границу сектора."""
    out = bytearray()
    for rec in [record(b'\0', node), record(b'\1', parent)] + \
               [record(x.name.encode('ascii') + (b'' if x.is_dir else b';1'), x) for x in node.items]:
        if len(out) % SECTOR + len(rec) > SECTOR:
            out += bytes(SECTOR - len(out) % SECTOR)
        out += rec
    return bytes(out) + bytes(-len(out) % SECTOR)


def build(root):
    # папки — в порядке таблицы путей: сначала корень, потом уровень за уровнем
    dirs, parents = [root], {id(root): root}
    for d in dirs:
        d.items.sort(key=lambda x: x.name)
        for x in d.items:
            if x.is_dir:
                parents[id(x)] = d
                dirs.append(x)
    number = {id(d): i + 1 for i, d in enumerate(dirs)}
    path_l = path_m = b''
    lba = 20
    for d in dirs:                                   # размеры каталогов известны заранее: считаем места
        d.size = len(directory(d, parents[id(d)]))
        d.lba = lba
        lba += d.size // SECTOR
    for d in dirs:
        for x in d.items:
            if not x.is_dir:
                x.size, x.lba = len(x.data), lba
                lba += (len(x.data) + SECTOR - 1) // SECTOR
    for d in dirs:
        name = b'\0' if d is root else d.name.encode('ascii')
        tail = name + (b'\0' if len(name) % 2 else b'')
        path_l += bytes([len(name), 0]) + struct.pack('<IH', d.lba, number[id(parents[id(d)])]) + tail
        path_m += bytes([len(name), 0]) + struct.pack('>IH', d.lba, number[id(parents[id(d)])]) + tail
    if len(path_l) > SECTOR:
        raise SystemExit('слишком много папок: таблица путей не помещается в сектор')

    pvd = bytearray(SECTOR)
    pvd[0:7] = b'\x01CD001\x01'
    pvd[8:40] = b'VDAC4'.ljust(32)
    pvd[40:72] = b'VDAC4_PC386'.ljust(32)
    pvd[80:88] = both32(lba)
    pvd[120:124] = both16(1)
    pvd[124:128] = both16(1)
    pvd[128:132] = both16(SECTOR)
    pvd[132:140] = both32(len(path_l))
    pvd[140:144] = struct.pack('<I', 18)
    pvd[148:152] = struct.pack('>I', 19)
    pvd[156:190] = record(b'\0', root)
    pvd[190:813] = b' ' * 623                       # имена набора, издателя и прочие — пробелами
    for at in (813, 830, 847, 864):
        pvd[at:at + 17] = b'2026122412000000\0'
    pvd[881] = 1
    end = bytearray(SECTOR)
    end[0:7] = b'\xffCD001\x01'
    image = bytearray(bytes(16 * SECTOR) + bytes(pvd) + bytes(end) + path_l.ljust(SECTOR, b'\0') + path_m.ljust(SECTOR, b'\0'))
    for d in dirs:
        image += directory(d, parents[id(d)])
    for d in dirs:
        for x in d.items:
            if not x.is_dir:
                image += x.data + bytes(-len(x.data) % SECTOR)
    assert len(image) == lba * SECTOR
    return bytes(image)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--hdd', type=Path, default=ROOT / 'release' / 'PC' / 'HDD.IMG', help='готовый образ диска: с него DOS и DOS Navigator')
    ap.add_argument('--fd13', type=Path, required=True, help='FD13LITE.img из архива FD13-LiteUSB.zip: из его пакетов — драйвер клавиатуры')
    ap.add_argument('--out', type=Path, default=ROOT / 'release' / 'PC' / 'I386.ISO')
    args = ap.parse_args()

    disk = bytearray(args.hdd.read_bytes())
    fs = Fat16(disk)
    root = Node('')
    for name in ROOT_FILES:
        at = fs.find(0, name)
        if at is None:
            raise SystemExit(f'в {args.hdd.name} нет файла {name}')
        root.add(Node(name, fs.read(0, name)[0], fat_stamp(bytes(fs.d[at:at + 32]))))
    for name in ROOT_FOLDERS:
        at = fs.find(0, name)
        if at is None:
            raise SystemExit(f'в {args.hdd.name} нет папки {name}')
        fat_tree(fs, struct.unpack_from('<H', fs.d, at + 26)[0], root.add(Node(name, stamp=fat_stamp(bytes(fs.d[at:at + 32])))))

    # драйвер клавиатуры и русская раскладка — в FREEDOS\BIN
    src = Fat16(bytearray(args.fd13.read_bytes()))
    packages = struct.unpack_from('<H', src.d, src.find(0, 'PACKAGES') + 26)[0]
    base = struct.unpack_from('<H', src.d, src.find(packages, 'BASE') + 26)[0]
    with zipfile.ZipFile(io.BytesIO(src.read(base, 'KEYB.ZIP')[0])) as z:
        keyb = z.read('BIN/KEYB.EXE')
    with zipfile.ZipFile(io.BytesIO(src.read(base, 'KEYB_LAY.ZIP')[0])) as z:
        layout = keyb_ru.make(z.read('BIN/KEYBRD2.SYS'))
    bin_dir = next(x for x in next(x for x in root.items if x.name == 'FREEDOS').items if x.name == 'BIN')
    bin_dir.items = [x for x in bin_dir.items if x.name not in ('KEYB.EXE', 'KEYBRU.SYS')]
    bin_dir.add(Node('KEYB.EXE', keyb))
    bin_dir.add(Node('KEYBRU.SYS', layout))

    # правки, без которых не ставится Windows
    driver = next(x for x in bin_dir.items if x.name == 'HIMEMX.EXE')
    driver.data = himemx.fix(driver.data) or driver.data        # None — уже исправлен
    bin_dir.items = [x for x in bin_dir.items if x.name != 'NOSWAP.COM']
    bin_dir.add(Node('NOSWAP.COM', noswap.COM))
    auto = next(x for x in root.items if x.name == 'FDAUTO.BAT')
    lines = auto.data.decode('cp437').replace('\r\n', '\n').rstrip('\n').split('\n')
    have = [x.strip().upper() for x in lines]
    extra = [x for x in ('NOSWAP', 'CTMOUSE', 'SET BLASTER=A220 I5 D1 T3') if x not in have]
    at = next((i for i, x in enumerate(have) if x.startswith('ECHO VDAC4')), len(lines))
    lines[at:at] = extra
    auto.data = ('\r\n'.join(lines) + '\r\n').encode('cp437')

    boot = root.add(Node('BOOT'))
    boot.add(Node('MBR.BIN', bytes(disk[0:512])))
    boot.add(Node('FAT16.BIN', bytes(disk[fs.part:fs.part + 512])))
    boot.add(Node('README.TXT', README.replace('\n', '\r\n').encode('ascii')))

    image = build(root)
    args.out.write_bytes(image)

    def count(node):
        return sum(count(x) if x.is_dir else 1 for x in node.items)
    import hashlib
    print(f'{args.out.name}: {len(image)} байт, файлов {count(root)}, SHA-256 {hashlib.sha256(image).hexdigest()}')


if __name__ == '__main__':
    main()
