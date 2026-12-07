"""Память тома VDAC4 VFS «USB Flash» — в PSRAM (0.1.191, 07.12.2026).

Пользователь: «после копирования файла на USB OTG ESP32 перестаёт работать плеер до пересброса
ESP32» (на экране — «ERROR: ESP failed on PLAYER.ELF»), и: «Наша боль — это память».

Причина. Стеку задачи декодера PLAYER нужен один цельный кусок внутренней памяти в 12 КБ
(player.c, DECODE_STACK). Том при записи файла заводил таблицы в std::vector, а malloc прошивки куски
до 4 КБ отдаёт из внутренней памяти (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096): таблицы владельцев
кластеров (по 3 КБ), таблицы накладки, дерево тома — всё это ложилось во внутреннюю память посреди
копирования и оставалось там. Туда же ложились очередь и семафор задачи usb-write.

Правка:
- include/zifi/psram_table.hpp — PsramTable: std::vector, который память всегда берёт в PSRAM;
- таблицы тома (vdisk.hpp) — PsramTable; сброс тома память отдаёт (прежде clear() её оставлял);
- состояние службы (vdisk_service.cpp) — в PSRAM явно;
- задача usb-write: очередь и семафор — в PSRAM, а когда запись кончилась — задача, кольцо, очередь
  и семафор отдаются (Source::rest, UsbSource::stopWriter).

Стенд tests/vdisk_psram_host.cpp (MSVC) собирает том «как на ESP» и считает память: после записи
файла в обычной куче не остаётся ничего, после сброса тома отдана и PSRAM. Без Visual Studio Build
Tools стенд пропускается.
"""
import pathlib
import subprocess
import unittest

from test_weather_parse import ROOT, build_exe
from test_wifi_power_save import function_body

BUILD = ROOT / '.test-build' / 'vdisk_psram'


def read(*parts: str) -> str:
    return ROOT.joinpath(*parts).read_text(encoding='utf-8')


class VdiskPsramHostTest(unittest.TestCase):
    def test_volume_keeps_nothing_in_the_ordinary_heap(self) -> None:
        tests = ROOT / 'tests'
        # Заглушка esp_heap_caps.h стоит раньше include: том получает счётчики вместо кучи ESP-IDF.
        exe = build_exe(BUILD, 'vdisk_psram_host.exe', [tests / 'stubs_vdisk_psram', ROOT / 'include'],
                        [(tests / 'vdisk_psram_unit_a.cpp', 'vdisk.obj'),
                         (tests / 'vdisk_psram_unit_b.cpp', 'vdisk_rw.obj'),
                         (tests / 'vdisk_psram_host.cpp', 'host.obj')])
        if exe is None:
            raise unittest.SkipTest('нет MSVC (vcvars64.bat): host-тест пропущен')
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(result.stdout.startswith('PASS '), result.stdout)


class VdiskTablesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.header = read('include', 'zifi', 'vdisk.hpp')
        cls.table = read('include', 'zifi', 'psram_table.hpp')
        cls.volume = read('src', 'vdisk.cpp')
        cls.writes = read('src', 'vdisk_rw.cpp')

    def test_allocator_asks_psram_first(self) -> None:
        alloc = function_body(self.table, 'inline void* psramAlloc(')
        self.assertIn('heap_caps_malloc_prefer(bytes, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, '
                      'MALLOC_CAP_DEFAULT)', alloc)
        self.assertIn('using PsramTable = std::vector<T, PsramAllocator<T>>;', self.table)

    def test_volume_tables_are_psram_tables(self) -> None:
        for line in ('PsramTable<uint32_t> keys_;', 'PsramTable<uint32_t> index_;',
                     'PsramTable<PsramTable<uint8_t>> pages_;', 'PsramTable<uint32_t> freeList_;',
                     'PsramTable<Slot> slots_;', 'PsramTable<Node> nodes_;',
                     'PsramTable<Extent> extents_;', 'PsramTable<char> names_;',
                     'PsramTable<uint8_t> data;'):
            with self.subTest(line=line):
                self.assertIn(line, self.header)
        # Единственный обычный вектор тома — список источников: его заводят один раз при запуске.
        members = [line.strip() for line in self.header.splitlines()
                   if line.strip().startswith('std::vector<') and line.strip().split('//')[0].rstrip().endswith('_;')]
        self.assertEqual(len(members), 1, members)
        self.assertTrue(members[0].startswith('std::vector<Source*> sources_;'), members)

    def test_reset_returns_the_memory(self) -> None:
        reset = function_body(self.volume, 'void Volume::reset()')
        for call in ('releaseTable(w.data)', 'releaseTable(nodes_)', 'releaseTable(extents_)',
                     'releaseTable(names_)', 'overlay_.clear()', 'owners_.clear()', 'firsts_.clear()',
                     'sources_[0]->rest()'):
            with self.subTest(call=call):
                self.assertIn(call, reset)
        store = function_body(self.writes, 'void Volume::SectorStore::clear()')
        for name in ('keys_', 'index_', 'pages_', 'freeList_'):
            self.assertIn(f'releaseTable({name})', store)
        self.assertIn('releaseTable(slots_)', function_body(self.writes, 'void Volume::OwnerMap::clear()'))

    def test_flush_lets_the_source_rest(self) -> None:
        flush = function_body(self.writes, 'void Volume::flush()')
        self.assertLess(flush.index('sources_[0]->flush()'), flush.index('sources_[0]->rest()'))
        # между файлами одной копии источник не «отдыхает»: finishDirty его rest() не зовёт
        self.assertNotIn('rest()', function_body(self.writes, 'void Volume::finishDirty()'))


