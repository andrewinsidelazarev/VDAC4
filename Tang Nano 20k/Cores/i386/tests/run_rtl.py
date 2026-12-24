#!/usr/bin/env python3
# Проверки блоков ядра на модели (Icarus Verilog): каждый стенд сам сверяет ответы и печатает PASS или FAIL.
# Запуск: python tests/run_rtl.py [имя стенда…]   (без имён — все)
# Временные файлы — в E:\zx\cache\tmp\i386\rtl (на диск C: ничего не пишется).
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = Path(r'E:\zx\tools\rtl\ucrt64\bin')
WORK = Path(r'E:\zx\cache\tmp\i386\rtl')

# стенд: (файл стенда, исходники ядра, параметры стенда)
SDRAM = ('tests/tb_sdram.sv', ['fpga/pc_sdram.sv', 'tests/sdram_model.sv'])
BENCHES = {
    'iodisp': ('tests/tb_iodisp.sv', ['fpga/pc_iodisp.sv'], []),
    'sdram': SDRAM + ([],),
    'sdram_d3': SDRAM + (['-Ptb_sdram.CLK_DLY=3.0'],),          # такт микросхемы позже на 3 нс
    'sdram_d55': SDRAM + (['-Ptb_sdram.CLK_DLY=5.5'],),         # и на 5,5 нс
    'sdram_d75': SDRAM + (['-Ptb_sdram.CLK_DLY=7.5'],),         # и на 7,5 нс — с запасом к расчёту по разводке
}
# Блок растяжки до 720p: 400, 350 и 480 строк картинки; данные строк готовы сразу, никогда (блок рисует только
# к сроку) и с опозданием до 60 мкс при сдвинутом такте машины. Стенд сверяет каждую точку двух кадров.
SCALER = ('tests/tb_scaler.sv', ['fpga/pc_scaler.sv'])
for _n in (400, 350, 480):
    BENCHES[f'scaler_{_n}'] = SCALER + ([f'-Ptb_scaler.LINES={_n}'],)
    BENCHES[f'scaler_{_n}_force'] = SCALER + ([f'-Ptb_scaler.LINES={_n}', '-Ptb_scaler.READY=1', '-Ptb_scaler.PH=3.1'],)
    BENCHES[f'scaler_{_n}_late'] = SCALER + ([f'-Ptb_scaler.LINES={_n}', '-Ptb_scaler.READY=2', '-Ptb_scaler.PH=9.7'],)


def run(name):
    tb, sources, params = BENCHES[name]
    files = [ROOT / tb] + [ROOT / s for s in sources]
    if not all(f.is_file() for f in files):
        print(f'{name}: нет файлов — пропущен')
        return True
    work = WORK / name
    work.mkdir(parents=True, exist_ok=True)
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
                         errors='replace', env=env, cwd=work, timeout=300)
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
