#include "zifi/app_cache_files.hpp"

#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif
#ifdef ESP_PLATFORM
#include "ff.h"
#endif

namespace zifi {

namespace {

#ifdef _WIN32
int makeDir(const char* path) { return _mkdir(path); }
#else
int makeDir(const char* path) { return mkdir(path, 0777); }
#endif

bool nameChar(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
         c == '-' || c == '.' || c == '$';
}

// Имя приложения — имя ELF без «.ELF»: 1–8 знаков (как у data_open).
bool validApp(const char* app) {
  size_t n = 0;
  for (; app != nullptr && app[n] != 0; ++n) {
    const char c = app[n];
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
                    c == '-';
    if (n >= 8 || !ok) {
      return false;
    }
  }
  return n > 0;
}

#ifndef ESP_PLATFORM
// Время файла в формате FAT (дата << 16 | время) — как его отдаёт f_readdir на плате.
uint32_t fatStamp(time_t when) {
  struct tm parts;
#ifdef _WIN32
  if (localtime_s(&parts, &when) != 0) {
    return 0;
  }
#else
  if (localtime_r(&when, &parts) == nullptr) {
    return 0;
  }
#endif
  if (parts.tm_year < 80) {
    return 0;
  }
  const uint32_t date = static_cast<uint32_t>(((parts.tm_year - 80) << 9) | ((parts.tm_mon + 1) << 5) | parts.tm_mday);
  const uint32_t time = static_cast<uint32_t>((parts.tm_hour << 11) | (parts.tm_min << 5) | (parts.tm_sec / 2));
  return date << 16 | time;
}
#endif

}  // namespace

AppCacheFiles::AppCacheFiles(const char* root) { snprintf(root_, sizeof(root_), "%s", root); }

bool AppCacheFiles::validName(const char* name) {
  if (name == nullptr || name[0] == 0 || name[0] == '/') {
    return false;
  }
  size_t total = 0, part = 0;
  int depth = 1;
  bool dotsOnly = true;
  for (const char* p = name;; ++p) {
    if (*p == '/' || *p == 0) {
      // часть кончилась: не пустая, не «.» и не «..» (из папки приложения не выйти)
      if (part == 0 || (dotsOnly && part <= 2)) {
        return false;
      }
      if (*p == 0) {
        return true;
      }
      if (++depth > kMaxDepth) {
        return false;
      }
      part = 0;
      dotsOnly = true;
    } else {
      if (!nameChar(*p) || ++part > kMaxPart) {
        return false;
      }
      if (*p != '.') {
        dotsOnly = false;
      }
    }
    if (++total > kMaxName) {
      return false;
    }
  }
}

void AppCacheFiles::setVolume(uint32_t stamp) { volume_.store(stamp); }

void AppCacheFiles::setDrive(const char* drive, const char* fatRoot) {
  std::lock_guard<std::mutex> guard(lock_);
  snprintf(drive_, sizeof(drive_), "%s", drive != nullptr ? drive : "");
  snprintf(fatRoot_, sizeof(fatRoot_), "%s", fatRoot != nullptr ? fatRoot : "");
}

// Под lock_: флешка есть и та же, что у открытых дескрипторов (сменилась — они закрыты).
bool AppCacheFiles::usable() {
  const uint32_t volume = volume_.load();
  if (volume != seen_) {
    for (int i = 0; i < static_cast<int>(kMaxOpen); ++i) {
      if (handles_[i].used) {
        int ignored = kOk;
        dropHandle(i, false, &ignored);
      }
    }
    seen_ = volume;
  }
  return volume != 0;
}

bool AppCacheFiles::pathOf(const char* app, const char* name, char* out, size_t size) const {
  if (!validApp(app) || !validName(name)) {
    return false;
  }
  char upperApp[9] = {};
  for (size_t i = 0; app[i] != 0 && i < 8; ++i) {
    const char c = app[i];
    upperApp[i] = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
  }
  const int n = snprintf(out, size, "%s/%s/%s", root_, upperApp, name);
  // и ещё место под «.$$$» временного файла
  return n > 0 && static_cast<size_t>(n) + strlen(kTempSuffix) < size;
}

void AppCacheFiles::makeParents(const char* path, size_t from) {
  char dir[240];
  snprintf(dir, sizeof(dir), "%s", path);
  for (size_t i = from; dir[i] != 0; ++i) {
    if (dir[i] == '/') {
      dir[i] = 0;
      makeDir(dir);              // есть — откажет, и ладно
      dir[i] = '/';
    }
  }
}

void AppCacheFiles::closeCurrent() {
  if (file_ != nullptr) {
    fclose(file_);
    file_ = nullptr;
  }
  current_ = -1;
}

FILE* AppCacheFiles::reach(int index) {
  if (current_ == index && file_ != nullptr) {
    return file_;
  }
  closeCurrent();
  const Handle& h = handles_[index];
  if (h.write) {
    char temp[256];
    snprintf(temp, sizeof(temp), "%s%s", h.path, kTempSuffix);
    file_ = fopen(temp, "ab");   // снова к записи — дописывать в конец
  } else {
    file_ = fopen(h.path, "rb");
  }
  if (file_ != nullptr) {
    current_ = index;
  }
  return file_;
}

void AppCacheFiles::dropHandle(int index, bool keep, int* result) {
  Handle& h = handles_[index];
  if (current_ == index) {
    closeCurrent();
  }
  if (h.write) {
    char temp[256];
    snprintf(temp, sizeof(temp), "%s%s", h.path, kTempSuffix);
    if (keep) {
      ::remove(h.path);          // FatFs не переименовывает поверх существующего
      if (rename(temp, h.path) != 0) {
        ::remove(temp);
        *result = kError;
      }
    } else {
      ::remove(temp);
    }
  }
  h = Handle{};
}

int AppCacheFiles::open(const char* app, const char* name, int mode, void** file, uint32_t* size) {
  if (file != nullptr) {
    *file = nullptr;
  }
  if (size != nullptr) {
    *size = 0;
  }
  if (file == nullptr || (mode != kRead && mode != kWrite)) {
    return kError;
  }
  std::lock_guard<std::mutex> guard(lock_);
  if (!usable()) {
    return kNotFound;
  }
  char path[240];
  if (!pathOf(app, name, path, sizeof(path))) {
    return kError;
  }
  int index = -1;
  for (int i = 0; i < static_cast<int>(kMaxOpen) && index < 0; ++i) {
    if (!handles_[i].used) {
      index = i;
    }
  }
  if (index < 0) {
    return kError;
  }
  closeCurrent();
  if (mode == kRead) {
    // Один проход папки, а не два. FatFs ищет запись файла с начала папки, читая флешку по сектору
    // (16 записей 8.3) за передачу, а в кэше браузера папки — на тысячи файлов. fopen эту запись уже
    // нашёл, и длину файла знает он же: fseek к концу у FatFs флешку не читает. stat перед fopen
    // (как было в черновике) искал бы ту же запись второй раз. Папку fopen не открывает ни FatFs, ни ОС
    // ПК — это тоже «файла нет».
    file_ = fopen(path, "rb");
    if (file_ == nullptr) {
      return kNotFound;
    }
    const long length = fseek(file_, 0, SEEK_END) == 0 ? ftell(file_) : -1;
    if (length < 0) {
      closeCurrent();
      return kError;
    }
    handles_[index].size = static_cast<uint32_t>(length);
  } else {
    makeParents(path, strlen(root_) + 1);
    char temp[256];
    snprintf(temp, sizeof(temp), "%s%s", path, kTempSuffix);
    file_ = fopen(temp, "wb");   // заново: старый недописанный — обрезается
    if (file_ == nullptr) {
      return kError;
    }
  }
  Handle& h = handles_[index];
  h.used = true;
  h.write = mode == kWrite;
  snprintf(h.path, sizeof(h.path), "%s", path);
  current_ = index;
  *file = &h;
  if (size != nullptr) {
    *size = h.size;
  }
  return kOk;
}

int AppCacheFiles::read(void* file, uint32_t offset, void* data, uint32_t count, uint32_t* got) {
  if (got != nullptr) {
    *got = 0;
  }
  std::lock_guard<std::mutex> guard(lock_);
  const bool volumeOk = usable();
  Handle* h = static_cast<Handle*>(file);
  const int index = h != nullptr ? static_cast<int>(h - handles_) : -1;
  if (!volumeOk || index < 0 || index >= static_cast<int>(kMaxOpen) || !h->used || h->write ||
      (count > 0 && data == nullptr)) {
    return kError;
  }
  if (offset >= h->size || count == 0) {
    return kOk;
  }
  if (count > h->size - offset) {
    count = h->size - offset;
  }
  FILE* f = reach(index);
  if (f == nullptr || fseek(f, static_cast<long>(offset), SEEK_SET) != 0) {
    closeCurrent();
    return kError;
  }
  uint8_t* out = static_cast<uint8_t*>(data);
  uint32_t done = 0;
  while (done < count) {
    const uint32_t piece = count - done < kChunkBytes ? count - done : kChunkBytes;
    const size_t n = fread(out + done, 1, piece, f);
    done += static_cast<uint32_t>(n);
    if (n != piece) {
      break;
    }
  }
  if (got != nullptr) {
    *got = done;
  }
  if (done != count) {
    closeCurrent();
    return kError;
  }
  return kOk;
}

int AppCacheFiles::write(void* file, const void* data, uint32_t count) {
  std::lock_guard<std::mutex> guard(lock_);
  const bool volumeOk = usable();
  Handle* h = static_cast<Handle*>(file);
  const int index = h != nullptr ? static_cast<int>(h - handles_) : -1;
  if (!volumeOk || index < 0 || index >= static_cast<int>(kMaxOpen) || !h->used || !h->write ||
      (count > 0 && data == nullptr)) {
    return kError;
  }
  FILE* f = reach(index);
  if (f == nullptr) {
    return kError;
  }
  const uint8_t* in = static_cast<const uint8_t*>(data);
  uint32_t done = 0;
  while (done < count) {
    const uint32_t piece = count - done < kChunkBytes ? count - done : kChunkBytes;
    if (fwrite(in + done, 1, piece, f) != piece) {
      closeCurrent();
      return kError;
    }
    done += piece;
  }
  h->size += count;
  return kOk;
}

int AppCacheFiles::close(void* file, bool keep) {
  std::lock_guard<std::mutex> guard(lock_);
  usable();                      // сменился том — дескриптор уже закрыт
  Handle* h = static_cast<Handle*>(file);
  const int index = h != nullptr ? static_cast<int>(h - handles_) : -1;
  if (index < 0 || index >= static_cast<int>(kMaxOpen) || !h->used) {
    return kError;
  }
  int result = kOk;
  dropHandle(index, keep, &result);
  return result;
}

int AppCacheFiles::remove(const char* app, const char* name) {
  std::lock_guard<std::mutex> guard(lock_);
  if (!usable()) {
    return kNotFound;
  }
  char path[240];
  if (!pathOf(app, name, path, sizeof(path))) {
    return kError;
  }
  for (int i = 0; i < static_cast<int>(kMaxOpen); ++i) {
    if (handles_[i].used && strcmp(handles_[i].path, path) == 0) {
      return kError;             // открыт — не трогать
    }
  }
  // Сразу удалить, без stat: stat — ещё один проход папки с начала (см. open). Файла нет — errno ENOENT:
  // так отвечают и FatFs (FR_NO_FILE, FR_NO_PATH), и ОС ПК.
  if (::remove(path) == 0) {
    return kOk;
  }
  return errno == ENOENT ? kNotFound : kError;
}

int AppCacheFiles::list(const char* app, const char* dir, Each each, void* context) {
  if (each == nullptr || dir == nullptr) {
    return kError;
  }
  std::lock_guard<std::mutex> guard(lock_);
  if (!usable()) {
    return kNotFound;
  }
  if (!validApp(app) || (dir[0] != 0 && !validName(dir))) {
    return kError;
  }
  char upperApp[9] = {};
  for (size_t i = 0; app[i] != 0 && i < 8; ++i) {
    const char c = app[i];
    upperApp[i] = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
  }
#ifdef ESP_PLATFORM
  if (drive_[0] != 0) {
    // FatFs сам: имя, длина и время — за один проход папки (stat на каждый файл — проход заново)
    char path[200];
    const int n = snprintf(path, sizeof(path), "%s%s/%s%s%s", drive_, fatRoot_, upperApp, dir[0] ? "/" : "", dir);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) {
      return kError;
    }
    FF_DIR folder;
    if (f_opendir(&folder, path) != FR_OK) {
      return kNotFound;
    }
    FILINFO info;
    while (f_readdir(&folder, &info) == FR_OK && info.fname[0] != 0) {
      if ((info.fattrib & AM_DIR) == 0) {
        each(context, info.fname, static_cast<uint32_t>(info.fsize),
             static_cast<uint32_t>(info.fdate) << 16 | info.ftime);
      }
    }
    f_closedir(&folder);
    return kOk;
  }
#endif
  char path[240];
  const int n = snprintf(path, sizeof(path), "%s/%s%s%s", root_, upperApp, dir[0] ? "/" : "", dir);
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) {
    return kError;
  }