class VdiskServiceStateTest(unittest.TestCase):
    def test_state_is_placed_in_psram(self) -> None:
        service = read('src', 'vdisk_service.cpp')
        make = function_body(service, 'State* makeState()')
        self.assertIn('psramAlloc(sizeof(State))', make)
        self.assertIn('new (memory) State()', make)
        self.assertIn('static State* s = makeState();', function_body(service, 'State& state()'))
        self.assertNotIn('new State()', service.replace('new (memory) State()', '').split('State* makeState()')[1]
                         .split('}  // namespace')[0])


class UsbWriterMemoryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.sources = read('src', 'vdisk_sources.cpp')
        cls.header = read('include', 'zifi', 'vdisk_sources.hpp')

    def test_queue_and_semaphore_in_psram(self) -> None:
        start = function_body(self.sources, 'bool UsbSource::startWriter()')
        self.assertIn('xSemaphoreCreateCountingWithCaps(kSlots, kSlots, kPsram)', start)
        self.assertIn('xQueueCreateWithCaps(kSlots, sizeof(size_t), kPsram)', start)
        self.assertIn('kPsram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT', start)
        self.assertNotIn('xSemaphoreCreateCounting(', start)
        self.assertNotIn('xQueueCreate(', start)
        self.assertIn('writer_ = writer;', start)

    def test_writer_parks_on_the_stop_word(self) -> None:
        task = function_body(self.sources, 'void UsbSource::writerTask(')
        self.assertIn('if (slot >= kSlots) {', task)
        self.assertIn('vTaskSuspend(nullptr);', task)
        # стек в PSRAM: сама себя задача не удаляет
        self.assertNotIn('vTaskDelete(', task)
        self.assertNotIn('vTaskDeleteWithCaps(', task)

    def test_stop_returns_everything(self) -> None:
        stop = function_body(self.sources, 'void UsbSource::stopWriter()')
        self.assertIn('uxSemaphoreGetCount(free) != kSlots', stop, 'у занятой задачи память не отнимают')
        for call in ('vTaskDeleteWithCaps(writer)', 'vQueueDeleteWithCaps(ready)',
                     'vSemaphoreDeleteWithCaps(free)', 'heap_caps_free(ring_)'):
            with self.subTest(call=call):
                self.assertIn(call, stop)
        self.assertLess(stop.index('eTaskGetState(writer) == eSuspended'), stop.index('vTaskDeleteWithCaps(writer)'))
        self.assertIn('writerTried_ = false;', stop, 'следующая запись заводит задачу снова')

    def test_rest_closes_then_stops(self) -> None:
        rest = function_body(self.sources, 'void UsbSource::rest()')
        self.assertIn('Hold hold(lock_)', rest)
        self.assertLess(rest.index('closeOpen()'), rest.index('stopWriter()'))
        self.assertIn('void rest() override;', self.header)
        self.assertIn('virtual void rest() {}', read('include', 'zifi', 'vdisk.hpp'))


if __name__ == '__main__':
    unittest.main()
