"""Перекодировка modules/sdk/include/zm_charset.h (прошивка включает её через include/zifi/charset.h).

Стенд tests/charset_host.cpp собирается MSVC и отвечает на команды; ответы сверяются с кодеками Python:
- таблицы CP866 и CP1251 — все 256 байтов в обе стороны (байт → знак → тот же байт);
- разбор UTF-8: верные знаки 1..4 байта, «длинные» записи, суррогаты, обрывы, байты продолжения;
- сборка UTF-8 — против str.encode, отказ для суррогатов и кодов больше U+10FFFF;
- строки целиком: перевод, «помещается ли», нехватка места (целыми знаками, с нулём);
- буквы кириллицы.
Ещё tests/charset_host_c.c собирается как C — заголовок годится модулям ESP на C.
Без Visual Studio Build Tools тесты пропускаются.
"""
import pathlib
import subprocess
import unittest

from test_weather_parse import build_exe, find_vcvars, short

ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD = ROOT / '.test-build' / 'charset'
PAGES = {866: 'cp866', 1251: 'cp1251'}


def build_c() -> pathlib.Path:
    """charset_host_c.c компилятором C (MSVC в режиме C11)."""
    vcvars = find_vcvars()
    BUILD.mkdir(parents=True, exist_ok=True)
    script = BUILD / 'build_c.bat'
    script.write_text('\r\n'.join([
        '@echo off', f'call "{short(vcvars)}" >nul 2>nul || exit /b 1',
        f'cl /nologo /TC /std:c11 /W4 /WX /O2 /I "{short(ROOT / "modules" / "sdk" / "include")}" '
        f'"{short(ROOT / "tests" / "charset_host_c.c")}" /Fe:charset_c.exe || exit /b 1']) + '\r\n', encoding='ascii')
    result = subprocess.run(['cmd.exe', '/c', short(script)], capture_output=True, cwd=short(BUILD))
    if result.returncode != 0:
        raise AssertionError('сборка как C не удалась:\n' + result.stdout.decode('cp866', 'replace'))
    return BUILD / 'charset_c.exe'


