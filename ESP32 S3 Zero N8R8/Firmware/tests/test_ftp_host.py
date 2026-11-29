"""Сквозная проверка дат FTP-сервера прошивки на ПК.

Настоящий FtpServer (src/ftp_server.cpp) вместе с VfsBridge и VfsClient
собирается MSVC в стенд tools/host_ftp. Вместо Z80 за каналом стоит эмулятор
Wild Commander поверх обычной папки (tools/host_smb/z80_sim.cpp), вместо
Wi-Fi — сокеты Windows. Клиент — обычный ftplib.

Проверяется, что даты файлов доходят до LIST, MLSD, MLST и MDTM; что MFMT
записывает дату в файл; что пояс из zifi.ini сдвигает UTC в нужную сторону.
С эмулятором старых плагинов (ZIFI_SIM_NO_DATES) сервер обязан обходиться без
дат и отказывать в MFMT, не трогая файл: старый FTP-плагин понял бы режим
OPEN=3 как запись и удалил бы его.

RMD (0.1.184) удаляет каталог со всем содержимым: файлы по одному, подкаталоги снизу вверх, в
обход «.» и «..», и больше имён, чем помещается в один проход; первый отказ удаления
останавливает обход. Со старым плагином (без байта возможностей в FTP_START) RMD отказывает, не
тронув ни одного файла: тот плагин каталог по DELETE не найдёт, и дерево опустело бы, а папка
осталась. Без Visual Studio Build Tools тесты пропускаются.

LIST и NLST (0.1.184) разбирают аргумент как «ls»: ключи «-la», путь каталога, путь файла, маска в
последнем компоненте; записей «.» и «..» (их отдаёт FINDNEXT WC) в них нет. Проверка WinINet — им
пользуется Проводник Windows: FtpFindFirstFile по подпапке и удаление папки так, как его делает
Проводник (обход на стороне клиента).
"""
import ctypes
import datetime
import ftplib
import io
import os
import pathlib
import shutil
import socket
import subprocess
import tempfile
import time
import unittest

from test_weather_parse import ROOT, find_vcvars, short

BUILD = ROOT / '.test-build' / 'host_ftp'
UTC = datetime.timezone.utc
SOURCES = [
    ('tools/host_ftp/main.cpp', 'main.obj'),
    ('tools/host_smb/z80_sim.cpp', 'z80_sim.obj'),
    ('tools/host_smb/crash_report.cpp', 'crash_report.obj'),
    ('src/ftp_server.cpp', 'ftp_server.obj'),
    ('src/vfs_bridge.cpp', 'vfs_bridge.obj'),
    ('src/vfs_client.cpp', 'vfs_client.obj'),
    ('src/fat_allocation_cache.cpp', 'fat_allocation_cache.obj'),
    ('src/spsc_ring.cpp', 'spsc_ring.obj'),
    ('src/protocol.cpp', 'protocol.obj'),
    ('src/z80_transport.cpp', 'z80_transport.obj'),
    ('src/fat_time.cpp', 'fat_time.obj'),
    # тома «SD Card Tang» и «USB Drive ESP32» (0.1.184): TangVfs прошивки над FatFs на образах
    ('src/tang_vfs.cpp', 'tang_vfs.obj'),
    ('tools/host_smb/host_fatfs.cpp', 'host_fatfs.obj'),
]
INCLUDES = ['tools/host_ftp/stubs', 'tests/stubs_host', 'include', 'tools/host_smb',
            'components/fatfs/src', 'tools/host_smb/fatfs_host']
# FatFs (язык C) — отдельным проходом, заглушки FreeRTOS для C — в fatfs_host/c (как host_smb)
FATFS = [('components/fatfs/src/ff.c', 'ff.obj'), ('components/fatfs/src/ffunicode.c', 'ffunicode.obj')]
FATFS_INCLUDES = ['tools/host_smb/fatfs_host/c', 'tools/host_smb/fatfs_host', 'components/fatfs/src']


def build_host_ftp() -> pathlib.Path | None:
    vcvars = find_vcvars()
    if vcvars is None:
        return None
    BUILD.mkdir(parents=True, exist_ok=True)
    flags = ('/nologo /c /EHsc /std:c++17 /O2 /utf-8 /D_CRT_SECURE_NO_WARNINGS '
             '/DZIFI_HOST_BUILD /D_WINDOWS /FIzifi_msvc_prelude.h ' +
             ' '.join(f'/I "{short(ROOT / path)}"' for path in INCLUDES))
    lines = ['@echo off', f'call "{short(vcvars)}" >nul 2>nul || exit /b 1']
    lines += [f'cl {flags} "{short(ROOT / source)}" /Fo:{obj} || exit /b 1'
              for source, obj in SOURCES]
    c_flags = ('/nologo /c /TC /utf-8 /O2 /W3 /D_CRT_SECURE_NO_WARNINGS ' +
               ' '.join(f'/I "{short(ROOT / path)}"' for path in FATFS_INCLUDES))
    lines += [f'cl {c_flags} "{short(ROOT / source)}" /Fo:{obj} || exit /b 1'
              for source, obj in FATFS]
    lines.append('cl /nologo ' + ' '.join(obj for _, obj in SOURCES + FATFS) +
                 ' /Fe:host_ftp.exe /link ws2_32.lib')
    script = BUILD / 'build_host.bat'
    script.write_text('\r\n'.join(lines) + '\r\n', encoding='ascii')
    result = subprocess.run(['cmd.exe', '/c', short(script)], capture_output=True,
                            cwd=short(BUILD))
    if result.returncode != 0:
        output = (result.stdout.decode('cp866', 'replace') +
                  result.stderr.decode('cp866', 'replace'))
        raise AssertionError(f'сборка host_ftp.exe не удалась:\n{output}')
    return BUILD / 'host_ftp.exe'


