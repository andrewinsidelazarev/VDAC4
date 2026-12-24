#!/usr/bin/env python3
# Добавить на готовый диск ядра «ПК 386» драйвер мыши и включить звук, не трогая остального (22.12.2026).
#
#   python tools/update_hdd.py ОБРАЗ --fd13 FD13LITE.img [--backup ПАПКА] [--dry]
#
# ОБРАЗ может лежать на карте Tang (сетевая папка): сценарий читает и пишет только нужные секторы — таблицу FAT,
# папки и несколько маленьких файлов, а не все 70 МБ. Программы, сохранения игр и всё прочее остаются на месте.
# Что делает:
#   1. FREEDOS\\BIN\\CTMOUSE.EXE — драйвер мыши из архива пакетов установщика FreeDOS (FD13LITE.img);
#   2. FDAUTO.BAT — добавляет строки CTMOUSE и SET BLASTER=A220 I5 D1 T3, если их ещё нет;
#   3. HIMEMX.EXE — правка одного байта, без неё не запускается Windows (tools/himemx.py);
#   4. NOSWAP.COM и строка NOSWAP в FDAUTO.BAT — DOS не просит сменить дискету (tools/noswap.py);
#   5. DEFAULT.CFG Doom II (в DOOM2 и DOOMDATA) — звук и музыка через Sound Blaster, остальные настройки не трогает.
# Прежнее содержимое всех изменённых мест сохраняется в --backup: файл СМЕЩЕНИЕ.bin на каждый кусок.
import argparse
import io
import re
import struct
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fat16 import Fat16  # noqa: E402
import himemx  # noqa: E402
import noswap  # noqa: E402

BLOCK = 16384
SOUND = {'snd_channels': 3, 'snd_musicdevice': 3, 'snd_sfxdevice': 3, 'snd_sbport': 544, 'snd_sbirq': 5, 'snd_sbdma': 1}


