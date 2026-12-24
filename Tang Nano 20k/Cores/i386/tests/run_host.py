#!/usr/bin/env python3
# Проверки программ слоя ESP на ПК (22.12.2026): код устройств ПК собирается clang вместе с моделью машины.
# Запуск: python tests/run_host.py   Временные файлы — в E:\zx\cache\tmp\i386\host.
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLANG = Path(r'E:\zx\llvm\bin\clang.exe')
WORK = Path(r'E:\zx\cache\tmp\i386\host')
TESTS = {'ide': ['tests/ide_host.c', 'esp/main/pc_ide.c'],
         'kbd': ['tests/kbd_host.c', 'esp/main/pc_kbc.c', 'esp/main/pc_cmos.c'],
         'menu': ['tests/menu_host.c', 'esp/main/pc_menu.c'],
         'snd': ['tests/snd_host.c', 'esp/main/pc_opl.c', 'esp/main/pc_sound.c', 'esp/main/pc_sb.c'],
         'cache': ['tests/cache_host.c', 'esp/main/pc_cache.c'],
         'fat': ['tests/fat_host.c', 'esp/main/pc_fat.c'],
         'net': ['tests/net_host.c', 'esp/main/pc_net.c', 'esp/main/pc_nat.c'],
         'wifi': ['tests/wifi_host.c', 'esp/main/pc_net.c', 'esp/main/pc_nat.c']}      # sim/esp_net.c включён в сам файл


def run(name):
    WORK.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TMP=str(WORK), TEMP=str(WORK))
    exe = WORK / f'{name}_host.exe'
    cmd = [str(CLANG), '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Wno-unused-parameter', '-D_CRT_SECURE_NO_WARNINGS',
           '-finput-charset=UTF-8', '-I', str(ROOT / 'esp' / 'main'),
           '-I', str(ROOT.parents[2] / 'ESP32 S3 Zero N8R8' / 'Firmware' / 'modules' / 'sdk' / 'include')] + [str(ROOT / f) for f in TESTS[name]] + ['-o', str(exe)] + (['-lws2_32', '-Wno-deprecated-declarations'] if name == 'wifi' else [])
    build = subprocess.run(cmd, capture_output=True, text=True, encoding='utf-8', errors='replace', env=env)
    if build.stdout.strip() or build.stderr.strip():
        print((build.stdout + build.stderr).strip()[:3000])
    if build.returncode != 0:
        print(f'{name}: не собрался')
        return False
    extra = []
    if name == 'fat':                                           # установочный компакт-диск: готовый или собранный тут же
        disc, fd13 = ROOT / 'release' / 'PC' / 'I386.ISO', Path(r'E:\zx\FreeDOS\FD13-LiteUSB\FD13LITE.img')
        if fd13.is_file() and (ROOT / 'release' / 'PC' / 'HDD.IMG').is_file():
            disc = WORK / 'I386.ISO'
            subprocess.run([sys.executable, '-B', '-X', 'utf8', str(ROOT / 'tools' / 'make_iso.py'), '--fd13', str(fd13), '--out', str(disc)],
                           check=True, capture_output=True, env=env)
        if disc.is_file():
            extra = [str(disc)]
    r = subprocess.run([str(exe), str(ROOT), str(WORK)] + extra, capture_output=True, env=env, timeout=120)
    out = r.stdout.decode('utf-8', errors='replace')
    print('\n'.join('  ' + x for x in out.strip().splitlines()[-25:]))
    ok = r.returncode == 0 and 'PASS' in out
    if ok and name == 'fat' and 'пропущено' not in out:         # созданные диски — независимой сверкой
        import fat_check
        ok = fat_check.check(ROOT / 'release' / 'PC' / 'HDD.IMG', [WORK / f'new{k}.img' for k in range(4)])
        if ok and extra:
            ok = fat_check.check_iso(extra[0], [WORK / 'cd0.img', WORK / 'cd1.img'])
    return ok


def main():
    names = sys.argv[1:] or list(TESTS)
    bad = [n for n in names if not run(n)]
    print('ИТОГ: все проверки прошли' if not bad else 'ИТОГ: не прошли — ' + ', '.join(bad))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
