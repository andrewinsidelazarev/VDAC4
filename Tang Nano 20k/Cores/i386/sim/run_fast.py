#!/usr/bin/env python3
# Быстрый эмулятор ПК 386 (23.12.2026): собрать pc_fast.cpp вместе с устройствами слоя ESP и запустить.
#   python sim/run_fast.py ДИСК [--sec 60] [--out ПАПКА] [имя=значение…]
#     имя=значение — параметры эмулятора, описаны в начале pc_fast.cpp (cd=, keys=, until=, trap=, watch=…);
#     --build — только собрать.
# Диск не меняется: эмулятор держит его в памяти (save=ФАЙЛ — записать, что получилось).
# Временные файлы — в E:\zx\cache\tmp\i386\fast. Кадры — PNG, если Python умеет PIL, иначе PPM.
import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLANG = Path(r'E:\zx\llvm\bin\clang++.exe')
WORK = Path(r'E:\zx\cache\tmp\i386\fast')
DEVICES = ('pc_ide.c', 'pc_kbc.c', 'pc_cmos.c', 'pc_opl.c', 'pc_sound.c', 'pc_sb.c', 'pc_net.c', 'pc_nat.c')


def build():
    WORK.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TMP=str(WORK), TEMP=str(WORK))
    inc = ['-I', str(ROOT / 'esp' / 'main'), '-I', str(ROOT.parents[2] / 'ESP32 S3 Zero N8R8' / 'Firmware' / 'modules' / 'sdk' / 'include')]
    common = ['-O2', '-Wall', '-Wno-unused-parameter', '-Wno-deprecated-declarations', '-D_CRT_SECURE_NO_WARNINGS', *inc]
    jobs = [subprocess.Popen([str(CLANG.with_name('clang.exe')), '-std=gnu11', *common, '-c', str(ROOT / 'esp' / 'main' / f), '-o', str(WORK / (f + '.o'))], env=env)
            for f in DEVICES]
    for f in ('pc_fast', 'win_net'):
        jobs.append(subprocess.Popen([str(CLANG), '-std=c++20', *common, '-c', str(ROOT / 'sim' / f'{f}.cpp'), '-o', str(WORK / f'{f}.o')], env=env))
    jobs.append(subprocess.Popen([str(CLANG.with_name('clang.exe')), '-std=gnu11', *common, '-c', str(ROOT / 'sim' / 'esp_net.c'), '-o', str(WORK / 'esp_net.o')], env=env))
    if any([j.wait() for j in jobs]):
        sys.exit('не собралось')
    exe = WORK / 'pc_fast.exe'
    if exe.exists():            # эмулятор может работать прямо сейчас: занятый файл нельзя заменить, но можно переименовать
        for old in WORK.glob('pc_fast_old*.exe'):
            try:
                old.unlink()
            except OSError:
                pass
        exe.rename(WORK / f'pc_fast_old{os.getpid()}.exe')
    subprocess.run([str(CLANG), str(WORK / 'pc_fast.o'), str(WORK / 'win_net.o'), str(WORK / 'esp_net.o'), *[str(WORK / (f + '.o')) for f in DEVICES], '-lws2_32', '-liphlpapi', '-o', str(exe)], env=env, check=True)
    return exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('hdd', nargs='?')
    ap.add_argument('rest', nargs='*')
    ap.add_argument('--sec', default='60')
    ap.add_argument('--out', type=Path, default=WORK / 'run')
    ap.add_argument('--build', action='store_true')
    ap.add_argument('--no-build', action='store_true')
    a = ap.parse_args()
    exe = WORK / 'pc_fast.exe' if a.no_build else build()
    if a.build or not a.hdd:
        return
    a.out.mkdir(parents=True, exist_ok=True)
    for old in a.out.glob('fast_*.p*'):
        old.unlink()                                    # кадры прошлого запуска
    args = list(a.rest)
    for name, file in (('bios', 'BIOS.ROM'), ('vga', 'VGABIOS.ROM')):
        if not any(x.startswith(name + '=') for x in args):
            args.append(f'{name}={ROOT / "release" / "PC" / file}')
    with (a.out / 'run.log').open('wb') as log:
        subprocess.run([str(exe), str(a.out), a.sec, a.hdd, *args], stdout=log, stderr=subprocess.STDOUT)
    print((a.out / 'run.log').read_text(encoding='utf-8', errors='replace')[-3000:])


if __name__ == '__main__':
    main()
