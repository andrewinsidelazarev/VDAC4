"""Свой кэш приложения на флешке USB (0.1.193, ABI приложений 1.23, 13.12.2026).

Пользователь (браузер TSafari): «Нужно научить браузер Сохранять кэш на USB OTG флешку ESP32, если она
есть. В папку /SYSTEM/CACHE/. Если флешки нет, работать как раньше». Общий механизм для любого
приложения: функции zm_core_t cache_ready / cache_open / cache_read / cache_write / cache_close /
cache_remove / cache_list в папке /SYSTEM/CACHE/<ПРИЛОЖЕНИЕ>/ (имя его ELF без «.ELF»).
- запись — во временный «имя.$$$», cache_close(keep) ставит его на место (целиком или никак);
- список папки на плате читает сам FatFs по букве диска флешки (имя, длина, время за один проход);
- вынули и вставили флешку — дескрипторы закрыты; при выгрузке приложения — тоже.
Проверяется исходный текст прошивки; сам класс AppCacheFiles — на ПК (test_app_cache_files_host.py).
"""
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

from test_weather_parse import ROOT, build_exe
from test_wifi_power_save import function_body


def read(*parts: str) -> str:
    return (ROOT.joinpath(*parts)).read_text(encoding="utf-8").replace("\r\n", "\n")


BUILD = ROOT / '.test-build' / 'app_cache_files_host'
SCENARIOS = [
    'write_then_read', 'aborted_write_keeps_old', 'interleaved_write_and_read', 'list_reports_files',
    'bad_names_are_refused', 'handles_run_out', 'volume_change_closes_handles', 'close_all_drops_writes',
]


class AppCacheFilesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.sdk = read("modules", "sdk", "include", "zm_app.h")
        cls.modules = read("src", "apps", "module_app.cpp")
        cls.drive = read("src", "usb_drive.cpp")
        cls.files = read("src", "app_cache_files.cpp")

    def test_abi_fields_after_minor_22(self) -> None:
        self.assertRegex(self.sdk, r'#define ZM_APP_ABI_MINOR (2[3-9]|[3-9]\d)\b')
        self.assertIn('#define ZM_CACHE_READ  0', self.sdk)
        self.assertIn('#define ZM_CACHE_WRITE 1', self.sdk)
        core = self.sdk[self.sdk.index('struct zm_core {'):]
        core = core[:core.index('\n};')]
        order = ['int (*link_burst_wait)(void);', 'int (*cache_ready)(void);',
                 'int (*cache_open)(const char* name, int mode, void** file, uint32_t* size);',
                 'int (*cache_read)(void* file, uint32_t offset, void* data, uint32_t count, uint32_t* got);',
                 'int (*cache_write)(void* file, const void* data, uint32_t count);',
                 'int (*cache_close)(void* file, int keep);', 'int (*cache_remove)(const char* name);',
                 'int (*cache_list)(const char* dir,']
        places = [core.index(field) for field in order]
        self.assertEqual(places, sorted(places), 'новые поля — в конце таблицы, по порядку')

    def test_core_table_filled(self) -> None:
        for name in ('ready', 'open', 'read', 'write', 'close', 'remove', 'list'):
            self.assertIn(f'core_.cache_{name} = coreCache{name.capitalize()};', self.modules)

    def test_folder_is_app_name_under_system_cache(self) -> None:
        self.assertIn('new (place) zifi::AppCacheFiles(zifi::UsbDrive::kAppDataRoot)', self.modules)
        body = function_body(self.modules, 'int ModuleApp::coreCacheOpen(')
        self.assertIn('cacheAppName(instance_ != nullptr ? instance_->appName_ : "", app, sizeof(app));', body)
        self.assertIn('cacheVolume();', body)

    def test_volume_and_fat_drive(self) -> None:
        volume = self.modules[self.modules.index('static bool cacheVolume()'):]
        volume = volume[:volume.index('\n}\n')]
        self.assertIn('drive.fatDrive(letter, sizeof(letter))', volume)
        self.assertIn('appCache().setVolume(ready ? drive.generation() : 0);', volume)
        fat = function_body(self.drive, 'bool UsbDrive::fatDrive(char* out, size_t size) const')
        self.assertIn('ff_diskio_get_pdrv_disk(&device->disk)', fat)
        self.assertIn("'0' + pdrv", fat)

    def test_list_reads_fatfs_directly(self) -> None:
        listing = function_body(self.files, 'int AppCacheFiles::list(')
        self.assertIn('f_opendir(&folder, path)', listing)
        self.assertIn('f_readdir(&folder, &info) == FR_OK', listing)
        self.assertIn('static_cast<uint32_t>(info.fdate) << 16 | info.ftime', listing)

    def test_one_directory_pass_per_open_and_remove(self) -> None:
        # 0.1.193: FatFs ищет запись файла с начала папки — stat перед fopen или remove был бы вторым
        # проходом папки на тысячи файлов
        opened = function_body(self.files, 'int AppCacheFiles::open(')
        self.assertNotIn('stat(', opened)
        self.assertIn('fseek(file_, 0, SEEK_END) == 0 ? ftell(file_) : -1', opened)
        removed = function_body(self.files, 'int AppCacheFiles::remove(')
        self.assertNotIn('stat(', removed)
        self.assertIn('errno == ENOENT ? kNotFound : kError', removed)

    def test_unload_closes_handles(self) -> None:
        self.assertIn('appCache().closeAll();', self.modules)
        self.assertLess(self.modules.index('appData().closeAll();'), self.modules.index('appCache().closeAll();'))

    def test_object_in_psram(self) -> None:
        cache = self.modules[self.modules.index('zifi::AppCacheFiles& appCache() {'):]
        cache = cache[:cache.index('\n}\n')]
        self.assertIn('MALLOC_CAP_SPIRAM', cache)

    def test_chunks_fit_the_driver_buffer(self) -> None:
        header = read("include", "zifi", "app_cache_files.hpp")
        self.assertRegex(header, r'static constexpr uint32_t kChunkBytes = 4096;')
        drive = read("include", "zifi", "usb_drive.hpp")
        self.assertIn('static constexpr uint32_t kTransferBytes = 4096;', drive)

    def test_host(self) -> None:
        exe = build_exe(BUILD, 'app_cache_files_host.exe', [ROOT / 'include'],
                        [(ROOT / 'src' / 'app_cache_files.cpp', 'files.obj'),
                         (ROOT / 'tests' / 'app_cache_files_host.cpp', 'host.obj')])
        if exe is None:
            self.skipTest('нет MSVC (vcvars64.bat): стенд кэша приложений пропущен')
        folder = pathlib.Path(tempfile.mkdtemp(prefix='zifi_appcache_'))
        root = folder / 'SYSTEM' / 'CACHE'
        root.mkdir(parents=True)
        try:
            result = subprocess.run([str(exe), str(root)], capture_output=True, text=True, timeout=60)
        finally:
            shutil.rmtree(folder, ignore_errors=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.split(), [word for name in SCENARIOS for word in ('ok', name)])


if __name__ == '__main__':
    unittest.main()