def free_port() -> int:
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]


def stamp(year, month, day, hour, minute, second) -> float:
    return datetime.datetime(year, month, day, hour, minute, second,
                             tzinfo=UTC).timestamp()


class HostFtpDatesTest(unittest.TestCase):
    exe: pathlib.Path

    GAME = stamp(2024, 3, 15, 11, 30, 20)
    OLD = stamp(2001, 5, 6, 7, 8, 10)

    @classmethod
    def setUpClass(cls) -> None:
        exe = build_host_ftp()
        if exe is None:
            raise unittest.SkipTest('нет MSVC (vcvars64.bat): стенд FTP пропущен')
        cls.exe = exe

    def setUp(self) -> None:
        self.root = pathlib.Path(tempfile.mkdtemp(prefix='zifi_ftp_'))
        (self.root / 'GAME.TAP').write_bytes(b'x' * 1234)
        os.utime(self.root / 'GAME.TAP', (self.GAME, self.GAME))
        (self.root / 'OLD.TXT').write_bytes(b'old')
        os.utime(self.root / 'OLD.TXT', (self.OLD, self.OLD))
        # Свежий файл — вчерашний: LIST показывает для него часы, а не год.
        self.recent = round(time.time()) // 2 * 2 - 86400
        (self.root / 'RECENT.TXT').write_bytes(b'new')
        os.utime(self.root / 'RECENT.TXT', (self.recent, self.recent))
        (self.root / 'DOCS').mkdir()
        self.process = None
        self.ftp = None
        self.extra_dirs: list[pathlib.Path] = []
        self.extra_files: list[pathlib.Path] = []
        self.stdout_file = None

    def tearDown(self) -> None:
        if self.ftp is not None:
            try:
                self.ftp.quit()
            except (OSError, ftplib.Error, EOFError):
                pass
        if self.process is not None:
            self.process.kill()
            self.process.wait(timeout=10)
        shutil.rmtree(self.root, ignore_errors=True)
        if self.stdout_file is not None:
            self.stdout_file.close()
        for folder in self.extra_dirs:
            shutil.rmtree(folder, ignore_errors=True)
        for file in self.extra_files:
            file.unlink(missing_ok=True)

    def start(self, timezone_hours: int = 0, dates: bool = True,
              env: dict[str, str] | None = None, timeout: float = 10,
              stdout: pathlib.Path | None = None) -> ftplib.FTP:
        port = free_port()
        environment = dict(os.environ)
        for name in ('ZIFI_SIM_NO_DATES', 'ZIFI_SIM_FTP_CAPS', 'ZIFI_SIM_DOT_ENTRIES',
                     'ZIFI_SIM_FAIL_DELETE'):
            environment.pop(name, None)
        if not dates:
            environment['ZIFI_SIM_NO_DATES'] = '1'
        environment.update(env or {})
        target = subprocess.DEVNULL
        if stdout is not None:
            if self.stdout_file is not None:
                self.stdout_file.close()
            self.stdout_file = open(stdout, 'wb')
            target = self.stdout_file
        self.process = subprocess.Popen(
            [str(self.exe), str(self.root), str(port), str(timezone_hours)],
            stdout=target, stderr=subprocess.DEVNULL, env=environment)
        deadline = time.monotonic() + 15
        while True:
            try:
                ftp = ftplib.FTP()
                ftp.connect('127.0.0.1', port, timeout=timeout)
                break
            except OSError:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.2)
        ftp.login('zx', 'zx')
        self.ftp = ftp
        return ftp

    def listing(self, ftp: ftplib.FTP) -> dict[str, str]:
        lines: list[str] = []
        ftp.retrlines('LIST', lines.append)
        # В именах тестовых файлов пробелов нет, а в дате «Mar 15  2024» их
        # два подряд — поэтому имя берётся последним полем.
        return {line.rsplit(' ', 1)[-1]: line for line in lines}

    def test_dates_reach_list_mlsd_mlst_and_mdtm(self) -> None:
        ftp = self.start()
        features = ftp.sendcmd('FEAT')
        for feature in ('MDTM', 'MFMT', 'MLST type*;size*;modify*;'):
            self.assertIn(feature, features)

        facts = {name: data for name, data in ftp.mlsd()}
        self.assertEqual(facts['GAME.TAP']['modify'], '20240315113020')
        self.assertEqual(facts['GAME.TAP']['size'], '1234')
        self.assertEqual(facts['GAME.TAP']['type'], 'file')
        self.assertEqual(facts['OLD.TXT']['modify'], '20010506070810')
        self.assertEqual(facts['DOCS']['type'], 'dir')
        self.assertIn('modify', facts['DOCS'])

        lines = self.listing(ftp)
        self.assertIn(' 1234 Mar 15  2024 GAME.TAP', lines['GAME.TAP'])
        self.assertIn(' May  6  2001 OLD.TXT', lines['OLD.TXT'])
        recent = datetime.datetime.fromtimestamp(self.recent, UTC)
        self.assertIn(recent.strftime(' %b ') + f'{recent.day:2d}' +
                      recent.strftime(' %H:%M RECENT.TXT'), lines['RECENT.TXT'])

        self.assertEqual(ftp.sendcmd('MDTM GAME.TAP'), '213 20240315113020')
        self.assertIn('modify=20240315113020; /GAME.TAP', ftp.sendcmd('MLST GAME.TAP'))

    def test_retr_and_stor_carry_files_of_many_windows(self) -> None:
        # 0.1.141: RETR читает следующее окно, пока отправляет прежнее. Файлы — от пустого до
        # нескольких окон по 16 КиБ с неполным хвостом; загрузка и скачивание — байт в байт.
        import random
        sizes = [0, 1, 1000, 16384, 16385, 100_000, 300_001]
        for size in sizes:
            (self.root / f'R{size}.BIN').write_bytes(random.Random(size).randbytes(size))
        ftp = self.start()
        for size in sizes:
            got = bytearray()
            ftp.retrbinary(f'RETR R{size}.BIN', got.extend)
            self.assertEqual(bytes(got), (self.root / f'R{size}.BIN').read_bytes(), f'RETR {size}')
        data = random.Random(7).randbytes(200_003)
        ftp.storbinary('STOR UP.BIN', io.BytesIO(data))
        self.assertEqual((self.root / 'UP.BIN').read_bytes(), data, 'STOR')
        got = bytearray()
        ftp.retrbinary('RETR UP.BIN', got.extend)
        self.assertEqual(bytes(got), data, 'RETR после STOR')

    def test_failed_stor_keeps_the_session(self) -> None:
        # 0.1.186: запись на карту отказала (ZIFI_SIM_FAIL_WRITE=all — каждое окно, как сбой SD) —
        # 426, недописанного файла нет, а сеанс жив: следующие команды идут. До 0.1.186 после этого
        # 426 сервер закрывал и управляющее соединение (dropControl) — клиент входил заново.
        ftp = self.start(env={'ZIFI_SIM_FAIL_WRITE': 'all'})
        with self.assertRaises(ftplib.error_temp) as raised:
            ftp.storbinary('STOR CUT.BIN', io.BytesIO(b'x' * 50_000))
        self.assertTrue(str(raised.exception).startswith('426'), str(raised.exception))
        self.assertEqual(ftp.sendcmd('NOOP')[:3], '200', 'сеанс после 426 жив')
        self.assertNotIn('CUT.BIN', ftp.nlst())
        self.assertFalse((self.root / 'CUT.BIN').exists())
        ftp.storbinary('STOR AFTER.TXT', io.BytesIO(b''))   # без окон записи — проходит
        self.assertEqual((self.root / 'AFTER.TXT').read_bytes(), b'', 'и после 426 запись идёт')

    def test_mfmt_writes_modification_time_into_file(self) -> None:
        ftp = self.start()
        self.assertEqual(ftp.sendcmd('MFMT 20200102030406 GAME.TAP'),
                         '213 Modify=20200102030406; GAME.TAP')
        self.assertEqual(os.stat(self.root / 'GAME.TAP').st_mtime,
                         stamp(2020, 1, 2, 3, 4, 6))
        self.assertEqual(ftp.sendcmd('MDTM GAME.TAP'), '213 20200102030406')
        # FAT хранит секунды с шагом 2: ответ называет то, что записано.
        self.assertEqual(ftp.sendcmd('MFMT 20200102030407 GAME.TAP'),
                         '213 Modify=20200102030406; GAME.TAP')
        self.assertEqual((self.root / 'GAME.TAP').read_bytes(), b'x' * 1234)
        with self.assertRaises(ftplib.error_perm):
            ftp.sendcmd('MFMT 19791231235958 GAME.TAP')      # FAT не кодирует
        with self.assertRaises(ftplib.error_perm):
            ftp.sendcmd('MFMT 2020010203040 GAME.TAP')
        with self.assertRaises(ftplib.error_perm):
            ftp.sendcmd('MFMT 20200102030406 NOSUCH.BIN')

    def test_timezone_from_zifi_ini_shifts_utc(self) -> None:
        # На карте местное время: при time:+3 штамп 11:30:20 — это 08:30:20 UTC.
        ftp = self.start(timezone_hours=3)
        self.assertEqual(ftp.sendcmd('MDTM GAME.TAP'), '213 20240315083020')
        facts = {name: data for name, data in ftp.mlsd()}
        self.assertEqual(facts['GAME.TAP']['modify'], '20240315083020')
        lines = self.listing(ftp)
        self.assertIn(' Mar 15  2024 GAME.TAP', lines['GAME.TAP'])
        # LIST — тоже UTC: Проводник Windows (как клиенты Linux и macOS) считает
        # его время всемирным и с местным временем карты показывал файл на пояс позже.
        utc = datetime.datetime.fromtimestamp(self.recent - 3 * 3600, UTC)
        self.assertIn(utc.strftime(' %b ') + f'{utc.day:2d}' + utc.strftime(' %H:%M RECENT.TXT'),
                      lines['RECENT.TXT'])
        # И обратно: 03:04:06 UTC ложится на карту как 06:04:06 местного.
        ftp.sendcmd('MFMT 20200102030406 GAME.TAP')
        self.assertEqual(os.stat(self.root / 'GAME.TAP').st_mtime,
                         stamp(2020, 1, 2, 6, 4, 6))
        self.assertEqual(ftp.sendcmd('MDTM GAME.TAP'), '213 20200102030406')

    def test_old_plugin_without_dates(self) -> None:
        ftp = self.start(dates=False)
        facts = {name: data for name, data in ftp.mlsd()}
        self.assertEqual(facts['GAME.TAP']['size'], '1234')
        self.assertNotIn('modify', facts['GAME.TAP'])
        self.assertIn(' 1234 Jan 01 00:00 GAME.TAP', self.listing(ftp)['GAME.TAP'])
        with self.assertRaises(ftplib.error_perm):
            ftp.sendcmd('MDTM GAME.TAP')
        with self.assertRaises(ftplib.error_perm):
            ftp.sendcmd('MFMT 20200102030406 GAME.TAP')
        self.assertEqual((self.root / 'GAME.TAP').read_bytes(), b'x' * 1234)
        self.assertEqual(os.stat(self.root / 'GAME.TAP').st_mtime, self.GAME)

    # --- тома (0.1.184) ---------------------------------------------------------------------------

    def volume_folder(self, name: str) -> pathlib.Path:
        """Папка-образец для тома: файл и подкаталог с файлом (их копию стенд кладёт в образ)."""
        folder = self.root.parent / f'{self.root.name}_{name}'
        (folder / 'SUB').mkdir(parents=True)
        (folder / f'{name}.TXT').write_bytes(name.encode() * 100)
        (folder / 'SUB' / 'IN.BIN').write_bytes(bytes(range(256)) * 40)
        self.extra_dirs.append(folder)
        return folder

    def start_volume(self, pick: int, **env: str) -> tuple[ftplib.FTP, str]:
        """Сервер, запущенный как плагином 0.18: вопрос о томах (#FF), затем том pick."""
        env.update({'ZIFI_SIM_FTP_VOLUME': '255', 'ZIFI_SIM_FTP_PICK': str(pick)})
        out = self.root.parent / f'{self.root.name}_out.txt'
        self.extra_files.append(out)
        ftp = self.start(env=env, stdout=out)
        return ftp, out.read_text(encoding='utf-8', errors='replace')

    def test_volume_query_lists_present_volumes(self) -> None:
        tang, usb = self.volume_folder('TANG'), self.volume_folder('USB')
        _, text = self.start_volume(0, ZIFI_HOST_TANG=str(tang), ZIFI_HOST_USB=str(usb))
        self.assertIn('FTP volumes mask=7', text, 'Evo, Tang и USB')
        self.ftp.quit()
        self.ftp = None
        self.process.kill()
        self.process.wait(timeout=10)
        _, text = self.start_volume(0, ZIFI_HOST_TANG=str(tang), ZIFI_HOST_TANG_ABSENT='1')
        self.assertIn('FTP volumes mask=1', text, 'карты Tang нет — только Evo')

    def test_empty_file_is_stored_on_every_volume(self) -> None:
        # 0.1.186: файл длиной 0 — 226 и пустой файл; поверх непустого — тоже пустой. До 0.1.186 —
        # 426 data-empty, файл удалялся, сеанс закрывался (на плате 29.11.2026, том SD Card Tang).
        # Карта Evo — через плагин (MKFILE размера 0), карта Tang и флешка — FatFs ESP.
        tang, usb = self.volume_folder('TANG'), self.volume_folder('USB')
        for pick in (0, 1, 2):
            with self.subTest(volume=pick):
                if self.ftp is not None:
                    self.ftp.quit()
                    self.ftp = None
                    self.process.kill()
                    self.process.wait(timeout=10)
                ftp, _ = self.start_volume(pick, ZIFI_HOST_TANG=str(tang), ZIFI_HOST_USB=str(usb))
                self.assertTrue(ftp.storbinary('STOR EMPTY.TXT', io.BytesIO(b'')).startswith('226'))
                self.assertEqual(ftp.size('EMPTY.TXT'), 0)
                self.assertIn('EMPTY.TXT', ftp.nlst())
                got = bytearray()
                ftp.retrbinary('RETR EMPTY.TXT', got.extend)
                self.assertEqual(bytes(got), b'')
                ftp.storbinary('STOR FULL.TXT', io.BytesIO(b'some data'))
                self.assertEqual(ftp.size('FULL.TXT'), 9)
                ftp.storbinary('STOR FULL.TXT', io.BytesIO(b''))
                self.assertEqual(ftp.size('FULL.TXT'), 0, 'пустой поверх непустого')
                self.assertEqual(ftp.sendcmd('NOOP')[:3], '200', 'сеанс жив')
                if pick == 0:
                    self.assertEqual((self.root / 'EMPTY.TXT').read_bytes(), b'', 'на карте Evo')
                    self.assertEqual((self.root / 'FULL.TXT').read_bytes(), b'')

    # --- русские имена от Проводника (0.1.187) ------------------------------------------------------

    def restart_volume(self, pick: int, **env: str) -> int:
        """Сервер заново на томе pick; вернуть его порт (для WinINet и клиента «байтами»)."""
        if self.ftp is not None:
            self.ftp.quit()
            self.ftp = None
        if self.process is not None:            # прежний сервер — прочь (он держит файл вывода)
            self.process.kill()
            self.process.wait(timeout=10)
            self.process = None
        ftp, _ = self.start_volume(pick, **env)
        port = ftp.sock.getpeername()[1]
        ftp.quit()
        self.ftp = None
        return port

    @staticmethod
    def utf8_client(port: int) -> ftplib.FTP:
        """Клиент как FileZilla: OPTS UTF8 ON, имена в UTF-8."""
        ftp = ftplib.FTP(encoding='utf-8')
        ftp.connect('127.0.0.1', port, timeout=20)
        ftp.login('zx', 'zx')
        ftp.sendcmd('OPTS UTF8 ON')
        return ftp

    def test_explorer_creates_and_sees_russian_names(self) -> None:
        # Проводник Windows (WinINet) не шлёт OPTS UTF8 ON и пишет и читает имена в кодировке Windows —
        # CP1251. Прежде он видел русские имена «кракозябрами», а создать папку с русским именем на карте
        # Tang не мог (FatFs не принимает не-UTF-8). Теперь: прежнее русское имя он видит по-русски, сам
        # создаёт папку и файл, видит, скачивает; клиент с OPTS UTF8 ON (FileZilla) видит те же имена в UTF-8.
        if not hasattr(ctypes, 'WinDLL') or ctypes.windll.kernel32.GetACP() != 1251:
            self.skipTest('нужна Windows с кодовой страницей 1251 (русская), как у Проводника пользователя')
        local = self.root.parent / f'{self.root.name}_put.txt'
        back = self.root.parent / f'{self.root.name}_get.txt'
        self.extra_files += [local, back]
        local.write_bytes(b'from explorer\r\n')
        tang = self.volume_folder('TANG')
        (tang / 'Документ.txt').write_bytes(b'tang doc')
        (self.root / 'Документ.txt').write_bytes(b'evo doc')
        for pick in (0, 1):
            with self.subTest(volume=pick):
                port = self.restart_volume(pick, ZIFI_HOST_TANG=str(tang))
                net = WinInet('127.0.0.1', port)
                try:
                    self.assertIn('F Документ.txt', net.find('/*'), 'прежнее русское имя — по-русски')
                    self.assertTrue(net.mkdir('/Папка новая'))
                    self.assertTrue(net.put(local, '/Папка новая/Файл с пробелами.txt'))
                    self.assertEqual(net.find('/Папка новая/*'), ['F Файл с пробелами.txt'])
                    self.assertIn('D Папка новая', net.find('/*'))
                    if back.exists():
                        back.unlink()
                    self.assertTrue(net.get('/Папка новая/Файл с пробелами.txt', back))
                    self.assertEqual(back.read_bytes(), b'from explorer\r\n')
                finally:
                    net.close()
                utf = self.utf8_client(port)
                self.assertEqual([n.rsplit('/', 1)[-1] for n in utf.nlst('/Папка новая')],
                                 ['Файл с пробелами.txt'], 'на карте имя — в UTF-8')
                self.assertEqual(utf.rmd('/Папка новая'), '250 Directory removed')
                utf.quit()
                if pick == 0:
                    self.assertFalse((self.root / 'Папка новая').exists())

    def test_cp1251_client_round_trips_every_cp1251_letter(self) -> None:
        # Клиент без OPTS UTF8 ON шлёт байты CP1251: имена из его знаков ложатся на карту Tang (их видит клиент
        # с OPTS UTF8 ON как bytes.decode('cp1251')) и возвращаются ему в NLST, PWD и ответе MKD теми же
        # байтами — сверка таблицы прошивки с Python. Знаки — те, что есть и в CP866: тома платы держат имена
        # в OEM 866 (TangVfs, плагин WC), знаков вроде € и «» там нет — это предел тома, не FTP.
        tang = self.volume_folder('TANG')
        port = self.restart_volume(1, ZIFI_HOST_TANG=str(tang))

        def on_volume(byte: int) -> bool:
            try:
                bytes([byte]).decode('cp1251').encode('cp866')
                return True
            except UnicodeError:
                return False

        letters = bytes(b for b in range(0x80, 0x100) if on_volume(b))
        self.assertGreaterEqual(len(letters), 64 + 10, 'А..я и Ё, Є, Ї, Ў, №, ° и прочие')
        names = [letters[i:i + 32] for i in range(0, len(letters), 32)]
        raw = RawFtp(port)
        try:
            for name in names:
                self.assertEqual(raw.cmd(b'MKD /' + name), b'257 "/' + name + b'" created')
            listed = raw.nlst(b'/')
            for name in names:
                self.assertIn(name, listed)
            self.assertTrue(raw.cmd(b'CWD /' + names[2]).startswith(b'250'))
            self.assertEqual(raw.cmd(b'PWD'), b'257 "/' + names[2] + b'"')
        finally:
            raw.close()
        utf = self.utf8_client(port)
        root = set(utf.nlst('/'))
        for name in names:
            self.assertIn(name.decode('cp1251'), {n.lstrip('/') for n in root})
            self.assertEqual(utf.rmd('/' + name.decode('cp1251')), '250 Directory removed')
        utf.quit()

    def test_name_outside_cp1251_goes_as_utf8_and_comes_back(self) -> None:
        # Знаков нет в CP1251 (√ и ░ — есть в CP866 тома, но не в CP1251) — такому клиенту имя идёт как есть,
        # в UTF-8 («кракозябры» в Проводнике), но он возвращает те же байты, и сервер их узнаёт; сеанс при
        # этом остаётся в CP1251.
        odd = 'Знак √ ░.txt'
        tang = self.volume_folder('TANG')
        (tang / odd).write_bytes(b'snow')
        (tang / 'Ёлка.txt').write_bytes(b'tree')
        port = self.restart_volume(1, ZIFI_HOST_TANG=str(tang))
        raw = RawFtp(port)
        try:
            listed = raw.nlst(b'/')
            self.assertIn(odd.encode('utf-8'), listed)
            self.assertIn('Ёлка.txt'.encode('cp1251'), listed)
            self.assertEqual(raw.transfer(b'RETR /' + odd.encode('utf-8')), b'snow')
            self.assertEqual(raw.transfer(b'RETR /' + 'Ёлка.txt'.encode('cp1251')), b'tree')
            self.assertIn('Ёлка.txt'.encode('cp1251'), raw.nlst(b'/'), 'сеанс остался в CP1251')
        finally:
            raw.close()

    def test_utf8_client_without_opts_is_recognised(self) -> None:
        # Python ftplib и curl шлют имена в UTF-8, не присылая OPTS UTF8 ON. Первое же русское имя в UTF-8
        # (а его можно было бы прислать и в CP1251) переводит сеанс в UTF-8 — и список ему тоже в UTF-8.
        tang = self.volume_folder('TANG')
        port = self.restart_volume(1, ZIFI_HOST_TANG=str(tang))
        ftp = ftplib.FTP(encoding='utf-8')
        ftp.connect('127.0.0.1', port, timeout=20)
        ftp.login('zx', 'zx')
        ftp.storbinary('STOR Русский.txt', io.BytesIO(b'utf'))
        self.assertIn('Русский.txt', ftp.nlst())
        ftp.quit()

    def test_evo_volume_is_the_wc_card_as_before(self) -> None:
        tang = self.volume_folder('TANG')
        ftp, _ = self.start_volume(0, ZIFI_HOST_TANG=str(tang))
        names = {name for name, _ in ftp.mlsd()}
        self.assertIn('GAME.TAP', names)
        self.assertNotIn('TANG.TXT', names)

    def test_tang_volume_serves_the_tang_card(self) -> None:
        tang = self.volume_folder('TANG')
        ftp, text = self.start_volume(1, ZIFI_HOST_TANG=str(tang))
        self.assertIn('том 1', text)
        names = {name for name, _ in ftp.mlsd()}
        self.assertIn('TANG.TXT', names)
        self.assertNotIn('GAME.TAP', names, 'карта Evo не видна')
        got = bytearray()
        ftp.retrbinary('RETR SUB/IN.BIN', got.extend)
        self.assertEqual(bytes(got), bytes(range(256)) * 40)
        data = bytes(range(200)) * 300
        ftp.storbinary('STOR /SUB/UP.BIN', io.BytesIO(data))
        got = bytearray()
        ftp.retrbinary('RETR /SUB/UP.BIN', got.extend)
        self.assertEqual(bytes(got), data, 'запись на карту Tang и чтение обратно')
        self.assertFalse((self.root / 'SUB').exists(), 'на карту Evo ничего не легло')
        ftp.mkd('NEWDIR')
        ftp.storbinary('STOR NEWDIR/X.TXT', io.BytesIO(b'x'))
        # RMD на томе ESP — без плагина: FatFs удаляет сам, байт возможностей не нужен
        self.assertEqual(ftp.rmd('SUB'), '250 Directory removed')
        self.assertEqual(ftp.rmd('NEWDIR'), '250 Directory removed')
        self.assertEqual({name for name, _ in ftp.mlsd()}, {'TANG.TXT'})

    def test_usb_volume_and_old_plugin_rmd(self) -> None:
        usb = self.volume_folder('USB')
        ftp, text = self.start_volume(2, ZIFI_HOST_USB=str(usb), ZIFI_SIM_FTP_CAPS='0')
        self.assertIn('том 2', text)
        self.assertIn('USB.TXT', {name for name, _ in ftp.mlsd()})
        self.assertEqual(ftp.rmd('SUB'), '250 Directory removed', 'флешку удаляет FatFs ESP')

    def test_missing_volume_refuses_to_start(self) -> None:
        tang = self.volume_folder('TANG')
        port = free_port()
        environment = dict(os.environ, ZIFI_HOST_TANG=str(tang), ZIFI_HOST_TANG_ABSENT='1',
                           ZIFI_SIM_FTP_VOLUME='1')
        result = subprocess.run([str(self.exe), str(self.root), str(port), '0'], capture_output=True,
                                env=environment, timeout=30)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b'ftp volume not ready', result.stdout)

    # --- LIST / NLST (0.1.184) ---------------------------------------------------------------------

    def test_list_takes_path_options_mask_and_file(self) -> None:
        self.tree()
        ftp = self.start(env={'ZIFI_SIM_DOT_ENTRIES': '1'})

        def names(command: str) -> list[str]:
            lines: list[str] = []
            ftp.retrlines(command, lines.append)
            return sorted(line.rsplit(' ', 1)[-1] if command.startswith('LIST') else line for line in lines)

        for command in ('LIST /DOCS/', 'LIST DOCS', 'LIST -la /DOCS', 'LIST -a -l DOCS/'):
            with self.subTest(command=command):
                got = names(command)
                self.assertNotIn('.', got)
                self.assertNotIn('..', got)
                self.assertNotIn('GAME.TAP', got, 'не текущий каталог')
                self.assertTrue({'A.TXT', 'SUB', 'MANY', 'EMPTY'} <= set(got), got)
        self.assertEqual(names('NLST /DOCS/*.txt'), ['A.TXT'], 'маска — без учёта регистра')
        self.assertEqual(names('NLST DOCS/SUB/*'), ['B.TXT', 'DEEP'])
        self.assertEqual(names('NLST /DOCS/MANY/F00?.TXT'), [f'F00{i}.TXT' for i in range(10)])
        self.assertEqual(names('LIST GAME.TAP'), ['GAME.TAP'], 'LIST файла — одна строка')
        with self.assertRaises(ftplib.error_perm):
            ftp.retrlines('LIST /NOSUCH', lambda line: None)
        ftp.cwd('/DOCS/SUB')
        self.assertEqual(names('NLST'), ['B.TXT', 'DEEP'], 'и в текущем каталоге — без «.» и «..»')
        facts = {name: data['type'] for name, data in ftp.mlsd()}
        self.assertEqual((facts.get('.'), facts.get('..')), ('cdir', 'pdir'), 'MLSD — как прежде')

    def test_wininet_lists_subfolders_and_deletes_like_explorer(self) -> None:
        if not hasattr(ctypes, 'WinDLL'):
            self.skipTest('WinINet — только Windows')
        self.tree()
        ftp = self.start(env={'ZIFI_SIM_DOT_ENTRIES': '1'}, timeout=60)
        port = ftp.sock.getpeername()[1]
        ftp.quit()
        self.ftp = None
        net = WinInet('127.0.0.1', port)
        try:
            # FtpFindFirstFile по подпапке — её содержимое, без «.» и «..» (прежде — список корня)
            self.assertEqual(sorted(net.find('/DOCS/SUB/*')), ['D DEEP', 'F B.TXT'])
            self.assertEqual(sorted(net.find('/DOCS/*'))[:2], ['D EMPTY', 'D MANY'])
            # Удаление папки, как в Проводнике: обход на стороне клиента, затем RMD пустых каталогов
            net.delete_tree('/DOCS/SUB')
            self.assertFalse((self.root / 'DOCS' / 'SUB').exists())
            # Непустая папка одной RMD (FtpRemoveDirectory) — обход делает сервер
            self.assertTrue(net.remove_directory('/DOCS'))
            self.assertFalse((self.root / 'DOCS').exists())
            self.assertTrue((self.root / 'GAME.TAP').exists())
        finally:
            net.close()

    # --- RMD -------------------------------------------------------------------------------------

    def tree(self) -> None:
        """DOCS: файл, вложенные каталоги, пустой подкаталог и MANY — имён больше, чем в проход."""
        docs = self.root / 'DOCS'
        (docs / 'A.TXT').write_bytes(b'a')
        (docs / 'SUB' / 'DEEP').mkdir(parents=True)
        (docs / 'SUB' / 'B.TXT').write_bytes(b'b')
        (docs / 'SUB' / 'DEEP' / 'C.TXT').write_bytes(b'c')
        (docs / 'EMPTY').mkdir()
        many = docs / 'MANY'
        many.mkdir()
        # 450 имён по 10 байт в буфере прохода (4 КБ) — два прохода по одному каталогу.
        for index in range(450):
            (many / f'F{index:03d}.TXT').write_bytes(b'x')

    def test_rmd_removes_directory_with_contents(self) -> None:
        self.tree()
        # Весь обход дерева — одна команда: ответ приходит после ~460 удалений через канал Z80.
        ftp = self.start(env={'ZIFI_SIM_DOT_ENTRIES': '1'}, timeout=60)
        self.assertEqual(ftp.rmd('DOCS'), '250 Directory removed')
        self.assertFalse((self.root / 'DOCS').exists(), 'каталог удалён целиком')
        for name in ('GAME.TAP', 'OLD.TXT', 'RECENT.TXT'):
            self.assertTrue((self.root / name).exists(), f'{name} рядом не тронут')
        self.assertNotIn('DOCS', {name for name, _ in ftp.mlsd()})

    def test_rmd_of_empty_directory_and_xrmd(self) -> None:
        # Так удаляет FileZilla: сначала DELE каждого файла, затем RMD уже пустых каталогов.
        ftp = self.start(env={'ZIFI_SIM_DOT_ENTRIES': '1'})
        ftp.mkd('NEW')
        self.assertTrue((self.root / 'NEW').is_dir())
        self.assertEqual(ftp.rmd('NEW'), '250 Directory removed')
        self.assertFalse((self.root / 'NEW').exists())
        ftp.mkd('NEW2')
        self.assertEqual(ftp.sendcmd('XRMD NEW2'), '250 Directory removed')
        self.assertFalse((self.root / 'NEW2').exists())

    def test_rmd_relative_to_current_directory(self) -> None:
        self.tree()
        ftp = self.start()
        ftp.cwd('DOCS')
        self.assertEqual(ftp.rmd('SUB'), '250 Directory removed')
        self.assertFalse((self.root / 'DOCS' / 'SUB').exists())
        self.assertEqual((self.root / 'DOCS' / 'A.TXT').read_bytes(), b'a')

    def test_rmd_refuses_file_root_and_missing_name(self) -> None:
        ftp = self.start()
        for name in ('GAME.TAP', '/', 'NOSUCH'):
            with self.subTest(name=name), self.assertRaises(ftplib.error_perm):
                ftp.rmd(name)
        self.assertEqual((self.root / 'GAME.TAP').read_bytes(), b'x' * 1234)
        self.assertTrue((self.root / 'DOCS').is_dir())

    def test_rmd_with_old_plugin_deletes_nothing(self) -> None:
        self.tree()
        ftp = self.start(env={'ZIFI_SIM_FTP_CAPS': 'none'})
        with self.assertRaises(ftplib.error_perm) as caught:
            ftp.rmd('DOCS')
        self.assertIn('VDAC4FTP.WMF 0.18', str(caught.exception))
        self.assertEqual((self.root / 'DOCS' / 'A.TXT').read_bytes(), b'a')
        self.assertTrue((self.root / 'DOCS' / 'SUB' / 'DEEP' / 'C.TXT').exists())
        self.assertEqual(len(list((self.root / 'DOCS' / 'MANY').iterdir())), 450)

    def test_rmd_stops_at_first_refused_delete(self) -> None:
        self.tree()
        ftp = self.start(env={'ZIFI_SIM_FAIL_DELETE': 'B.TXT'}, timeout=60)
        with self.assertRaises(ftplib.error_perm) as caught:
            ftp.rmd('DOCS')
        self.assertIn('B.TXT', str(caught.exception))
        self.assertTrue((self.root / 'DOCS' / 'SUB' / 'B.TXT').exists(), 'отказавший файл на месте')
        self.assertTrue((self.root / 'DOCS').is_dir(), 'непустой каталог не удалён')


