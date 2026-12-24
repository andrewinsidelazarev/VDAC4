# SPDX-License-Identifier: GPL-3.0-or-later
# Загрузка ROM с карты Evo в MD.ELF на ПК (load_host.c — настоящий app.c с поддельной прошивкой), clang.
# Стадия — E:\zx\cache\tmp\mdtang\load.
import os, subprocess, sys
from pathlib import Path

sys.stdout.reconfigure(encoding='utf-8')
HERE = Path(__file__).resolve().parent
STAGE = Path(r'E:\zx\cache\tmp\mdtang\load')
STAGE.mkdir(parents=True, exist_ok=True)
exe = STAGE / 'load_host.exe'
env = dict(os.environ, TMP=str(STAGE), TEMP=str(STAGE))
r = subprocess.run([r'E:\zx\llvm\bin\clang.exe', '-std=gnu11', '-O2', '-w', '-D_CRT_SECURE_NO_WARNINGS', '-I', str(HERE.parent / 'esp/main'),
                    str(HERE / 'load_host.c'), str(HERE.parent / 'esp/main/ps2_hid.c'), '-o', str(exe)],
                   capture_output=True, text=True, encoding='utf-8', errors='replace', env=env)
if r.returncode:
    raise SystemExit('сборка: ' + r.stdout + r.stderr)
r = subprocess.run([str(exe)], capture_output=True, env=env, timeout=60)
print(r.stdout.decode('utf-8', 'replace'))
raise SystemExit(r.returncode)
