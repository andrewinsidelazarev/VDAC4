#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <atomic>
#include <mutex>

namespace zifi {

// Свой кэш приложения на флешке USB (0.1.193, ABI приложений 1.23).
//
// ЗАЧЕМ. Приложению бывает нужно хранить файлы между запусками: браузер TSafari кладёт туда картинки и
// таблицы стилей страниц, чтобы в следующий раз не качать их из сети. До сих пор такой кэш был только на
// карте Evo, и каждый его байт шёл через программу Z80 (~100 КБ/с). Флешка в USB-C модуля ESP32 доступна
// самому ESP — в разы быстрее и без программы Z80. Пользователь 13.12.2026: «Нужно научить браузер
// Сохранять кэш на USB OTG флешку ESP32, если она есть. В папку /SYSTEM/CACHE/».
//
// ГДЕ. Папка приложения — <root>/<ПРИЛОЖЕНИЕ>/ (на плате root — /usb/SYSTEM/CACHE: та же папка, что у
// файлов данных data_open; ПРИЛОЖЕНИЕ — имя его ELF без «.ELF»: TSAFARI.ELF → /SYSTEM/CACHE/TSAFARI).
// Приложение называет файлы относительно своей папки, можно с подпапками: «IMAGES/0K3F9QAB.IMG». Выйти
// из своей папки нельзя: в имени только латиница, цифры, «_», «-», «.», «$» и «/» между частями, части
// «.» и «..» запрещены (validName).
//
// ЗАПИСЬ — ЦЕЛИКОМ ИЛИ НИКАК. open с kWrite создаёт временный файл «имя.$$$» (недостающие папки — тоже),
// write дописывает в его конец, close(keep = true) ставит его на место настоящего (прежний — прочь),
// close(keep = false) удаляет. Пропало питание посреди записи — под настоящим именем остаётся прежний
// файл или ничего, а недописанный «.$$$» приложение увидит в списке и удалит само.
//
// СПИСОК — БЫСТРО. Кэш браузера — тысячи файлов. stat на каждый файл — это поиск по папке заново
// (FatFs ищет запись с начала папки), то есть тысячи × тысячи записей: десятки секунд. Поэтому на плате
// список читается самим FatFs (f_readdir: имя, длина и время — за один проход папки) по букве диска
// флешки (setDrive); на ПК (тест) — функциями ОС. По той же причине open и remove проходят папку один
// раз: fopen сам находит запись (длина — fseek к концу), remove — сразу удаление, без stat перед ним.
// Из each нельзя звать AppCacheFiles: list держит замок до конца списка.
//
// ФАЙЛЫ FatFs. Открытых файлов у тома мало (max_files = 4 на всю прошивку): дескриптор приложения файл
// открытым не держит — открыт только последний, с которым работали (один FILE*), остальные открываются
// заново по мере надобности (запись — дописыванием в конец).
//
// Флешка и её смена. setVolume — номер монтирования (0 — флешки нет: всё отвечает kNotFound). Номер
// сменился (вынули, вставили) — все дескрипторы закрываются: их файлы были на прежнем томе.
//
// Переносимый код (stdio, rename, mkdir; список — FatFs или ОС): тест на ПК —
// tests/app_cache_files_host.cpp поверх папки ПК.
class AppCacheFiles {
 public:
  // root — каталог с папками приложений, без «/» в конце (на плате /usb/SYSTEM/CACHE).
  explicit AppCacheFiles(const char* root);

  // Итоги — как у zm_core_t (ZM_OK, ZM_ERROR, ZM_NOT_FOUND).
  enum : int { kOk = 0, kError = -1, kNotFound = -3 };
  enum : int { kRead = 0, kWrite = 1 };

  // Имя файла в папке приложения: части через «/», каждая 1–kMaxPart знаков из A–Z, a–z, 0–9, «_», «-»,
  // «.», «$», не «.» и не «..»; всего — до kMaxName знаков, частей — до kMaxDepth.
  static bool validName(const char* name);

  // Номер монтирования флешки: 0 — её нет. Сменился — все дескрипторы закрыты.
  void setVolume(uint32_t stamp);
  // Буква диска FatFs флешки («0:») для списка папки; "" — список функциями ОС (тест на ПК).
  // fatRoot — путь к root на этом диске без буквы («/SYSTEM/CACHE»).
  void setDrive(const char* drive, const char* fatRoot);

  // Открыть файл name приложения app: kRead — читать (*size — длина), kWrite — записать заново (*size =
  // 0). kNotFound — файла нет (чтение) или флешки нет; kError — плохое имя, дескрипторы кончились
  // (kMaxOpen) или отказ флешки.
  int open(const char* app, const char* name, int mode, void** file, uint32_t* size);
  // До count байтов с offset: *got — сколько (меньше count только у конца файла). kError — отказ.
  int read(void* file, uint32_t offset, void* data, uint32_t count, uint32_t* got);
  // Дописать count байтов в конец файла, открытого kWrite. kError — отказ (место кончилось).
  int write(void* file, const void* data, uint32_t count);
  // Закрыть. Файл записи: keep — поставить на место (kOk или kError), иначе удалить. Чтение: kOk.
  int close(void* file, bool keep);
  // Удалить файл name приложения app: kOk, kNotFound (нет такого), kError.
  int remove(const char* app, const char* name);
  // Файлы папки dir (относительно папки приложения; "" — сама папка): each(context, имя, длина, время
  // FAT: дата << 16 | время) на каждый обычный файл. kOk; kNotFound — нет папки или флешки.
  using Each = void (*)(void* context, const char* name, uint32_t size, uint32_t stamp);
  int list(const char* app, const char* dir, Each each, void* context);
  // Закрыть все дескрипторы (выгрузка приложения): записи — без замены (их временные файлы удаляются).
  void closeAll();

  static constexpr size_t kMaxOpen = 4;
  static constexpr size_t kMaxName = 96;
  static constexpr size_t kMaxPart = 32;
  static constexpr int kMaxDepth = 4;
  // Кусок одной передачи stdio (буфер драйвера флешки — usb_drive.hpp, kTransferBytes).
  static constexpr uint32_t kChunkBytes = 4096;
  static constexpr const char* kTempSuffix = ".$$$";

 private:
  struct Handle {
    bool used = false;
    bool write = false;
    uint32_t size = 0;
    char path[240] = {};        // настоящее имя; у записи временный файл — path + kTempSuffix
  };

  // Полный путь name приложения app; false — плохое имя или не влезло.
  bool pathOf(const char* app, const char* name, char* out, size_t size) const;
  // Папки на пути к файлу path (сам файл — нет).
  static void makeParents(const char* path, size_t from);
  // Открытый FILE* дескриптора index (прежний открытый — закрыть); nullptr — отказ. Под lock_.
  FILE* reach(int index);
  void closeCurrent();
  void dropHandle(int index, bool keep, int* result);
  bool usable();

  char root_[64];
  char drive_[4] = {};
  char fatRoot_[48] = {};
  std::mutex lock_;
  Handle handles_[kMaxOpen];
  FILE* file_ = nullptr;        // открытый файл
  int current_ = -1;            // чей он
  std::atomic<uint32_t> volume_{1};
  uint32_t seen_ = 1;           // том, на котором открыты дескрипторы
};

}  // namespace zifi
