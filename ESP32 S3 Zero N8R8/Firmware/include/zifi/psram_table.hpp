#pragma once
// Таблицы в PSRAM (0.1.191, 07.12.2026).
//
// Зачем. У ESP32-S3 два вида памяти: внутренняя (её мало, около 300 КБ на всё) и внешняя PSRAM
// (8 МБ). Обычный std::vector берёт память вызовом malloc, а прошивка собрана так, что malloc
// куски до 4 КБ отдаёт из ВНУТРЕННЕЙ памяти (sdkconfig: CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096) и
// только более длинные — из PSRAM. Поэтому маленькая таблица в std::vector незаметно ложится во
// внутреннюю память и лежит там, пока жива.
//
// Чем это кончилось на плате (07.12.2026). Том VDAC4 VFS «USB Flash» при записи файла заводил свои
// таблицы — по 3 КБ и мельче — как раз во внутренней памяти, посреди свободного места. После
// копирования файла на флешку они оставались, а плееру (PLAYER.ELF) под стек задачи декодера нужен
// ОДИН цельный кусок внутренней памяти в 12 КБ. Куска не находилось, и плагин писал «ESP failed on
// PLAYER.ELF» — до перезапуска ESP.
//
// Что здесь. PsramTable<T> — тот же std::vector, но память он всегда просит у PSRAM, какой бы
// маленькой таблица ни была. Нет PSRAM (или она кончилась) — берёт обычную память, как прежде.
// На ПК (тесты тома собираются MSVC) PSRAM нет: там это обычные malloc и free. Стенд
// tests/vdisk_psram_host.cpp собирает том «как на ESP» со своим esp_heap_caps.h и считает, сколько
// памяти том держит в PSRAM и сколько — в обычной куче.
#include <stddef.h>
#include <stdlib.h>

#include <vector>

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif

namespace zifi {

// Кусок памяти в PSRAM; нет её — обычная память. nullptr — памяти нет вовсе. Отдавать — psramFree.
inline void* psramAlloc(size_t bytes) {
#if defined(ESP_PLATFORM)
  return heap_caps_malloc_prefer(bytes, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
#else
  return malloc(bytes);
#endif
}

inline void psramFree(void* memory) {
#if defined(ESP_PLATFORM)
  heap_caps_free(memory);
#else
  free(memory);
#endif
}

// «Распределитель» для std::vector: откуда вектор берёт память и куда её отдаёт.
template <class T>
struct PsramAllocator {
  using value_type = T;
  PsramAllocator() = default;
  template <class U>
  PsramAllocator(const PsramAllocator<U>&) {}
  T* allocate(size_t count) {
    void* memory = psramAlloc(count * sizeof(T));
    // Памяти нет нигде: прошивка собрана без исключений C++, и обычный std::vector в этом случае
    // тоже останавливает программу (abort) — поведение то же.
    if (memory == nullptr) abort();
    return static_cast<T*>(memory);
  }
  void deallocate(T* memory, size_t) { psramFree(memory); }
  template <class U>
  bool operator==(const PsramAllocator<U>&) const { return true; }
  template <class U>
  bool operator!=(const PsramAllocator<U>&) const { return false; }
};

template <class T>
using PsramTable = std::vector<T, PsramAllocator<T>>;

// Очистить таблицу И вернуть её память куче. Обычный clear() только обнуляет число записей, а сам
// кусок памяти оставляет за вектором «на будущее» — так таблицы тома держали память и после
// выхода из режима.
template <class Table>
void releaseTable(Table& table) {
  Table().swap(table);
}

}  // namespace zifi
