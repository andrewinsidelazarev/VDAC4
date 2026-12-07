// Стенд на ПК: память тома VDAC4 VFS «USB Flash» (0.1.191, 07.12.2026). Запуск — test_vdisk_psram.py.
//
// Что случилось на плате. После копирования файла на флешку из WC плеер не запускался: «ESP failed
// on PLAYER.ELF», до перезапуска ESP. Том при записи заводил таблицы в std::vector, а прошивка куски
// до 4 КБ отдаёт из внутренней памяти — таблицы ложились туда и оставались, и стеку декодера
// PLAYER (12 КБ одним куском) места не находилось.
//
// Что проверяет стенд. Том собран «как на ESP» (ESP_PLATFORM): память таблиц он просит у
// heap_caps_malloc_prefer — здесь это счётчик g_psram. Обычная куча (operator new: через неё берёт
// память std::vector и на ESP ложится во внутреннюю память) — счётчик g_heap. Стенд читает корень
// тома, читает файл, копирует новый файл теми же секторами, что пишет WC, и после каждого шага
// сверяет: в обычной куче том не держит НИЧЕГО сверх того, что было до работы; после сброса тома
// (выход из режима) и «PSRAM» отдана вся.
//
// Проверка самого стенда: вернуть в vdisk.hpp «std::vector<Slot> slots_» вместо PsramTable — стенд
// падает на проверке после записи файла.
#define ESP_PLATFORM 1

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include "esp_heap_caps.h"
#include "zifi/vdisk.hpp"

using namespace zifi::vdisk;

namespace {

size_t g_heap = 0;        // байтов взято обычным operator new и не отдано
size_t g_psram = 0;       // байтов взято у heap_caps_malloc_prefer и не отдано
size_t g_psramCalls = 0;
bool g_capsOk = true;     // память просили как надо: сначала PSRAM, потом любая

// Перед каждым куском — его длина: по ней счётчик уменьшается при освобождении.
struct Head {
  size_t bytes;
  size_t pad;             // 16 байтов: выравнивание куска как у malloc
};

void* take(size_t bytes, size_t& counter) {
  Head* head = static_cast<Head*>(malloc(sizeof(Head) + bytes));
  if (head == nullptr) abort();
  head->bytes = bytes;
  counter += bytes;
  return head + 1;
}

void give(void* memory, size_t& counter) {
  if (memory == nullptr) return;
  Head* head = static_cast<Head*>(memory) - 1;
  counter -= head->bytes;
  free(head);
}

}  // namespace

void* operator new(size_t bytes) { return take(bytes, g_heap); }
void* operator new[](size_t bytes) { return take(bytes, g_heap); }
void operator delete(void* memory) noexcept { give(memory, g_heap); }
void operator delete[](void* memory) noexcept { give(memory, g_heap); }
void operator delete(void* memory, size_t) noexcept { give(memory, g_heap); }
void operator delete[](void* memory, size_t) noexcept { give(memory, g_heap); }

void* heap_caps_malloc_prefer(size_t size, size_t num, ...) {
  va_list args;
  va_start(args, num);
  const unsigned first = va_arg(args, unsigned);
  const unsigned second = va_arg(args, unsigned);
  va_end(args);
  if (num != 2 || first != (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) || second != MALLOC_CAP_DEFAULT) {
    g_capsOk = false;
  }
  ++g_psramCalls;
  return take(size, g_psram);
}

void heap_caps_free(void* memory) { give(memory, g_psram); }

namespace {

int g_checks = 0;
#define CHECK(condition)                                                              \
  do {                                                                                \
    ++g_checks;                                                                       \
    if (!(condition)) {                                                               \
      printf("FAIL line %d: %s (heap %zu, psram %zu)\n", __LINE__, #condition, g_heap, \
             g_psram);                                                                \
      return 1;                                                                       \
    }                                                                                 \
  } while (0)

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t rd32(const uint8_t* p) { return rd16(p) | static_cast<uint32_t>(rd16(p + 2)) << 16; }
void wr16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}
void wr32(uint8_t* p, uint32_t v) {
  wr16(p, v);
  wr16(p + 2, v >> 16);
}

// «Флешка»: в корне один файл A.TXT в 10 байтов. Сама память из кучи не берёт — иначе её куски
// попали бы в счётчики.
class Flash : public Source {
 public:
  const char* folder() const override { return "USB"; }
  bool list(const char* path, Each each, void* user) override {
    if (path[0] != 0) return false;
    const Entry entry{"A.TXT", false, 10, 0x5B87, 0x6000};
    each(entry, user);
    return true;
  }
  bool read(const char*, uint64_t, uint8_t* out, size_t n, size_t* got) override {
    memset(out, 'a', n);
    *got = n;
    return true;
  }
  bool create(const char* path, uint64_t) override {
    ++created;
    snprintf(lastPath, sizeof lastPath, "%s", path);
    return true;
  }
  bool write(const char*, uint64_t, const uint8_t*, size_t) override {
    ++written;
    return true;
  }
  bool resize(const char*, uint64_t) override {
    ++resized;
    return true;
  }
  bool setTime(const char*, uint16_t, uint16_t) override { return true; }
  void flush() override { ++flushed; }
  void rest() override { ++rested; }

  int created = 0, written = 0, resized = 0, flushed = 0, rested = 0;
  char lastPath[64] = {};
};