class Remote(Fat16):
    """Раздел, который читается с диска по частям: кусок загружается, когда он впервые понадобился."""

    def __init__(self, path):
        self.f = open(path, 'rb')
        size = self.f.seek(0, 2)
        self.d = bytearray(size)
        self.have = set()
        self.need(0, 63 * 512 + 512)
        fat = struct.unpack_from('<HBHBHHBH', self.d, 63 * 512 + 11)
        self.need(0, (63 + fat[2] + fat[3] * fat[7]) * 512 + fat[4] * 32)       # таблицы и корень
        super().__init__(self.d)
        self.before = bytes(self.d)

    def need(self, at, n):
        for b in range(at // BLOCK, (at + n - 1) // BLOCK + 1):
            if b not in self.have:
                self.have.add(b)
                self.f.seek(b * BLOCK)
                piece = self.f.read(BLOCK)
                self.d[b * BLOCK:b * BLOCK + len(piece)] = piece

    def load(self, cluster):                            # все кластеры цепочки — в память
        for c in self.chain(cluster):
            self.need(self.offset(c), self.csize)

    def folder(self, name, parent=0):
        at = self.find(parent, name)
        if at is None:
            return None
        c = struct.unpack_from('<H', self.d, at + 26)[0]
        self.load(c)
        return c

    def text(self, folder, name):
        at = self.find(folder, name)
        if at is None:
            return None
        self.load(struct.unpack_from('<H', self.d, at + 26)[0])
        return self.read(folder, name)[0]

    def store(self, data):                              # место под новые данные: загрузить, чтобы сравнить «было — стало»
        need = (len(data) + self.csize - 1) // self.csize
        for c in [c for c in range(2, self.clusters + 2) if self.get(c) == 0][:need]:
            self.need(self.offset(c), self.csize)
        return super().store(data)


ap = argparse.ArgumentParser()
ap.add_argument('image')
ap.add_argument('--fd13', type=Path, required=True)
ap.add_argument('--backup', type=Path)
ap.add_argument('--dry', action='store_true', help='только показать, что изменится')
args = ap.parse_args()

fs = Remote(args.image)
old = {b: bytes(fs.d[b * BLOCK:(b + 1) * BLOCK]) for b in fs.have}
need0 = fs.need


def need(at, n):                                        # запоминать каждый кусок таким, каким он был на карте
    known = set(fs.have)
    need0(at, n)
    for b in fs.have - known:
        old[b] = bytes(fs.d[b * BLOCK:(b + 1) * BLOCK])


fs.need = need
done = []
bin_dir = fs.folder('BIN', fs.folder('FREEDOS'))
if fs.find(bin_dir, 'CTMOUSE.EXE') is None:
    src = Fat16(bytearray(args.fd13.read_bytes()))
    packages = struct.unpack_from('<H', src.d, src.find(0, 'PACKAGES') + 26)[0]
    base = struct.unpack_from('<H', src.d, src.find(packages, 'BASE') + 26)[0]
    with zipfile.ZipFile(io.BytesIO(src.read(base, 'CTMOUSE.ZIP')[0])) as z:
        fs.write(bin_dir, 'CTMOUSE.EXE', z.read('BIN/CTMOUSE.EXE'))
    done.append('драйвер мыши CTMOUSE.EXE')
driver = himemx.fix(fs.text(bin_dir, 'HIMEMX.EXE'))
if driver:
    fs.write(bin_dir, 'HIMEMX.EXE', driver)
    done.append('HIMEMX.EXE: Windows видит верхнюю память')
if fs.find(bin_dir, 'NOSWAP.COM') is None:
    fs.write(bin_dir, 'NOSWAP.COM', noswap.COM)
    done.append('NOSWAP.COM: DOS не просит сменить дискету')
auto = fs.text(0, 'FDAUTO.BAT').decode('cp437')
lines = auto.replace('\r\n', '\n').rstrip('\n').split('\n')
have = [x.strip().upper() for x in lines]
extra = [x for x in ('NOSWAP', 'CTMOUSE', 'SET BLASTER=A220 I5 D1 T3') if x not in have]
if extra:
    at = next((i for i, x in enumerate(have) if x.startswith('ECHO VDAC4')), len(lines))
    lines[at:at] = extra
    fs.write(0, 'FDAUTO.BAT', ('\r\n'.join(lines) + '\r\n').encode('cp437'))
    done.append('FDAUTO.BAT: ' + ', '.join(extra))
for name in ('DOOM2', 'DOOMDATA'):
    folder = fs.folder(name)
    if folder is None:
        continue
    cfg = (fs.text(folder, 'DEFAULT.CFG') or b'').decode('cp437')
    new = cfg
    for key, value in SOUND.items():
        line = f'{key}\t\t{value}'
        new, n = re.subn(rf'(?m)^{key}[ \t]+[^\r\n]*', line, new)
        if not n:
            new = new.rstrip('\r\n') + ('\r\n' if new else '') + line + '\r\n'
    if new != cfg:
        fs.write(folder, 'DEFAULT.CFG', new.encode('cp437'))
        done.append(f'{name}\\DEFAULT.CFG: звук через Sound Blaster')
fs.f.close()

changed = [b for b in sorted(old) if old[b] != bytes(fs.d[b * BLOCK:b * BLOCK + len(old[b])])]
for x in done:
    print('  ' + x)
print(f'прочитано кусков по 16 КБ: {len(old)}, изменить: {len(changed)}')
if changed and not args.dry:
    if args.backup:
        args.backup.mkdir(parents=True, exist_ok=True)
        for b in changed:
            (args.backup / f'{b * BLOCK:09d}.bin').write_bytes(old[b])
    with open(args.image, 'r+b') as f:
        # сначала содержимое файлов, в конце — таблица FAT и корень (начало диска): оборвётся связь — диск останется прежним
        for b in sorted(changed, reverse=True):
            f.seek(b * BLOCK)
            f.write(fs.d[b * BLOCK:b * BLOCK + len(old[b])])
    with open(args.image, 'rb') as f:
        for b in changed:
            f.seek(b * BLOCK)
            if f.read(len(old[b])) != bytes(fs.d[b * BLOCK:b * BLOCK + len(old[b])]):
                raise SystemExit(f'кусок {b} записался неверно')
    print('записано и прочитано обратно: совпало')