#ifdef _WIN32
  char pattern[260];
  snprintf(pattern, sizeof(pattern), "%s/*", path);
  struct _finddata_t info;
  const intptr_t find = _findfirst(pattern, &info);
  if (find == -1) {
    return kNotFound;
  }
  do {
    if ((info.attrib & _A_SUBDIR) == 0) {
      each(context, info.name, static_cast<uint32_t>(info.size), fatStamp(info.time_write));
    }
  } while (_findnext(find, &info) == 0);
  _findclose(find);
  return kOk;
#else
  DIR* folder = opendir(path);
  if (folder == nullptr) {
    return kNotFound;
  }
  while (struct dirent* entry = readdir(folder)) {
    char full[300];
    snprintf(full, sizeof(full), "%s/%s", path, entry->d_name);
    struct stat info;
    if (stat(full, &info) == 0 && S_ISREG(info.st_mode)) {
#ifdef ESP_PLATFORM
      each(context, entry->d_name, static_cast<uint32_t>(info.st_size), 0);
#else
      each(context, entry->d_name, static_cast<uint32_t>(info.st_size), fatStamp(info.st_mtime));
#endif
    }
  }
  closedir(folder);
  return kOk;
#endif
}

void AppCacheFiles::closeAll() {
  std::lock_guard<std::mutex> guard(lock_);
  for (int i = 0; i < static_cast<int>(kMaxOpen); ++i) {
    if (handles_[i].used) {
      int ignored = kOk;
      dropHandle(i, false, &ignored);
    }
  }
  closeCurrent();
}

}  // namespace zifi
