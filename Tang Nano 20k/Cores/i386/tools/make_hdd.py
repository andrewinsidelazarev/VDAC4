#!/usr/bin/env python3
# Образ жёсткого диска для ядра «ПК 386» (22.12.2026): чистый FreeDOS 1.3 с приглашением C:\> .
#
#   python tools/make_hdd.py --image FD13LITE.img [--dn dn151.zip] [--doom2 ОБРАЗ.ISO] [--out ФАЙЛ]
#
# ЧТО НУЖНО СКАЧАТЬ САМОМУ. Образ FreeDOS 1.3 «LiteUSB» (32 МБ, раздел FAT16):
#   https://www.ibiblio.org/pub/micro/pc-stuff/freedos/files/distributions/1.3/official/FD13-LiteUSB.zip
# в архиве — FD13LITE.img. Это установочная флешка: после загрузки она ищет привод компакт-дисков и
# запускает установщик. Нам нужен обычный диск C: с DOS — сценарий правит копию образа:
#
#   1. FDCONFIG.SYS и FDAUTO.BAT заменяет короткими: HimemX, командный процессор, путь, приглашение.
#      Поиск привода и установщик не запускаются. Привод компакт-дисков подключается сразу: драйвер
#      UDVD2.SYS (он видит привод ATAPI нашего ядра) и SHSUCDX — он даёт диску букву D:. Образ диска
#      в приводе меняется из меню ядра (F11) на ходу.
#   2. В ядре KERNEL.SYS ставит «ждать F5/F8 ноль секунд» (байт 12 блока настроек CONFIG в начале файла;
#      так же его меняет команда SYS CONFIG). Иначе каждая загрузка стоит две секунды.
#      Заодно убирает из корня остатки установщика — SETUP.BAT и папку PACKAGES (15 МБ архивов).
#   3. В папку C:\TEST кладёт проверочные программы автора порта Nano386 (dos_test\*.COM из его архива):
#      защищённый режим, XMS, VGA, скорость. Папка стоит в пути — их можно звать по имени.
#   4. С ключом --dn — DOS Navigator 1.51 в папку C:\DN (запуск командой dn). Его архив тоже надо скачать:
#        https://www.ritlabs.com/download/files3/dn/dn151.zip   (786 272 байта)
#      RIT Research Labs выпустила эту версию как свободную: распространять можно, сохраняя её уведомление
#      (README.TXT внутри архива, он тоже ложится в C:\DN).
#   5. С ключом --doom2 — игру Doom II с её компакт-диска (образ ISO пользователя, в репозитории его нет):
#      готовая к запуску копия лежит на диске в папке DOOM2CD — она целиком идёт в C:\DOOM2. Рядом кладётся
#      DEFAULT.CFG с настройками Sound Blaster. Запуск: cd \doom2, затем doom2.
#
# ДИСК РАЗМЕЧАЕТСЯ ЗАНОВО: 70 МБ, кластеры по 16 КБ. На скачанном образе кластеры по 2 КБ, и Doom II грузился
# минутами: файл DOOM2.WAD (14,8 МБ) — это цепочка из 7 тысяч кластеров, а FreeDOS при каждом переходе назад
# по файлу проходит её от начала. В модели 97 % времени загрузки игры уходило в ядро DOS, диск при этом
# читался по 30–75 КБ/с (22.12.2026). С кластерами по 16 КБ цепочка в 8 раз короче. Меньше 70 МБ с такими
# кластерами нельзя: у FAT16 их должно быть не меньше 4085. Загрузочный код берётся со скачанного образа.
# Геометрия — 16 головок, 63 сектора; её же отдаёт наш контроллер IDE (esp/main/pc_ide.c). Итог по умолчанию — release/PC/HDD.IMG; на карту Tang он идёт как /PC/HDD.IMG.
#
# Файловую систему сценарий правит сам (FAT16, только то, что нужно: заменить файл, создать файл и папку).
import argparse
import hashlib
import io
import struct
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fat16 import Fat16  # noqa: E402
import himemx  # noqa: E402
import noswap  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
ARCHIVE = ROOT / 'Nano386_Pipe_v003_g2_BL616_v141_DUAL_BUILD_full.zip'

