#!/usr/bin/env python3
# Модель ПК VDAC4 (22.12.2026): Verilator + MSVC по исходникам ядра. Процессор исполняет тестовое ПЗУ
# (sim/rom/test.S), «ESP» — pc_model.cpp с настоящим pc_ide.c. Итог — шаги ПЗУ и кадр HDMI (frame.png).
#   python sim/run_model.py [--cycles N] [--lat N] [--no-build] [--stage ПАПКА]
#     --lat — через сколько тактов процессора «ESP» отвечает (1000 — 30 мкс)
#     --rom speed — вместо тестового ПЗУ идёт секундомер (sim/rom/speed.S): тактов процессора на команду
#     --rom page — отказ страницы посреди каждой команды (sim/rom/page.S): итог обязан совпасть с обычным
#     --rom doom — секундомер циклов «как в игре» (sim/rom/doom.S): стена, пол, умножение, вызов функции
# Загрузка настоящего BIOS с образа диска (файлы ПЗУ делает tools/make_roms.py):
#   python sim/run_model.py --hdd ОБРАЗ [--bios ФАЙЛ] [--vga ФАЙЛ] [--keys «мс:код.код,…»] [--until ТЕКСТ]
#     --cycles здесь — сколько тактов машины считать (33 млн — секунда; на ПК это около 80 секунд);
#     --keys — нажатия клавиш кодами набора 2; --until — остановиться, когда текст появится на экране ПК.
#   Журнал — run.log в стадии, кадры HDMI — run/boot_NNN.png.
# Стадия — на E: (E:\zx\cache\tmp\i386\model). На диск C: ничего не пишется.
import argparse
import os
import shutil
import struct
import subprocess
import zlib
from pathlib import Path

SIM = Path(__file__).resolve().parent
ROOT = SIM.parent
ap = argparse.ArgumentParser()
ap.add_argument('--cycles', type=int, default=30_000_000)
ap.add_argument('--lat', type=int, default=1000)
ap.add_argument('--no-build', action='store_true')
ap.add_argument('--check-fetch', action='store_true',
                help='при сборке добавить проверку арбитража и адресов выборки команд (ускорение p)')
ap.add_argument('--model-only', action='store_true',
                help='пересобрать только pc_model.cpp и устройства ESP; машина — из прошлой сборки (секунды, а не минуты)')
ap.add_argument('--stage', type=Path, default=Path(r'E:\zx\cache\tmp\i386\model'))
ap.add_argument('--rom', choices=['test', 'speed', 'doom', 'page', 'posted'], default='test')
ap.add_argument('--dcache-bits', type=int, help='размер кэша данных для пробы: 9 — 8 КБ (как в ядре), 10 — 16 КБ')
ap.add_argument('--icache-bits', type=int, help='размер кэша кода для пробы: 9 — 8 КБ (как в ядре), 10 — 16 КБ')
ap.add_argument('--keep-src', action='store_true',
                help='не копировать исходники машины в стадию: собрать то, что уже лежит в её папке src '
                     '(для пробы с нарочно испорченным блоком — проверка самой проверки)')
ap.add_argument('--hdd', type=Path)
ap.add_argument('--bios', type=Path, default=ROOT / 'release' / 'PC' / 'BIOS.ROM')
ap.add_argument('--vga', type=Path, default=ROOT / 'release' / 'PC' / 'VGABIOS.ROM')
ap.add_argument('--cd', help='привод компакт-дисков вторым устройством: путь к образу ISO или «-» — привод без диска')
ap.add_argument('--keys', default='-')
ap.add_argument('--until', default='')
args = ap.parse_args()

