#!/usr/bin/env python3
# Проверки блоков ядра на модели (Icarus Verilog): каждый стенд сам сверяет ответы и печатает PASS или FAIL.
# Запуск: python tests/run_rtl.py [имя стенда…]   (без имён — все)
# Временные файлы — в E:\zx\cache\tmp\i386\rtl (на диск C: ничего не пишется).
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = Path(r'E:\zx\tools\rtl\ucrt64\bin')
WORK = Path(r'E:\zx\cache\tmp\i386\rtl')
# Модели блоков ПЛИС из установленного Gowin (в хранилище не лежат — это код Gowin). Другое место — в переменной
# окружения GOWIN_SIMLIB. Нужны стенду запуска HDMI; нет файла — стенд пропускается.
SIMLIB = Path(os.environ.get('GOWIN_SIMLIB', r'C:\Gowin\Gowin_V1.9.11.03_Education_x64\IDE\simlib\gw2a\prim_sim.v'))

# стенд: (файл стенда, исходники ядра, параметры стенда)
SDRAM = ('tests/tb_sdram.sv', ['fpga/pc_sdram.sv', 'tests/sdram_model.sv'])
BENCHES = {
    # Сначала python tools/prepare.py. В planar нужны только pc_core и встроенный автомат записи.
    'planar': ('tests/tb_planar.sv', ['fpga/gen/pc_core.sv'], ['-i', '-s', 'tb_planar']),
    'snoop': ('tests/tb_snoop.sv', ['fpga/gen/l1_icache.sv'], []),
    'fetch_arb': ('tests/tb_fetch_arb.sv', ['fpga/gen/z386_pkg.sv', 'fpga/gen/prefetch.sv',
                  'fpga/gen/paging_tlb.sv', 'fpga/gen/paging_walker.sv', 'fpga/gen/paging_unit.sv'], ['-s', 'tb_fetch_arb']),
    'prefetch': ('tests/tb_prefetch.sv', ['fpga/gen/z386_pkg.sv', 'fpga/gen/prefetch.sv'], []),
    'iodisp': ('tests/tb_iodisp.sv', ['fpga/pc_iodisp.sv'], []),
    'sdram': SDRAM + ([],),
    'sdram_d3': SDRAM + (['-Ptb_sdram.CLK_DLY=3.0'],),          # такт микросхемы позже на 3 нс
    'sdram_d55': SDRAM + (['-Ptb_sdram.CLK_DLY=5.5'],),         # и на 5,5 нс
    'sdram_d75': SDRAM + (['-Ptb_sdram.CLK_DLY=7.5'],),         # и на 7,5 нс — с запасом к расчёту по разводке
}
# Блок растяжки до 480p: 400, 350 и 480 строк картинки; данные строк готовы сразу, никогда (блок рисует только
# к сроку) и с опозданием до 60 мкс при сдвинутом такте машины. Стенд сверяет каждую точку при переходах 95 → 100 → 95%.
SCALER = ('tests/tb_scaler.sv', ['fpga/pc_scaler.sv'])
# Запуск выхода HDMI на моделях Gowin: делитель и сериализатор (исходник 'gowin:…' — имена блоков).
BENCHES['hdmi_start'] = ('tests/tb_hdmi_start.sv', ['fpga/pc_hdmi_start.sv', 'gowin:GSR,CLKDIV,OSER10'], [])
BENCHES['hdmi_words'] = ('tests/tb_hdmi_words.sv', ['fpga/hdmi_tx.sv', 'fpga/tmds_encoder.sv'], [])
BENCHES['checker_hdmi'] = ('tests/tb_checker_hdmi.sv', ['fpga/pc_scaler.sv', 'fpga/hdmi_tx.sv', 'fpga/tmds_encoder.sv'], [])
for _n in (400, 350, 480):
    BENCHES[f'scaler_{_n}'] = SCALER + ([f'-Ptb_scaler.LINES={_n}'],)
    BENCHES[f'scaler_{_n}_force'] = SCALER + ([f'-Ptb_scaler.LINES={_n}', '-Ptb_scaler.READY=1', '-Ptb_scaler.PH=3.1'],)
    BENCHES[f'scaler_{_n}_late'] = SCALER + ([f'-Ptb_scaler.LINES={_n}', '-Ptb_scaler.READY=2', '-Ptb_scaler.PH=9.7'],)