class CharsetTest(unittest.TestCase):
    exe: pathlib.Path

    @classmethod
    def setUpClass(cls) -> None:
        if find_vcvars() is None:
            raise unittest.SkipTest('нет MSVC (vcvars64.bat)')
        exe = build_exe(BUILD, 'charset_host.exe', [ROOT / 'include'],
                        [(ROOT / 'tests' / 'charset_host.cpp', 'host.obj')])
        assert exe is not None
        cls.exe = exe

    def ask(self, commands: list[str]) -> list[str]:
        result = subprocess.run([str(self.exe)], input='\n'.join(commands) + '\n', capture_output=True, text=True,
                                timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = result.stdout.splitlines()
        self.assertEqual(len(lines), len(commands))
        return lines

    def test_tables_match_python_codecs_both_ways(self) -> None:
        for number, codec in PAGES.items():
            with self.subTest(page=number):
                answers = self.ask([f'T {number} {b:X}' for b in range(256)])
                for b, answer in enumerate(answers):
                    try:
                        expected = ord(bytes([b]).decode(codec))
                    except UnicodeDecodeError:
                        expected = 0
                    self.assertEqual(int(answer, 16), expected, f'{codec} байт {b:02X}')
                codes = [ord(bytes([b]).decode(codec)) for b in range(256) if self._decodes(b, codec)]
                back = self.ask([f'R {number} {code:X}' for code in codes])
                for code, answer in zip(codes, back):
                    self.assertEqual(int(answer), chr(code).encode(codec)[0], f'{codec} знак U+{code:04X}')
                # знаков, которых в странице нет: €, «, иероглиф, U+0000 вне ASCII не бывает
                for missing in ('€', '«', '中', '☃'):
                    if not self._encodes(missing, codec):
                        self.assertEqual(self.ask([f'R {number} {ord(missing):X}'])[0], '-1', f'{codec} {missing}')

    @staticmethod
    def _decodes(byte: int, codec: str) -> bool:
        try:
            bytes([byte]).decode(codec)
            return True
        except UnicodeDecodeError:
            return False

    @staticmethod
    def _encodes(char: str, codec: str) -> bool:
        try:
            char.encode(codec)
            return True
        except UnicodeEncodeError:
            return False

    def test_utf8_decode_accepts_valid_and_rejects_the_rest(self) -> None:
        good = ['A', 'Я', 'ё', '€', '中', '😀', '߿', 'ࠀ', '￿', '\U0010ffff']
        answers = self.ask(['D ' + c.encode('utf-8').hex().upper() for c in good])
        for char, answer in zip(good, answers):
            self.assertEqual(answer, f'{len(char.encode("utf-8"))} {ord(char):X}', char)
        bad = ['80',            # байт продолжения без начала
               'C0AF', 'E080AF', 'F08080AF',   # «длинные» записи «/»
               'EDA080',        # суррогат U+D800
               'F4908080',      # больше U+10FFFF
               'D0', 'E282', 'F09F98',         # обрыв
               'D041',          # за началом — не продолжение
               'FF', 'F8888080']
        for hex_bytes, answer in zip(bad, self.ask(['D ' + h for h in bad])):
            self.assertEqual(answer, '0 0', hex_bytes)

    def test_utf8_encode_matches_python(self) -> None:
        codes = [0x41, 0x7F, 0x80, 0x410, 0x7FF, 0x800, 0x20AC, 0xFFFF, 0x10000, 0x1F600, 0x10FFFF]
        for code, answer in zip(codes, self.ask([f'E {c:X}' for c in codes])):
            self.assertEqual(answer, chr(code).encode('utf-8').hex().upper(), hex(code))
        for code, answer in zip([0xD800, 0xDFFF, 0x110000], self.ask(['E D800', 'E DFFF', 'E 110000'])):
            self.assertEqual(answer, '-', hex(code))

    def test_valid_and_fits(self) -> None:
        cases = [('Привет, мир', True, True, True), ('Ёлка №5', True, True, True), ('Є Ї Ў', True, True, True),
                 ('І і Ґ', True, False, True), ('€ «»', True, False, True), ('√ ░', True, True, False),
                 ('café', True, False, False), ('plain', True, True, True)]
        commands = []
        for text, _, _, _ in cases:
            h = text.encode('utf-8').hex().upper()
            commands += [f'V {h}', f'F 866 {h}', f'F 1251 {h}']
        answers = self.ask(commands)
        for index, (text, valid, fits866, fits1251) in enumerate(cases):
            self.assertEqual(answers[3 * index:3 * index + 3], [str(int(valid)), str(int(fits866)), str(int(fits1251))],
                             text)
        self.assertEqual(self.ask(['V ' + 'Привет'.encode('cp1251').hex().upper()]), ['0'], 'CP1251 — не UTF-8')

    def test_strings_both_ways_and_short_buffers(self) -> None:
        text = 'Ёжик в тумане №1 — «да»'
        for number, codec in PAGES.items():
            with self.subTest(page=number):
                plain = text.encode(codec, errors='replace')
                ok, out = self.ask([f'C {number} 200 {plain.hex().upper()}'])[0].split()
                self.assertEqual(ok, '1')
                self.assertEqual(bytes.fromhex(out).decode('utf-8'), plain.decode(codec))
                # обратно: всё, что в странице есть
                ok, out = self.ask([f'U {number} 200 {plain.decode(codec).encode("utf-8").hex().upper()}'])[0].split()
                self.assertEqual((ok, bytes.fromhex(out)), ('1', plain))
                # места мало: целыми знаками, с нулём, итог 0
                ok, out = self.ask([f'C {number} 6 {"Ёжик".encode(codec).hex().upper()}'])[0].split()
                self.assertEqual((ok, bytes.fromhex(out).decode('utf-8')), ('0', 'Ёж'))
        # знака в странице нет — отказ
        self.assertEqual(self.ask(['U 866 100 ' + '€'.encode('utf-8').hex().upper()])[0].split()[0], '0')
        # байт 0x98 в CP1251 — «?»
        self.assertEqual(self.ask(['C 1251 10 41984142'])[0], '1 413F4142')

    def test_cyrillic_letters(self) -> None:
        letters = 'АЯаяЁёЄєІіЇїҐґЎў'
        others = '№°√░Aa1 Ђ'
        answers = self.ask([f'L {ord(c):X}' for c in letters + others])
        self.assertEqual(answers, ['1'] * len(letters) + ['0'] * len(others))

    def test_header_compiles_as_c(self) -> None:
        exe = build_c()
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        self.assertEqual((result.returncode, result.stdout.strip()), (0, 'ok'))


if __name__ == '__main__':
    unittest.main()