CONFIG_SYS = '''!LASTDRIVE=Z
!BUFFERS=20
!FILES=40
DOS=HIGH
DEVICE=\\FREEDOS\\BIN\\HIMEMX.EXE
DEVICE=\\FREEDOS\\BIN\\UDVD2.SYS /D:VDACCD01
SHELL=\\FREEDOS\\BIN\\COMMAND.COM \\FREEDOS\\BIN /E:1024 /P=\\FDAUTO.BAT
'''
AUTOEXEC = '''@echo off
SET DOSDIR=\\FREEDOS
SET PATH=%dosdir%\\BIN;C:\\DN;C:\\TEST
SET DIRCMD=/OGN
PROMPT $P$G
NOSWAP
SHSUCDX /D:VDACCD01 /Q
CTMOUSE
SET BLASTER=A220 I5 D1 T3
echo VDAC4 PC 386 - FreeDOS 1.3
'''


ap = argparse.ArgumentParser()
ap.add_argument('--image', type=Path, required=True, help='FD13LITE.img из архива FD13-LiteUSB.zip')
ap.add_argument('--dn', type=Path, help='dn151.zip — положить DOS Navigator 1.51 в C:\\DN')
ap.add_argument('--doom2', type=Path, help='образ компакт-диска Doom II: папка DOOM2CD пойдёт в C:\\DOOM2')
ap.add_argument('--cylinders', type=int, default=136, help='размер диска: цилиндров по 504 КБ')
ap.add_argument('--cluster-kb', type=int, default=16, help='размер кластера, КБ (32 — цепочки ещё короче, но диск нужен от 130 МБ)')
ap.add_argument('--run', default='', help='команды в конец FDAUTO.BAT через «;» — для проб в модели: запуск без набора на клавиатуре')
ap.add_argument('--out', type=Path, default=ROOT / 'release' / 'PC' / 'HDD.IMG')
args = ap.parse_args()

old = Fat16(bytearray(args.image.read_bytes()))         # скачанный диск: только читаем
fs = Fat16.format(old, args.cylinders, args.cluster_kb * 2)
image = fs.d
# остатки установщика FreeDOS (сценарий установки и 15 МБ архивов пакетов) не переносим
fs.copy_tree(0, old, 0, skip=('SETUP.BAT', 'PACKAGES'))
# драйвер мыши CTMOUSE — из архива пакетов того же установщика: в готовой системе образа его нет
packages = struct.unpack_from('<H', old.d, old.find(0, 'PACKAGES') + 26)[0]
base = struct.unpack_from('<H', old.d, old.find(packages, 'BASE') + 26)[0]
with zipfile.ZipFile(io.BytesIO(old.read(base, 'CTMOUSE.ZIP')[0])) as z:
    dos_bin = struct.unpack_from('<H', fs.d, fs.find(struct.unpack_from('<H', fs.d, fs.find(0, 'FREEDOS') + 26)[0], 'BIN') + 26)[0]
    fs.write(dos_bin, 'CTMOUSE.EXE', z.read('BIN/CTMOUSE.EXE'))

# драйвер верхней памяти: без правки не запускаются Windows 3.x и установщик Windows 95 (tools/himemx.py)
fs.write(dos_bin, 'HIMEMX.EXE', himemx.fix(fs.read(dos_bin, 'HIMEMX.EXE')[0]))
# дисководов у ПК нет: не просить «вставьте дискету в B:» (tools/noswap.py)
fs.write(dos_bin, 'NOSWAP.COM', noswap.COM)

# 1. файлы запуска (строки DOS кончаются парой CR LF)
fs.write(0, 'FDCONFIG.SYS', CONFIG_SYS.replace('\n', '\r\n').encode('ascii'))
autoexec = AUTOEXEC + ''.join(c.strip() + '\n' for c in args.run.split(';') if c.strip())
fs.write(0, 'FDAUTO.BAT', autoexec.replace('\n', '\r\n').encode('ascii'))