class _FileTime(ctypes.Structure):
    _fields_ = [('lo', ctypes.c_uint32), ('hi', ctypes.c_uint32)]


class _FindData(ctypes.Structure):
    """WIN32_FIND_DATAW."""
    _fields_ = [('attrs', ctypes.c_uint32), ('c', _FileTime), ('a', _FileTime), ('m', _FileTime),
                ('sh', ctypes.c_uint32), ('sl', ctypes.c_uint32), ('r0', ctypes.c_uint32), ('r1', ctypes.c_uint32),
                ('name', ctypes.c_wchar * 260), ('alt', ctypes.c_wchar * 14)]


class WinInet:
    """FTP-клиент WinINet — тот же, что у Проводника Windows (пассивный режим)."""

    def __init__(self, host: str, port: int) -> None:
        from ctypes import wintypes
        lib = ctypes.WinDLL('wininet', use_last_error=True)
        lib.InternetOpenW.restype = ctypes.c_void_p
        lib.InternetOpenW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR,
                                      wintypes.DWORD]
        lib.InternetConnectW.restype = ctypes.c_void_p
        lib.InternetConnectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR, ctypes.c_ushort, wintypes.LPCWSTR,
                                         wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_size_t]
        lib.FtpFindFirstFileW.restype = ctypes.c_void_p
        lib.FtpFindFirstFileW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR, ctypes.POINTER(_FindData),
                                          wintypes.DWORD, ctypes.c_size_t]
        lib.InternetFindNextFileW.argtypes = [ctypes.c_void_p, ctypes.POINTER(_FindData)]
        lib.InternetCloseHandle.argtypes = [ctypes.c_void_p]
        lib.FtpRemoveDirectoryW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
        lib.FtpDeleteFileW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
        lib.FtpCreateDirectoryW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
        lib.FtpPutFileW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
                                    ctypes.c_size_t]
        lib.FtpGetFileW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.BOOL,
                                    wintypes.DWORD, wintypes.DWORD, ctypes.c_size_t]
        self.lib = lib
        self.session = lib.InternetOpenW('zifi-test', 1, None, None, 0)
        self.conn = lib.InternetConnectW(self.session, host, port, 'zx', 'zx', 1, 0x08000000, 0)
        assert self.conn, ctypes.get_last_error()

    def find(self, pattern: str) -> list[str]:
        data = _FindData()
        handle = self.lib.FtpFindFirstFileW(self.conn, pattern, ctypes.byref(data), 0x80000000, 0)
        out: list[str] = []
        if handle:
            while True:
                out.append(('D ' if data.attrs & 0x10 else 'F ') + data.name)
                if not self.lib.InternetFindNextFileW(handle, ctypes.byref(data)):
                    break
            self.lib.InternetCloseHandle(handle)
        return out

    def delete_tree(self, path: str) -> None:
        for item in self.find(path + '/*'):
            kind, name = item[:1], item[2:]
            assert name not in ('.', '..'), 'WinINet не должен видеть «.» и «..»'
            if kind == 'D':
                self.delete_tree(path + '/' + name)
            else:
                assert self.lib.FtpDeleteFileW(self.conn, path + '/' + name), (path, name)
        assert self.lib.FtpRemoveDirectoryW(self.conn, path), path

    def remove_directory(self, path: str) -> bool:
        return bool(self.lib.FtpRemoveDirectoryW(self.conn, path))

    def mkdir(self, path: str) -> bool:
        return bool(self.lib.FtpCreateDirectoryW(self.conn, path))

    def put(self, local: pathlib.Path, path: str) -> bool:
        return bool(self.lib.FtpPutFileW(self.conn, str(local), path, 2, 0))          # двоичный

    def get(self, path: str, local: pathlib.Path) -> bool:
        return bool(self.lib.FtpGetFileW(self.conn, path, str(local), False, 0, 2, 0))

    def close(self) -> None:
        self.lib.InternetCloseHandle(self.conn)
        self.lib.InternetCloseHandle(self.session)


