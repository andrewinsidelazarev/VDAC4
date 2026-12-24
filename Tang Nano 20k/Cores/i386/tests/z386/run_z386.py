#!/usr/bin/env python3
# Проверки защищённого режима от автора процессора z386 (E:\zx\z386\tests, 94 штуки) на нашем процессоре (23.12.2026).
#
#   python run_z386.py [--core our|author] [--no-build] [ПРОВЕРКА …]
#
# Программы проверок переводит nasm_lite.py (NASM не нужен), стенд — авторский tb_protected_mode.sv, собирают Verilator и
# MSVC. --core author гоняет исходный процессор автора: так проверяется сам переводчик — итог обязан совпасть со
# списком автора protected_mode_baseline.txt. Стадия — E:\zx\cache\tmp\i386\z386t\our или …\author.
import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import nasm_lite                                                # noqa: E402

ROOT = HERE.parent.parent
Z386 = Path(r'E:\zx\z386')
TOOL = Path(r'E:\zx\tools\rtl\ucrt64')
VC = Path(r'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207')
SDK = Path(r'C:\Program Files (x86)\Windows Kits\10')
V = '10.0.26100.0'
ap = argparse.ArgumentParser()
ap.add_argument('tests', nargs='*')
ap.add_argument('--core', choices=['our', 'author'], default='our')
ap.add_argument('--no-build', action='store_true')
ap.add_argument('--log', action='store_true', help='печатать журнал стенда')
ap.add_argument('--plus', default='', help='добавочные ключи стенда, например +trace_instr')
ap.add_argument('--dbg', help='файл со строками Verilog: добавить в конец модуля z386 (только в стадии) — для поиска ошибок')
args = ap.parse_args()

stage = Path(r'E:\zx\cache\tmp\i386\z386t') / args.core
(stage / 'bin').mkdir(parents=True, exist_ok=True)
env = os.environ.copy()
env['PATH'] = str(TOOL / 'bin') + ';' + str(VC / 'bin/Hostx64/x64') + ';' + env['PATH']
env['VERILATOR_ROOT'] = str(TOOL / 'share/verilator')
env['INCLUDE'] = ';'.join(map(str, [VC / 'include', *[SDK / 'Include' / V / x for x in ('ucrt', 'shared', 'um')]]))
env['LIB'] = ';'.join(map(str, [VC / 'lib/x64', *[SDK / 'Lib' / V / x / 'x64' for x in ('ucrt', 'um')]]))
env['TMP'] = env['TEMP'] = r'E:\zx\cache\tmp'
FILES = ['z386_pkg.sv', 'alu.sv', 'alu_alt.sv', 'biu.sv', 'decoder.sv', 'dsp_mul.sv', 'l1_cache.sv', 'l1_icache.sv', 'paging_tlb.sv',
         'paging_unit.sv', 'paging_walker.sv', 'prefetch.sv', 'protection.sv', 'segmentation_unit.sv', 'ucode_rom.sv', 'z386.sv']


def run(cmd, log):
    with (stage / log).open('wb') as f:
        p = subprocess.run(list(map(str, cmd)), cwd=stage, env=env, stdout=f, stderr=subprocess.STDOUT)
    if p.returncode:
        raise SystemExit((stage / log).read_text(encoding='utf-8', errors='replace')[-5000:])