Flash g_flash;
Volume g_volume;          // сам том — не в куче: в счётчиках только то, что он берёт сам

int run() {
  Volume& v = g_volume;
  v.configureWritable(&g_flash);
  // Список источников (один указатель) том заводит при настройке, один раз за жизнь прошивки.
  const size_t heapBase = g_heap;
  CHECK(g_psram == 0);

  // ---- раскладка тома — из его загрузочного сектора ----
  uint8_t sector[kSectorSize];
  CHECK(v.read(0, sector));
  const uint32_t reserved = rd16(sector + 14);
  const uint32_t fat = rd32(sector + 36);
  const uint32_t dataStart = reserved + kFatCount * fat;
  CHECK(reserved == kReservedSectors && fat != 0);

  // ---- 1. WC читает корень: том строит дерево ----
  uint8_t dir[kSectorSize];
  CHECK(v.read(dataStart, dir));
  CHECK(memcmp(dir + 32, "A       TXT", 11) == 0);
  CHECK(g_psram > 0);                 // дерево — в PSRAM
  CHECK(g_heap == heapBase);          // а в обычной куче от него ничего
  const size_t afterTree = g_psram;

  // ---- 2. WC читает файл: окно файла (кластер, 32 КБ) ----
  const uint32_t clusterA = rd16(dir + 32 + 26) | static_cast<uint32_t>(rd16(dir + 32 + 20)) << 16;
  CHECK(clusterA >= kRootCluster);
  CHECK(v.read(dataStart + (clusterA - kRootCluster) * kSectorsPerCluster, sector));
  CHECK(sector[0] == 'a' && sector[9] == 'a' && sector[10] == 0);
  CHECK(g_psram >= afterTree + kClusterBytes);
  CHECK(g_heap == heapBase);
  const size_t afterWindow = g_psram;

  // ---- 3. WC копирует файл NEW.BIN в 1000 байтов: FAT, запись каталога, данные ----
  const uint32_t cluster = 1000;      // свободный: том выдал кластеры 2…6
  const uint32_t perSector = kSectorSize / 4;
  const uint32_t fatLba = reserved + cluster / perSector;
  uint8_t table[kSectorSize];
  CHECK(v.read(fatLba, table));
  CHECK(rd32(table + (cluster % perSector) * 4) == 0);
  wr32(table + (cluster % perSector) * 4, 0x0FFFFFFF);   // цепочка в один кластер
  CHECK(v.write(fatLba, table));
  CHECK(v.write(fatLba + fat, table));                   // вторая копия FAT
  int slot = -1;
  for (int r = 0; r < static_cast<int>(kSectorSize / 32) && slot < 0; ++r) {
    if (dir[r * 32] == 0) slot = r;
  }
  CHECK(slot == 2);                   // 0 — метка тома, 1 — A.TXT
  uint8_t* record = dir + slot * 32;
  memset(record, 0, 32);
  memcpy(record, "NEW     BIN", 11);
  record[11] = 0x20;
  wr16(record + 22, 0x6000);          // время
  wr16(record + 24, 0x5B87);          // дата
  wr16(record + 20, cluster >> 16);
  wr16(record + 26, cluster & 0xFFFF);
  wr32(record + 28, 1000);
  CHECK(v.write(dataStart, dir));
  CHECK(g_flash.created == 1);
  CHECK(strcmp(g_flash.lastPath, "NEW.BIN") == 0);
  memset(sector, 0x55, sizeof sector);
  const uint32_t dataLba = dataStart + (cluster - kRootCluster) * kSectorsPerCluster;
  CHECK(v.write(dataLba, sector));
  CHECK(v.write(dataLba + 1, sector));
  CHECK(g_flash.written == 2);
  // Главная проверка: файл записан — в обычной куче (на ESP это внутренняя память) том не оставил
  // ничего. До 0.1.191 здесь оставались две таблицы по 3 КБ и мелочь.
  CHECK(g_heap == heapBase);
  CHECK(g_psram > afterWindow);       // накладка и таблицы владельцев — в PSRAM
  CHECK(g_capsOk);

  // ---- 4. WC секунду молчит: flush — файл дописан, источник отдаёт задачу записи ----
  const int restedBefore = g_flash.rested;
  v.flush();
  CHECK(g_flash.flushed >= 1);
  CHECK(g_flash.resized == 1);        // хвост последнего сектора снят: 1024 -> 1000
  CHECK(g_flash.rested == restedBefore + 1);
  CHECK(g_heap == heapBase);

  // ---- 5. выход из режима: reset — вся память тома назад ----
  v.reset();
  CHECK(g_psram == 0);
  CHECK(g_heap == heapBase);
  CHECK(g_flash.rested > restedBefore + 1);

  // ---- 6. том после сброса строится заново ----
  CHECK(v.read(dataStart, dir));
  CHECK(memcmp(dir + 32, "A       TXT", 11) == 0);
  CHECK(dir[64] == 0);                // записи NEW.BIN из накладки больше нет: список — с «флешки»
  CHECK(g_psram > 0);
  CHECK(g_heap == heapBase);

  printf("PASS %d checks: tree, file window, WC copy (FAT, dir record, data), flush, reset; "
         "%zu PSRAM requests, ordinary heap unchanged (%zu bytes)\n",
         g_checks, g_psramCalls, heapBase);
  return 0;
}

}  // namespace

int main() { return run(); }