stage = args.stage
stage.mkdir(parents=True, exist_ok=True)
tool = Path(r'E:\zx\tools\rtl\ucrt64')
llvm = Path(r'E:\zx\llvm\bin')
vc = Path(r'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207')
sdk = Path(r'C:\Program Files (x86)\Windows Kits\10')
v = '10.0.26100.0'
env = os.environ.copy()
env['PATH'] = str(tool / 'bin') + ';' + str(vc / 'bin/Hostx64/x64') + ';' + env['PATH']
env['VERILATOR_ROOT'] = str(tool / 'share/verilator')
env['INCLUDE'] = ';'.join(map(str, [vc / 'include', *[sdk / 'Include' / v / x for x in ['ucrt', 'shared', 'um']]]))
env['LIB'] = ';'.join(map(str, [vc / 'lib/x64', *[sdk / 'Lib' / v / x / 'x64' for x in ['ucrt', 'um']]]))
env['TMP'] = env['TEMP'] = r'E:\zx\cache\tmp'


def run(cmd, name, timeout=3600):
    print(name, flush=True)
    with (stage / name).open('wb') as log:
        p = subprocess.run(list(map(str, cmd)), cwd=stage, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=timeout)
    if p.returncode:
        raise SystemExit((stage / name).read_text(encoding='utf-8', errors='replace')[-6000:])


# тестовое ПЗУ: clang (встроенный ассемблер) и ld.lld
run([llvm / 'clang.exe', '--target=i386-unknown-none-elf', '-c', SIM / f'rom/{args.rom}.S', '-o', f'{args.rom}.o'],
    'rom_as.log')
run([llvm / 'ld.lld.exe', '--image-base=0', '-T', SIM / 'rom/test.ld', '--oformat', 'binary', '-o', f'{args.rom}.bin',
     f'{args.rom}.o'], 'rom_ld.log')

# исходники машины — плоско в стадию: таблицы $readmemh и вставки `include лежат рядом
src = stage / 'src'
src.mkdir(exist_ok=True)
if not args.keep_src:
    for folder in (ROOT / 'fpga' / 'gen', ):
        for f in folder.iterdir():
            shutil.copyfile(f, src / f.name)
    for name in ('pc_iodisp.sv', 'pc_sdram.sv', 'pc_opl_stub.sv', 'pc_iotab.hex'):
        shutil.copyfile(ROOT / 'fpga' / name, src / name)
    for name in ('pc_tb.sv', 'sdram_sim.v'):
        shutil.copyfile(SIM / name, src / name)
for name, bits in (('DCACHE', args.dcache_bits), ('ICACHE', args.icache_bits)):      # проба другого размера кэша
    if bits:
        core = src / 'pc_core.sv'
        text = core.read_text(encoding='utf-8')
        old = f'.{name}_SET_BITS(CACHE_SET_BITS)'
        assert text.count(old) == 1, old
        core.write_text(text.replace(old, f'.{name}_SET_BITS({bits})'), encoding='utf-8', newline='\n')
order = ['z386_pkg.sv', 'alu.sv', 'alu_alt.sv', 'biu.sv', 'decoder.sv', 'dsp_mul.sv', 'l1_cache.sv', 'l1_icache.sv',
         'paging_tlb.sv', 'paging_unit.sv', 'paging_walker.sv', 'prefetch.sv', 'protection.sv', 'segmentation_unit.sv',
         'ucode_rom.sv', 'z386.sv', 'nano_vga_regs.sv', 'nano_video.sv', 'nano_pit0.sv', 'nano_pic.sv', 'nano_audio.sv',
         'pc_core.sv', 'pc_iodisp.sv', 'pc_sdram.sv', 'pc_opl_stub.sv', 'sdram_sim.v', 'pc_tb.sv']

inc = tool / 'share/verilator/include'
own = ['/nologo', '/EHsc', '/std:c++20', '/utf-8', '/O2', '/MD', '/DVL_TIME_CONTEXT', '/MP16', '/bigobj',
       '/I' + str(inc), '/I' + str(inc / 'vltstd'), '/Iobj', '/I' + str(ROOT / 'esp' / 'main'),
       '/I' + str(ROOT.parents[2] / 'ESP32 S3 Zero N8R8' / 'Firmware' / 'modules' / 'sdk' / 'include'),
       str(SIM / 'pc_model.cpp'), *[str(ROOT / 'esp' / 'main' / f) for f in ('pc_ide.c', 'pc_kbc.c', 'pc_cmos.c', 'pc_opl.c', 'pc_sound.c', 'pc_sb.c', 'pc_net.c', 'pc_nat.c')],
       str(SIM / 'win_net.cpp'), 'ws2_32.lib', 'iphlpapi.lib']
