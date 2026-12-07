// Заглушка esp_heap_caps.h для стенда tests/vdisk_psram_host.cpp (test_vdisk_psram.py).
// Том VDAC4 VFS собирается на ПК «как на ESP» (ESP_PLATFORM), и вместо кучи ESP-IDF получает
// эти две функции: стенд считает, сколько байтов том держит в «PSRAM» и с какими признаками
// (caps) он память просит. Определены они в vdisk_psram_host.cpp.
#pragma once

#include <stddef.h>
#include <stdint.h>

#define MALLOC_CAP_8BIT (1u << 2)
#define MALLOC_CAP_SPIRAM (1u << 10)
#define MALLOC_CAP_DEFAULT (1u << 12)

void* heap_caps_malloc_prefer(size_t size, size_t num, ...);
void heap_caps_free(void* memory);