def run(name):
    tb, sources, params = BENCHES[name]
    work = WORK / name
    work.mkdir(parents=True, exist_ok=True)
    files = [ROOT / tb]
    for s in sources:
        if s == 'fpga/gen/paging_unit.sv':
            # Icarus не поддерживает automatic у локальных переменных внутри always_ff.
            # Вычисляем их там же при каждом входе в блок. Копия только для стенда.
            tmp = work / 'paging_unit.sv'
            text = (ROOT / s).read_text(encoding='utf-8')
            text = re.sub(r'automatic logic (\[\d+:0\]) (\w+) = ', r'logic \1 \2; \2 = ', text)
            # Объявление до первого использования и явные ветви для enum.
            text = text.replace('reg        fast_path_pending;', '').replace(
                'wire idle_pf_req =', 'reg fast_path_pending;\nwire idle_pf_req =')
            text = text.replace('state <= req_mem_posted_done ? PG_CROSS_PREP2 : PG_CROSS_WAIT1;',
                                'if (req_mem_posted_done) state <= PG_CROSS_PREP2; else state <= PG_CROSS_WAIT1;')
            tmp.write_text(text, encoding='utf-8')
            files.append(tmp)
            continue
        if not s.startswith('gowin:'):
            files.append(ROOT / s)
            continue
        if not SIMLIB.is_file():
            print(f'{name}: нет библиотеки Gowin ({SIMLIB}) — пропущен')
            return True
        lib = SIMLIB.read_text(encoding='latin-1')           # блоки по именам — в отдельный файл рабочей папки
        parts = [re.search(rf'^module\s+{m}\b.*?^endmodule', lib, re.S | re.M).group(0) for m in s[6:].split(',')]
        (work / 'gowin_prims.v').write_text('`timescale 1ps/1ps\n' + '\n\n'.join(parts) + '\n', encoding='latin-1', newline='\n')
        files.append(work / 'gowin_prims.v')
    if not all(f.is_file() for f in files):
        print(f'{name}: нет файлов — пропущен')
        return True
    (work / 'zero_tab.hex').write_text('00000\n' * 1024, encoding='ascii')     # пустая карта портов стенда
    env = dict(os.environ, TMP=str(WORK), TEMP=str(WORK), PATH=str(TOOLS) + os.pathsep + os.environ['PATH'])
    vvp = work / f'{name}.vvp'
    build = subprocess.run([str(TOOLS / 'iverilog.exe'), '-g2012', '-Wall', '-DPC_SIM', '-o', str(vvp)] + params + [str(f) for f in files],
                           capture_output=True, text=True, encoding='utf-8', errors='replace', env=env, cwd=work)
    notes = [x for x in (build.stdout + build.stderr).splitlines() if x.strip() and 'timescale' not in x]
    if build.returncode != 0:
        print(f'{name}: не собрался\n' + '\n'.join(notes))
        return False
    sim = subprocess.run([str(TOOLS / 'vvp.exe'), '-n', str(vvp)], capture_output=True, text=True, encoding='utf-8',
                         errors='replace', env=env, cwd=work, timeout=600)
    out = sim.stdout + sim.stderr
    ok = 'PASS' in out and 'FAIL' not in out and 'ОШИБКА' not in out
    for line in notes[:8] + out.strip().splitlines()[-12:]:
        print(f'  {line}')
    return ok


def main():
    from concurrent.futures import ThreadPoolExecutor
    names = sys.argv[1:] or list(BENCHES)
    with ThreadPoolExecutor(max_workers=4) as pool:                 # стенды независимы — идут разом
        results = dict(zip(names, pool.map(run, names)))
    bad = [n for n, ok in results.items() if not ok]
    print('ИТОГ: все стенды прошли' if not bad else 'ИТОГ: не прошли — ' + ', '.join(bad))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