if args.model_only:
    # машина уже собрана: её файлы .obj лежат в стадии, заново идут только наши четыре файла
    keep = [str(f) for f in stage.glob('*.obj') if f.stem not in ('pc_model', 'pc_ide', 'pc_kbc', 'pc_cmos', 'pc_opl', 'pc_sound', 'pc_sb', 'pc_net', 'pc_nat', 'win_net')]
    (stage / 'compile.rsp').write_text(subprocess.list2cmdline(own + keep + ['/Fepc_model.exe']), encoding='utf-8')
    run([vc / 'bin/Hostx64/x64/cl.exe', '@compile.rsp'], 'compile.log', 7200)
elif not args.no_build:
    obj = stage / 'obj'
    if obj.exists():
        shutil.rmtree(obj)                      # своя папка стадии
    run([tool / 'bin/verilator_bin.exe', '--cc', '-Wno-fatal', '-Wno-lint', '-Wno-style', '--no-timing',
         '-Wno-TIMESCALEMOD', '-Wno-MULTIDRIVEN', '-Wno-UNOPTFLAT', '--timescale', '100ps/100ps',
         '--x-assign', 'fast', '--x-initial', 'fast', '-O3', '--output-split', '30000', '--output-split-cfuncs', '3000',
         *(['-DPC_CHECK_FETCH'] if args.check_fetch else []),
         '-DPC_SIM', '-I' + str(src), '--top-module', 'pc_tb', '--Mdir', obj, *[src / f for f in order]],
        'verilator.log', 7200)
    command = own + [*map(str, obj.glob('*.cpp')), str(inc / 'verilated.cpp'), str(inc / 'verilated_threads.cpp'),
                     '/Fepc_model.exe']
    (stage / 'compile.rsp').write_text(subprocess.list2cmdline(command), encoding='utf-8')
    run([vc / 'bin/Hostx64/x64/cl.exe', '@compile.rsp'], 'compile.log', 7200)

out = stage / 'run'
out.mkdir(exist_ok=True)
# модель запускается в папке исходников: там таблицы процессора и карта портов
if args.cd:
    env['PC_MODEL_CD'] = '-' if args.cd == '-' else str(Path(args.cd).resolve())
if args.hdd:
    for old in out.glob('boot_*.p*'):
        old.unlink()                            # кадры прошлого запуска
    # пути — полные: модель запускается в другой папке
    command = [str(stage / 'pc_model.exe'), 'boot', str(out), str(args.cycles), str(args.lat), str(args.bios.resolve()),
               str(args.vga.resolve()), str(args.hdd.resolve()), args.keys] + ([args.until] if args.until else [])
else:
    command = [str(stage / 'pc_model.exe'), *(['speed'] if args.rom in ('speed', 'doom') else []), str(stage / f'{args.rom}.bin'),
               str(out), str(args.cycles), str(args.lat)]
log_name = 'run.log' if args.rom == 'test' or args.hdd else f'run_{args.rom}.log'      # свой журнал: прогоны идут рядом
p = subprocess.run(command, cwd=src, env=env, stdout=(stage / log_name).open('wb'), stderr=subprocess.STDOUT,
                   timeout=12 * 3600)


def ppm_to_png(source, dest):
    data = source.read_bytes()
    parts = data.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    px = parts[3]
    raw = b''.join(b'\x00' + px[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    dest.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                     chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


if (out / 'frame.ppm').exists():
    ppm_to_png(out / 'frame.ppm', out / 'frame.png')
for ppm in out.glob('boot_*.ppm'):
    ppm_to_png(ppm, ppm.with_suffix('.png'))
    ppm.unlink()
print((stage / log_name).read_text(encoding='utf-8', errors='replace')[-4000:])
raise SystemExit(p.returncode)