def build():
    src, obj = stage / 'src', stage / 'obj'
    for d in (src, obj):
        if d.exists():
            shutil.rmtree(d)                                    # свои папки стадии
    src.mkdir()
    for f in (Z386 if args.core == 'author' else ROOT / 'fpga' / 'gen').iterdir():
        if f.suffix in ('.sv', '.svh', '.hex', '.v'):
            shutil.copyfile(f, src / f.name)
    tb = (Z386 / 'tests' / 'tb_protected_mode.sv').read_text(encoding='utf-8')
    if args.core == 'our':                                      # у нас короче адрес, лишний вход A20 и включение кэша
        old = '        .addr(addr),\n'
        assert tb.count(old) == 1
        tb = tb.replace(old, '        .addr(addr[24:2]),\n        .cache_ram_enable(1\'b1),\n        .a20_gate(1\'b1),\n')
        old = '    wire [31:2] addr;       // 4-byte aligned address\n'
        assert tb.count(old) == 1
        tb = tb.replace(old, old + '    assign addr[31:25] = 7\'d0;\n')
    (src / 'tb_protected_mode.sv').write_text(tb, encoding='utf-8', newline='\n')
    if args.dbg:
        cpu = (src / 'z386.sv').read_text(encoding='utf-8')
        cut = cpu.index('endmodule')
        (src / 'z386.sv').write_text(cpu[:cut] + Path(args.dbg).read_text(encoding='utf-8') + cpu[cut:], encoding='utf-8', newline='\n')
    order = [src / f for f in FILES if (src / f).exists()] + [src / 'tb_protected_mode.sv']
    run([TOOL / 'bin/verilator_bin.exe', '--cc', '-Wno-fatal', '-Wno-lint', '-Wno-style', '--timing', '-Wno-MULTIDRIVEN', '-Wno-UNOPTFLAT',
         '-Wno-TIMESCALEMOD', '-O3', '--output-split', '30000', '-I' + str(src), '--top-module', 'tb_protected_mode', '--Mdir', obj, *order],
        'verilator.log')
    main = (Z386 / 'tests' / 'sim_main_protected_mode.cpp').read_text(encoding='utf-8')
    main = re.sub(r'^.*traceEverOn.*\n', '', main, flags=re.M)
    (stage / 'main.cpp').write_text(main, encoding='utf-8')
    inc = TOOL / 'share/verilator/include'
    (stage / 'cl.rsp').write_text(subprocess.list2cmdline(
        ['/nologo', '/EHsc', '/std:c++20', '/utf-8', '/O2', '/MD', '/DVL_TIME_CONTEXT', '/MP8', '/bigobj', '/I' + str(inc), '/I' + str(inc / 'vltstd'),
         '/Iobj', 'main.cpp', *map(str, obj.glob('*.cpp')), *[str(inc / f) for f in ('verilated.cpp', 'verilated_threads.cpp', 'verilated_timing.cpp')],
         '/Fetb.exe']), encoding='utf-8')
    run([VC / 'bin/Hostx64/x64/cl.exe', '@cl.rsp'], 'cl.log')


# сборку памяти и ключи запуска берём у автора: его run_simulation печатает и разбирает то же самое
spec = importlib.util.spec_from_file_location('author', Z386 / 'tests' / 'test_protected_mode.py')
author = importlib.util.module_from_spec(spec)
spec.loader.exec_module(author)
if not args.no_build:
    build()
author.VERILATOR_EXE = stage / 'tb.exe'
author.SCRIPT_DIR = stage / 'src'                               # здесь лежат таблицы процессора
os.environ['SIM_PLUSARGS'] = args.plus


class Shown:                                                    # стенд прервал сам себя ($fatal): показать, что он сказал
    PIPE, STDOUT = subprocess.PIPE, subprocess.STDOUT

    @staticmethod
    def run(cmd, **kw):
        p = subprocess.run(cmd, **kw)
        if p.returncode:
            raise RuntimeError('; '.join((p.stdout or '').strip().splitlines()[-3:]))
        return p


author.subprocess = Shown


def one(name):
    cfg = author.TESTS[name]
    try:
        work = stage / 'bin' / name
        work.mkdir(exist_ok=True)
        (work / 'a.bin').write_bytes(nasm_lite.assemble(author.TESTS_DIR / cfg['asm'], work))
        phys = author.build_memory_image(cfg, work / 'a.bin', work / 'a.hex')
        ok, bad, late, text = author.run_simulation(name, cfg, work / 'a.hex', phys, cycles=cfg.get('cycles', 20000))
        (work / 'run.log').write_text(text, encoding='utf-8')
        return name, 'PASS' if ok else 'FAIL' if bad else 'TIMEOUT' if late else '?', text
    except (Exception, SystemExit) as e:
        return name, 'ОШИБКА', str(e)[:500]


base = dict(re.findall(r'^(PASS|FAIL) (\S+)', (Z386 / 'tests/protected_mode_baseline.txt').read_text(), re.M) and
            [(n, r) for r, n in re.findall(r'^(PASS|FAIL) (\S+)', (Z386 / 'tests/protected_mode_baseline.txt').read_text(), re.M)])
names = args.tests or sorted(author.TESTS)
bad = 0
with ThreadPoolExecutor(6) as pool:
    for name, result, text in pool.map(one, names):
        was = base.get(name, 'нет')
        good = result == 'PASS'
        bad += not good
        if args.core == 'author':
            if good != (was == 'PASS'):
                print(f'НЕ КАК У АВТОРА: {name}: у нас {result}, у него {was}', text[:200] if result == 'ОШИБКА' else '')
        elif not good:
            print(f'{result:8} {name} (у автора {was})', text[:200] if result == 'ОШИБКА' else '')
        if args.log:
            print(text)
print(f'ИТОГ: проверок {len(names)}, не прошло {bad}')
