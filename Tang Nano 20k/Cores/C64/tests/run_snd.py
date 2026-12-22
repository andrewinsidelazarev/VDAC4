# SPDX-License-Identifier: GPL-3.0-or-later
# Проверки C64.ELF на ПК (14.11.2026), clang как у тестов SID.ELF: синтез SID (snd_c64.c), весь звуковой путь
# (audio_host.c) и ввод — клавиатура, меню F11, Kempston (input_host.c). Стадия — E:\zx\cache\tmp\c64\snd: exe и WAV примеров.
import subprocess, sys
from pathlib import Path

sys.stdout.reconfigure(encoding='utf-8')

HERE = Path(__file__).resolve().parent
VDAC4 = HERE.parents[3]
CLANG = Path(r'E:\zx\llvm\bin\clang.exe')
STAGE = Path(r'E:\zx\cache\tmp\c64\snd')
STAGE.mkdir(parents=True, exist_ok=True)
exe = STAGE / 'snd_c64.exe'
sound = VDAC4 / 'ESP32 S3 Zero N8R8/Sound'
cmd = [str(CLANG), '-std=gnu11', '-O2', '-w', '-D_CRT_SECURE_NO_WARNINGS',
       '-I', str(sound / 'tests/stubs_sid'), '-I', str(sound / 'components/crsid'),
       '-I', str(VDAC4 / 'ESP32 S3 Zero N8R8/Firmware/modules/sdk/include'), '-I', str(HERE.parent / 'esp/main'),
       str(HERE / 'snd_c64.c'), '-o', str(exe)]
env = dict(__import__('os').environ, TMP=str(STAGE), TEMP=str(STAGE))
r = subprocess.run(cmd, capture_output=True, text=True, env=env)
if r.returncode:
    raise SystemExit('сборка: ' + r.stdout + r.stderr)
r = subprocess.run([str(exe), str(STAGE)], capture_output=True, env=env)
print(r.stdout.decode('utf-8', 'replace'))
code = r.returncode
# звуковой путь целиком: app.c (c64_audio.h) + c64_sid.c отдельным файлом, поддельная прошивка (audio_host.c)
exe2 = STAGE / 'audio_host.exe'
inc = cmd[cmd.index('-I'):cmd.index(str(HERE / 'snd_c64.c'))]
r = subprocess.run([str(CLANG), '-std=gnu11', '-O2', '-w', '-D_CRT_SECURE_NO_WARNINGS', *inc,
                    str(HERE / 'audio_host.c'), str(HERE.parent / 'esp/main/c64_sid.c'), str(HERE.parent / 'esp/main/ps2_hid.c'),
                    '-o', str(exe2)], capture_output=True, text=True, env=env)
if r.returncode:
    raise SystemExit('сборка audio_host: ' + r.stdout + r.stderr)
r = subprocess.run([str(exe2)], capture_output=True, env=env)
print(r.stdout.decode('utf-8', 'replace'))
code = code or r.returncode
# ввод: клавиатура, меню F11, Kempston (input_host.c — тот же app.c)
exe3 = STAGE / 'input_host.exe'
r = subprocess.run([str(CLANG), '-std=gnu11', '-O2', '-w', '-D_CRT_SECURE_NO_WARNINGS', *inc,
                    str(HERE / 'input_host.c'), str(HERE.parent / 'esp/main/c64_sid.c'), str(HERE.parent / 'esp/main/ps2_hid.c'),
                    '-o', str(exe3)], capture_output=True, text=True, env=env)
if r.returncode:
    raise SystemExit('сборка input_host: ' + r.stdout + r.stderr)
r = subprocess.run([str(exe3)], capture_output=True, env=env)
print(r.stdout.decode('utf-8', 'replace'))
raise SystemExit(code or r.returncode)
