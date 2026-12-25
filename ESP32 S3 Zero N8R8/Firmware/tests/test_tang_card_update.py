"""Онлайн-обновление на карту Tang на ПК (0.1.198): карта, занятая записью секундами, и сбой питания.

tests/tang_card_fat_host.cpp — FatFs прошивки (components/fatfs) поверх драйвера src/sd_bridge_card.cpp и
модели карты; tests/file_swap_host.cpp — замена файла без потери прежнего (include/zifi/file_swap.hpp).
Обе записи файлов на карту (tangSdWrite обновления и SDPUT порта 8268) обязаны ею пользоваться.
Собирается MSVC; без Visual Studio Build Tools тесты со сборкой пропускаются.
"""
import subprocess
import tempfile
import unittest

from test_weather_parse import ROOT, build_exe

BUILD = ROOT / '.test-build'
FATFS = ROOT / 'components' / 'fatfs' / 'src'
STUBS = ROOT / 'tools' / 'host_smb' / 'fatfs_host'


class TangCardUpdateTest(unittest.TestCase):
    def run_exe(self, exe, *arguments):
        if exe is None:
            raise unittest.SkipTest('нет Visual Studio Build Tools')
        result = subprocess.run([str(exe), *arguments], capture_output=True, timeout=120)
        out = result.stdout.decode('utf-8', 'replace')
        print(out)
        self.assertEqual(result.returncode, 0, out)
        self.assertIn('ТЕСТ ПРОЙДЕН', out)

    def test_update_survives_a_slow_card(self):
        self.run_exe(build_exe(
            BUILD / 'tang_card_fat', 'tang_card_fat_host.exe',
            [STUBS / 'c', STUBS, FATFS, ROOT / 'include'],
            [(FATFS / 'ff.c', 'ff.obj'), (FATFS / 'ffunicode.c', 'ffunicode.obj'),
             (ROOT / 'src' / 'sd_bridge_card.cpp', 'card.obj'),
             (ROOT / 'tests' / 'tang_card_fat_host.cpp', 'host.obj')]))

    def test_file_swap(self):
        exe = build_exe(BUILD / 'file_swap', 'file_swap_host.exe', [ROOT / 'include'],
                        [(ROOT / 'tests' / 'file_swap_host.cpp', 'host.obj')])
        with tempfile.TemporaryDirectory(dir=BUILD) as folder:
            self.run_exe(exe, folder)

    def test_both_writers_keep_the_previous_file(self):
        for name in ('vdac4_board_esp.cpp', 'tang_update.cpp'):
            text = (ROOT / 'src' / name).read_text(encoding='utf-8')
            self.assertIn('file_swap::put(temp, full)', text, name)
            self.assertIn('file_swap::recover(full);', text, name)
            self.assertIn('file_swap::finish(full, ', text, name)
            self.assertNotIn('remove(full)', text, name)


if __name__ == '__main__':
    unittest.main()
