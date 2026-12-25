#pragma once

#include <stdio.h>
#include <sys/stat.h>

// Замена файла на карте Tang без потери прежнего (0.1.198).
//
// FatFs не переименовывает поверх существующего файла. Раньше прежний файл удалялся, и только потом
// новый получал его имя: сбой карты или питания между этими шагами оставлял человека без файла.
// Теперь прежний на время замены только откладывается в сторону, под именем с kOldSuffix:
//   1) новый файл уже записан рядом (temp) и прочитан обратно — это делает вызывающий;
//   2) put(): прежний — в сторону, новый — на его место; не вышло — прежний возвращается;
//   3) finish(): новый на месте — отложенный удалить; новый негоден — вернуть прежний.
// Питание пропало между шагами — recover() в начале следующей записи вернёт отложенный файл.
//
// Функции обычные (stdio), поэтому проверяются и на ПК: tests/file_swap_host.cpp.
namespace zifi {
namespace file_swap {

constexpr const char* kOldSuffix = ".zifi-old";
constexpr size_t kNameSize = 176;

inline bool exists(const char* path) {
  struct stat st = {};
  return stat(path, &st) == 0;
}

// Имя отложенного файла; false — не поместилось
inline bool oldName(const char* full, char (&out)[kNameSize]) {
  const int n = snprintf(out, sizeof(out), "%s%s", full, kOldSuffix);
  return n > 0 && static_cast<size_t>(n) < sizeof(out);
}

// Прошлая замена оборвалась, и файла на месте нет — вернуть отложенный
inline void recover(const char* full) {
  char old[kNameSize];
  if (oldName(full, old) && !exists(full) && exists(old)) {
    rename(old, full);
  }
}

// temp — на место full. nullptr — новый на месте, прежний отложен (его уберёт finish).
inline const char* put(const char* temp, const char* full) {
  char old[kNameSize];
  if (!oldName(full, old)) {
    return "the name is too long";
  }
  const bool had = exists(full);
  if (had) {
    remove(old);                        // остаток прошлой замены; нет его — не беда
    if (rename(full, old) != 0) {
      return "cannot set the previous file aside";
    }
  }
  if (rename(temp, full) != 0) {
    if (had) {
      rename(old, full);
    }
    return "rename failed";
  }
  return nullptr;
}

inline void finish(const char* full, bool good) {
  char old[kNameSize];
  if (!oldName(full, old) || !exists(old)) {
    return;
  }
  if (good) {
    remove(old);
  } else if (!exists(full) || remove(full) == 0) {
    rename(old, full);
  }
}

}  // namespace file_swap
}  // namespace zifi