class RawFtp:
    """Клиент FTP «байтами»: команды и имена — как есть, без кодировки (так пишет клиент в CP1251)."""

    def __init__(self, port: int) -> None:
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=20)
        self.file = self.sock.makefile('rb')
        self.reply()
        assert self.cmd(b'USER zx').startswith(b'331')
        assert self.cmd(b'PASS zx').startswith(b'230')

    def reply(self) -> bytes:
        line = self.file.readline()
        text = line
        if line[3:4] == b'-':                       # многострочный ответ: до «код пробел»
            while not (line[:3] == text[:3] and line[3:4] == b' '):
                line = self.file.readline()
                text += line
        return text.rstrip(b'\r\n')

    def cmd(self, line: bytes) -> bytes:
        self.sock.sendall(line + b'\r\n')
        return self.reply()

    def transfer(self, line: bytes, upload: bytes | None = None) -> bytes:
        reply = self.cmd(b'PASV')
        numbers = reply[reply.index(b'(') + 1:reply.index(b')')].split(b',')
        data = socket.create_connection(('127.0.0.1', int(numbers[4]) * 256 + int(numbers[5])), timeout=20)
        start = self.cmd(line)
        assert start.startswith(b'150'), start
        got = bytearray()
        if upload is not None:
            data.sendall(upload)
        else:
            while chunk := data.recv(65536):
                got += chunk
        data.close()
        end = self.reply()
        assert end.startswith(b'226'), end
        return bytes(got)

    def nlst(self, path: bytes = b'') -> list[bytes]:
        return [name for name in self.transfer(b'NLST ' + path if path else b'NLST').split(b'\r\n') if name]

    def close(self) -> None:
        self.cmd(b'QUIT')
        self.sock.close()


if __name__ == '__main__':
    unittest.main()