# 2. ядро: не ждать F5/F8. Блок настроек: «CONFIG» со смещения 2, длина, затем байты; третий — секунды ожидания.
kernel, first = fs.read(0, 'KERNEL.SYS')
if kernel[2:8] != b'CONFIG' or kernel[12] != 2:
    raise SystemExit('KERNEL.SYS не тот: блок настроек CONFIG не найден или ожидание уже не 2 секунды')
image[fs.offset(first) + 12] = 0

# 3. проверочные программы автора — в C:\TEST
test = fs.mkdir('TEST')
count = 0
with zipfile.ZipFile(ARCHIVE) as z:
    for item in sorted(z.namelist()):
        if '/dos_test/' in item and item.upper().endswith('.COM'):
            fs.write(test, Path(item).name, z.read(item))
            count += 1

# 4. DOS Navigator: всё дерево архива — в C:\DN (подпапки COLORS, RUS, ENG и другие)
dn_files = 0
if args.dn:
    dn_root = fs.mkdir('DN')
    with zipfile.ZipFile(args.dn) as z:
        for item in z.namelist():
            parts = item.split('/')
            folder = dn_root
            for sub in parts[:-1]:
                folder = fs.mkdir(sub, folder)
            if parts[-1]:                               # имя с косой чертой в конце — сама папка
                fs.write(folder, parts[-1], z.read(item))
                dn_files += 1

# 5. Doom II: папка DOOM2CD компакт-диска — в C:\DOOM2
doom_files = 0
if args.doom2:
    iso = args.doom2.open('rb')

    def iso_dir(lba, size):
        """Записи каталога ISO 9660: (имя, сектор, длина, папка ли)."""
        iso.seek(lba * 2048)
        d, at, out = iso.read(size), 0, []
        while at < len(d):
            n = d[at]
            if n == 0:                                  # до конца сектора записей больше нет
                at = (at // 2048 + 1) * 2048
                continue
            name = d[at + 33:at + 33 + d[at + 32]]
            if name not in (b'\0', b'\1'):
                out.append((name.decode('ascii').split(';')[0], struct.unpack_from('<I', d, at + 2)[0],
                            struct.unpack_from('<I', d, at + 10)[0], bool(d[at + 25] & 2)))
            at += n
        return out

    iso.seek(16 * 2048)
    pvd = iso.read(2048)
    if pvd[1:6] != b'CD001':
        raise SystemExit('--doom2: это не образ ISO 9660')
    top = iso_dir(struct.unpack_from('<I', pvd, 158)[0], struct.unpack_from('<I', pvd, 166)[0])
    game = [e for e in top if e[0] == 'DOOM2CD' and e[3]]
    if not game:
        raise SystemExit('--doom2: в образе нет папки DOOM2CD')
    doom = fs.mkdir('DOOM2')
    for name, lba, size, is_dir in iso_dir(game[0][1], game[0][2]):
        if not is_dir:
            iso.seek(lba * 2048)
            fs.write(doom, name, iso.read(size))
            doom_files += 1
    if fs.find(doom, 'DOOM2.EXE') is None or fs.find(doom, 'DOOM2.WAD') is None:
        raise SystemExit('--doom2: в папке DOOM2CD нет DOOM2.EXE или DOOM2.WAD')
    # настройки звука: 3 — Sound Blaster (порт 220h, прерывание 5, DMA 1); музыку он играет через AdLib.
    # Остальное игра возьмёт по умолчанию.
    fs.write(doom, 'DEFAULT.CFG', b'snd_channels\t\t3\r\nsnd_musicdevice\t\t3\r\nsnd_sfxdevice\t\t3\r\n'
                                  b'snd_sbport\t\t544\r\nsnd_sbirq\t\t5\r\nsnd_sbdma\t\t1\r\n')
    iso.close()

args.out.parent.mkdir(parents=True, exist_ok=True)
args.out.write_bytes(image)
free = sum(1 for c in range(2, fs.clusters + 2) if fs.get(c) == 0)
print(f'{args.out.name}: {len(image)} байт, программ в C:\\TEST — {count}, файлов DOS Navigator — {dn_files}, '
      f'файлов Doom II — {doom_files}, свободно {free * fs.csize // 1024} КБ')
print('SHA-256', hashlib.sha256(image).hexdigest())
