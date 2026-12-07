// Стенд test_vdisk_psram.py: src/vdisk.cpp собирается «как на ESP» — с ESP_PLATFORM, чтобы
// psram_table.hpp просил память у heap_caps_malloc_prefer (её заглушка — tests/stubs_vdisk_psram).
// Отдельный файл на каждый исходник тома: у них одноимённые служебные функции.
#define ESP_PLATFORM 1
#include "../src/vdisk.cpp"
