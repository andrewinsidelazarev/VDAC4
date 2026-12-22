# SPDX-License-Identifier: GPL-3.0-or-later
# Модель C64 VDAC4 (14.11.2026): Verilator + MSVC по netlist ядра после разводки Gowin (c64Vdac4.vo — опция
# -gen_verilog_sim_netlist; netlist синтеза в Gowin Education зашифрован, а этот — нет). Прогон: кадры HDMI в PNG,
# события SID, сверки моста SDRAM; см. c64_model.cpp.
# python run_model.py VO [--frames N] [--shots 30,60] [--script файл] [--stage папка] [--no-build] [--disk D64]
#   --disk — образ диска дисковода 1541 в SDRAM модели с 100000 (как его кладёт ESP), вставить — wr 0x16c 1.
#   VO — impl/pnr/c64Vdac4.vo сборки ядра (build.tcl с set_option -gen_verilog_sim_netlist 1).
# Стадия — на E: (E:\zx\cache\tmp\c64\model): obj, exe, кадры, run.log.
import argparse, hashlib, json, os, struct, subprocess, zlib
from pathlib import Path

SIM = Path(__file__).resolve().parent
ap = argparse.ArgumentParser()
ap.add_argument('vo', type=Path)
ap.add_argument('--frames', type=int, default=90)
ap.add_argument('--shots', default='30,60,89')
ap.add_argument('--script', default='-')
ap.add_argument('--stage', type=Path, default=Path(r'E:\zx\cache\tmp\c64\model'))
ap.add_argument('--no-build', action='store_true')
ap.add_argument('--threads', type=int, default=1)
ap.add_argument('--disk', type=Path)
args = ap.parse_args()

stage = args.stage
stage.mkdir(parents=True, exist_ok=True)
tool = Path(r'E:\zx\tools\rtl\ucrt64')
vc = Path(r'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207')
sdk = Path(r'C:\Program Files (x86)\Windows Kits\10'); v = '10.0.26100.0'
env = os.environ.copy()
env['PATH'] = str(tool / 'bin') + ';' + str(vc / 'bin/Hostx64/x64') + ';' + env['PATH']
env['VERILATOR_ROOT'] = str(tool / 'share/verilator')
env['INCLUDE'] = ';'.join(map(str, [vc / 'include', *[sdk / 'Include' / v / x for x in ['ucrt', 'shared', 'um']]]))
env['LIB'] = ';'.join(map(str, [vc / 'lib/x64', *[sdk / 'Lib' / v / x / 'x64' for x in ['ucrt', 'um']]]))
env['TMP'] = env['TEMP'] = r'E:\zx\cache\tmp'


def run(cmd, name, timeout=3600, cwd=stage):
    print(name, flush=True)
    with (stage / name).open('wb') as log:
        p = subprocess.run(list(map(str, cmd)), cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=timeout)
    if p.returncode:
        raise SystemExit((stage / name).read_text(encoding='utf-8', errors='replace')[-6000:])


vo = stage / 'c64Vdac4.vo'
vo.write_bytes(args.vo.read_bytes())
sources = [SIM / 'gowin_prims.v', SIM / 'sdr8_chip_model.v', SIM / 'c64_tb.sv', vo]
hashes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in sources + [SIM / 'c64_model.cpp']}
hashes['threads'] = str(args.threads)

if not args.no_build:
    run([tool / 'bin/verilator_bin.exe', '--cc', '-Wno-fatal', '-Wno-lint', '-Wno-style', '--no-timing',
         '-Wno-TIMESCALEMOD', '-Wno-MULTIDRIVEN', '-Wno-UNOPTFLAT', '--timescale', '100ps/100ps',
         '--x-assign', 'fast', '--x-initial', 'fast', '-O3', '--output-split', '30000', '--output-split-cfuncs', '3000',
         *(['--threads', str(args.threads)] if args.threads > 1 else []),
         '--top-module', 'c64_tb', '--Mdir', 'obj', *sources], 'verilator.log', 7200)
    inc = tool / 'share/verilator/include'
    command = ['/nologo', '/EHsc', '/std:c++20', '/utf-8', '/O2', '/MD', '/DVL_TIME_CONTEXT', '/MP16', '/bigobj',
               '/I' + str(inc), '/I' + str(inc / 'vltstd'), '/Iobj', str(SIM / 'c64_model.cpp'),
               *map(str, (stage / 'obj').glob('*.cpp')), str(inc / 'verilated.cpp'),
               str(inc / 'verilated_threads.cpp'), '/Fec64_model.exe']
    (stage / 'compile.rsp').write_text(subprocess.list2cmdline(command), encoding='utf-8')
    run([vc / 'bin/Hostx64/x64/cl.exe', '@compile.rsp'], 'compile.log', 7200)
    (stage / 'sources.json').write_text(json.dumps(hashes, indent=2) + '\n')
else:
    assert json.loads((stage / 'sources.json').read_text()) == hashes, 'исходники изменились — нужна сборка'

out = stage / 'run'
out.mkdir(exist_ok=True)
for p in out.glob('hdmi_*'):
    p.unlink()
script = str(Path(args.script).resolve()) if args.script != '-' else '-'
extra = []
if args.disk:                                       # слова для $readmemh: байт 4w+k — биты 8k…8k+7
    img = args.disk.read_bytes()
    img += bytes(-len(img) % 4)
    words = [img[i:i + 4][::-1].hex() for i in range(0, len(img), 4)]
    (stage / 'disk.hex').write_text(chr(10).join(words) + chr(10))
    extra = ['+disk=' + (stage / 'disk.hex').as_posix()]
p = subprocess.run([str(stage / 'c64_model.exe'), str(out), str(args.frames), args.shots, script, *extra], cwd=stage, env=env,
                   stdout=(stage / 'run.log').open('wb'), stderr=subprocess.STDOUT, timeout=6 * 3600)


def ppm_to_png(src, dst):
    data = src.read_bytes()
    parts = data.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    px = parts[3]
    raw = b''.join(b'\x00' + px[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    dst.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                    chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


for f in sorted(out.glob('hdmi_*.ppm')):
    ppm_to_png(f, f.with_suffix('.png'))
    f.unlink()
print((stage / 'run.log').read_text(encoding='utf-8', errors='replace')[-3000:])
raise SystemExit(p.returncode)
