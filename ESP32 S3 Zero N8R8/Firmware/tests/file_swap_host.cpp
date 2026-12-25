// Замена файла без потери прежнего (include/zifi/file_swap.hpp, 0.1.198) — на обычных файлах ПК: rename
// Windows, как и FatFs, поверх существующего файла не переименовывает. Рабочая папка — первый параметр.
#include <stdio.h>
#include <string.h>

#include <string>

#include "zifi/file_swap.hpp"

using namespace zifi;

static int failures = 0;
#define CHECK(cond, text) do { if (!(cond)) { ++failures; printf("ОШИБКА %d: %s\n", __LINE__, text); } } while (0)

static void put(const std::string& path, const char* text) {
  FILE* f = fopen(path.c_str(), "wb");
  if (f != nullptr) { fwrite(text, 1, strlen(text), f); fclose(f); }
}
static std::string get(const std::string& path) {
  FILE* f = fopen(path.c_str(), "rb");
  if (f == nullptr) return "нет файла";
  char text[64] = {};
  const size_t n = fread(text, 1, sizeof(text) - 1, f);
  fclose(f);
  return std::string(text, n);
}

int main(int, char** argv) {
  const std::string full = std::string(argv[1]) + "/CORE.BIN", temp = full + ".tmp", old = full + ".zifi-old";
  auto clean = [&] { remove(full.c_str()); remove(temp.c_str()); remove(old.c_str()); };
  clean();
  // новый файл, прежнего не было
  put(temp, "new");
  CHECK(file_swap::put(temp.c_str(), full.c_str()) == nullptr && get(full) == "new" && !file_swap::exists(old.c_str()), "первая запись");
  file_swap::finish(full.c_str(), true);
  CHECK(get(full) == "new", "первая запись, итог");
  // замена: прежний цел до конца, затем убран; остаток прошлой замены не мешает
  put(temp, "newer");
  put(old, "junk");
  CHECK(file_swap::put(temp.c_str(), full.c_str()) == nullptr && get(full) == "newer" && get(old) == "new", "замена");
  file_swap::finish(full.c_str(), true);
  CHECK(get(full) == "newer" && !file_swap::exists(old.c_str()), "замена, итог");
  // новый на месте оказался негодным — прежний возвращается
  put(temp, "bad");
  CHECK(file_swap::put(temp.c_str(), full.c_str()) == nullptr, "негодный");
  file_swap::finish(full.c_str(), false);
  CHECK(get(full) == "newer" && !file_swap::exists(old.c_str()), "прежний не вернулся");
  // переименовать нечего (временный пропал) — прежний на месте
  remove(temp.c_str());
  CHECK(file_swap::put(temp.c_str(), full.c_str()) != nullptr && get(full) == "newer", "отказ переименования");
  // питание пропало между шагами: файла нет, отложенный есть
  rename(full.c_str(), old.c_str());
  file_swap::recover(full.c_str());
  CHECK(get(full) == "newer" && !file_swap::exists(old.c_str()), "оборванная замена");
  file_swap::recover(full.c_str());
  CHECK(get(full) == "newer", "recover без нужды");
  // имя длиннее буфера — отказ, файлы не тронуты
  put(temp, "x");
  CHECK(file_swap::put(temp.c_str(), std::string(200, 'a').c_str()) != nullptr && get(temp) == "x", "длинное имя");
  clean();
  printf("%s\n", failures ? "ТЕСТ НЕ ПРОЙДЕН" : "ТЕСТ ПРОЙДЕН");
  return failures;
}
