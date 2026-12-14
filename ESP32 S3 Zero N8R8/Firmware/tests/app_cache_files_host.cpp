// Стенд своего кэша приложения на флешке (src/app_cache_files.cpp, 0.1.193, ABI 1.23) на ПК.
//
// «Флешка» — временная папка ПК: тот же переносимый код (stdio, rename, mkdir; список — функциями ОС, на
// плате — самим FatFs), что в прошивке работает поверх FatFs. Каждый сценарий печатает «ok имя» или
// причину неудачи и выход с кодом 1.

#include <direct.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "zifi/app_cache_files.hpp"

using zifi::AppCacheFiles;

namespace {

std::string g_root;

std::vector<uint8_t> pattern(size_t size, uint8_t seed) {
  std::vector<uint8_t> data(size);
  for (size_t i = 0; i < size; ++i) {
    data[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 9));
  }
  return data;
}

std::string pathOf(const char* app, const char* name) { return g_root + "/" + app + "/" + name; }

bool exists(const std::string& path) { return _access(path.c_str(), 0) == 0; }

std::vector<uint8_t> fileBytes(const std::string& path) {
  std::vector<uint8_t> out;
  FILE* f = fopen(path.c_str(), "rb");
  if (f == nullptr) {
    return out;
  }
  int c;
  while ((c = fgetc(f)) != EOF) {
    out.push_back(static_cast<uint8_t>(c));
  }
  fclose(f);
  return out;
}

#define CHECK(cond)                                                                 \
  do {                                                                              \
    if (!(cond)) {                                                                  \
      printf("FAIL %s:%d %s\n", __func__, __LINE__, #cond);                         \
      exit(1);                                                                      \
    }                                                                               \
  } while (0)

// Записать файл кусками разной длины; keep — поставить на место.
void writeFile(AppCacheFiles& c, const char* app, const char* name, const std::vector<uint8_t>& data, bool keep) {
  void* f = nullptr;
  uint32_t size = 7;
  CHECK(c.open(app, name, AppCacheFiles::kWrite, &f, &size) == AppCacheFiles::kOk);
  CHECK(size == 0);
  size_t at = 0, step = 1;
  while (at < data.size()) {
    size_t n = data.size() - at < step ? data.size() - at : step;
    CHECK(c.write(f, data.data() + at, static_cast<uint32_t>(n)) == AppCacheFiles::kOk);
    at += n;
    step = step * 3 + 5;         // 1, 8, 29, 92… и куски больше 4 КБ
  }
  CHECK(c.close(f, keep) == AppCacheFiles::kOk);
}

std::vector<uint8_t> readFile(AppCacheFiles& c, const char* app, const char* name) {
  void* f = nullptr;
  uint32_t size = 0;
  CHECK(c.open(app, name, AppCacheFiles::kRead, &f, &size) == AppCacheFiles::kOk);
  std::vector<uint8_t> out(size);
  uint32_t got = 0;
  // с конца к началу кусками разной длины — смещения не по порядку
  uint32_t end = size;
  while (end > 0) {
    uint32_t n = end < 3333 ? end : 3333;
    CHECK(c.read(f, end - n, out.data() + end - n, n, &got) == AppCacheFiles::kOk);
    CHECK(got == n);
    end -= n;
  }
  CHECK(c.read(f, size, out.data(), 1, &got) == AppCacheFiles::kOk && got == 0);   // за концом — пусто
  CHECK(c.close(f, true) == AppCacheFiles::kOk);
  return out;
}

void write_then_read() {
  AppCacheFiles c(g_root.c_str());
  const auto data = pattern(20000, 3);
  void* f = nullptr;
  uint32_t size = 0;
  CHECK(c.open("tsafari", "IMAGES/0K3F9QAB.IMG", AppCacheFiles::kWrite, &f, &size) == AppCacheFiles::kOk);
  CHECK(c.write(f, data.data(), 100) == AppCacheFiles::kOk);
  // пока пишется — под настоящим именем ничего, временный есть (папка приложения — заглавными)
  CHECK(!exists(pathOf("TSAFARI", "IMAGES/0K3F9QAB.IMG")));
  CHECK(exists(pathOf("TSAFARI", "IMAGES/0K3F9QAB.IMG.$$$")));
  CHECK(c.write(f, data.data() + 100, static_cast<uint32_t>(data.size() - 100)) == AppCacheFiles::kOk);
  CHECK(c.close(f, true) == AppCacheFiles::kOk);
  CHECK(exists(pathOf("TSAFARI", "IMAGES/0K3F9QAB.IMG")));
  CHECK(!exists(pathOf("TSAFARI", "IMAGES/0K3F9QAB.IMG.$$$")));
  CHECK(readFile(c, "TSAFARI", "IMAGES/0K3F9QAB.IMG") == data);
  CHECK(fileBytes(pathOf("TSAFARI", "IMAGES/0K3F9QAB.IMG")) == data);
  // заново — заменяет
  const auto other = pattern(777, 9);
  writeFile(c, "TSAFARI", "IMAGES/0K3F9QAB.IMG", other, true);
  CHECK(readFile(c, "TSAFARI", "IMAGES/0K3F9QAB.IMG") == other);
  printf("ok write_then_read\n");
}

void aborted_write_keeps_old() {
  AppCacheFiles c(g_root.c_str());
  const auto old = pattern(5000, 1);
  writeFile(c, "TSAFARI", "CSS/ABCDEFGH.CSS", old, true);
  writeFile(c, "TSAFARI", "CSS/ABCDEFGH.CSS", pattern(9000, 2), false);   // бросили
  CHECK(readFile(c, "TSAFARI", "CSS/ABCDEFGH.CSS") == old);
  CHECK(!exists(pathOf("TSAFARI", "CSS/ABCDEFGH.CSS.$$$")));
  writeFile(c, "TSAFARI", "CSS/NEWFILE1.CSS", pattern(10, 2), false);
  CHECK(!exists(pathOf("TSAFARI", "CSS/NEWFILE1.CSS")));
  void* f = nullptr;
  uint32_t size = 0;
  CHECK(c.open("TSAFARI", "CSS/NEWFILE1.CSS", AppCacheFiles::kRead, &f, &size) == AppCacheFiles::kNotFound);
  printf("ok aborted_write_keeps_old\n");
}

void interleaved_write_and_read() {
  AppCacheFiles c(g_root.c_str());
  const auto a = pattern(30000, 5), b = pattern(12000, 6);
  writeFile(c, "TSAFARI", "IMAGES/BBBBBBBB.IMG", b, true);
  void* w = nullptr;
  void* r = nullptr;
  uint32_t size = 0, got = 0;
  CHECK(c.open("TSAFARI", "IMAGES/AAAAAAAA.IMG", AppCacheFiles::kWrite, &w, &size) == AppCacheFiles::kOk);
  CHECK(c.open("TSAFARI", "IMAGES/BBBBBBBB.IMG", AppCacheFiles::kRead, &r, &size) == AppCacheFiles::kOk);
  CHECK(size == b.size());
  std::vector<uint8_t> back(b.size());
  for (uint32_t at = 0; at < a.size(); at += 5000) {
    CHECK(c.write(w, a.data() + at, 5000) == AppCacheFiles::kOk);          // запись…
    uint32_t off = (at / 5000) * 2000;
    CHECK(c.read(r, off, back.data() + off, 2000, &got) == AppCacheFiles::kOk && got == 2000);   // …и чтение вперемешку
  }
  CHECK(std::vector<uint8_t>(back.begin(), back.begin() + 12000) == b);
  CHECK(c.close(r, true) == AppCacheFiles::kOk);
  CHECK(c.close(w, true) == AppCacheFiles::kOk);
  CHECK(readFile(c, "TSAFARI", "IMAGES/AAAAAAAA.IMG") == a);
  printf("ok interleaved_write_and_read\n");
}

void list_reports_files() {
  AppCacheFiles c(g_root.c_str());
  writeFile(c, "LISTAPP", "IMAGES/11111111.IMG", pattern(100, 1), true);
  writeFile(c, "LISTAPP", "IMAGES/22222222.IMG", pattern(4097, 1), true);
  void* f = nullptr;
  uint32_t size = 0;
  CHECK(c.open("LISTAPP", "IMAGES/33333333.IMG", AppCacheFiles::kWrite, &f, &size) == AppCacheFiles::kOk);
  CHECK(c.write(f, "abc", 3) == AppCacheFiles::kOk);
  CHECK(c.close(f, false) == AppCacheFiles::kOk);
  // недописанный от «прошлого запуска»
  FILE* junk = fopen(pathOf("LISTAPP", "IMAGES/44444444.IMG.$$$").c_str(), "wb");
  CHECK(junk != nullptr);
  fputs("x", junk);
  fclose(junk);
  _mkdir(pathOf("LISTAPP", "IMAGES/SUBDIR").c_str());
  std::map<std::string, std::pair<uint32_t, uint32_t>> seen;
  CHECK(c.list("listapp", "IMAGES",
               [](void* ctx, const char* name, uint32_t size, uint32_t stamp) {
                 (*static_cast<std::map<std::string, std::pair<uint32_t, uint32_t>>*>(ctx))[name] = {size, stamp};
               },
               &seen) == AppCacheFiles::kOk);
  CHECK(seen.size() == 3);                                  // подпапка — нет, брошенный — нет
  CHECK(seen.at("11111111.IMG").first == 100);
  CHECK(seen.at("22222222.IMG").first == 4097);
  CHECK(seen.at("44444444.IMG.$$$").first == 1);           // недописанный — виден: приложение удалит
  CHECK((seen.at("11111111.IMG").second >> 25) >= 40);       // время FAT — год от 1980, не ноль
  CHECK(c.list("LISTAPP", "NOPE", [](void*, const char*, uint32_t, uint32_t) {}, nullptr) == AppCacheFiles::kNotFound);
  // 0.1.193: open без stat — папка не открывается как файл, длина файла — от fseek к концу
  void* r = nullptr;
  CHECK(c.open("LISTAPP", "IMAGES/SUBDIR", AppCacheFiles::kRead, &r, &size) == AppCacheFiles::kNotFound);
  CHECK(r == nullptr);
  CHECK(c.open("LISTAPP", "IMAGES/22222222.IMG", AppCacheFiles::kRead, &r, &size) == AppCacheFiles::kOk);
  CHECK(size == 4097);
  CHECK(c.close(r, false) == AppCacheFiles::kOk);
  CHECK(c.remove("LISTAPP", "IMAGES/55555555.IMG") == AppCacheFiles::kNotFound);
  CHECK(c.remove("LISTAPP", "IMAGES/44444444.IMG.$$$") == AppCacheFiles::kOk);
  printf("ok list_reports_files\n");
}

void bad_names_are_refused() {
  AppCacheFiles c(g_root.c_str());
  const char* bad[] = {"", "/abs.img", "..", "../x.img", "IMAGES/../../x", "a\\b", "IMAGES/./x", "IMAGES//x",
                       "x/", "a b", "имя", "A/B/C/D/E", "123456789012345678901234567890123",
                       "IMAGES/x?.img", "C:x"};
  for (const char* name : bad) {
    void* f = nullptr;
    uint32_t size = 0;
    if (c.open("TSAFARI", name, AppCacheFiles::kWrite, &f, &size) != AppCacheFiles::kError) {
      printf("FAIL bad name accepted: %s\n", name);
      exit(1);
    }
    CHECK(!AppCacheFiles::validName(name));
  }
  CHECK(AppCacheFiles::validName("A/B/C/D.$$$"));
  CHECK(AppCacheFiles::validName("IMAGES/0K3F9QAB.IMG.$$$"));
  void* f = nullptr;
  uint32_t size = 0;
  CHECK(c.open("BAD/APP", "x.img", AppCacheFiles::kWrite, &f, &size) == AppCacheFiles::kError);
  CHECK(c.open("TOOLONGAPP", "x.img", AppCacheFiles::kWrite, &f, &size) == AppCacheFiles::kError);
  CHECK(c.open("", "x.img", AppCacheFiles::kWrite, &f, &size) == AppCacheFiles::kError);
  printf("ok bad_names_are_refused\n");
}

void handles_run_out() {
  AppCacheFiles c(g_root.c_str());
  writeFile(c, "TSAFARI", "H.BIN", pattern(10, 1), true);
  void* f[AppCacheFiles::kMaxOpen + 1] = {};
  uint32_t size = 0;
  for (size_t i = 0; i < AppCacheFiles::kMaxOpen; ++i) {
    CHECK(c.open("TSAFARI", "H.BIN", AppCacheFiles::kRead, &f[i], &size) == AppCacheFiles::kOk);
  }
  CHECK(c.open("TSAFARI", "H.BIN", AppCacheFiles::kRead, &f[AppCacheFiles::kMaxOpen], &size) == AppCacheFiles::kError);
  CHECK(c.remove("TSAFARI", "H.BIN") == AppCacheFiles::kError);   // открыт — не удаляется
  CHECK(c.close(f[1], true) == AppCacheFiles::kOk);
  CHECK(c.close(f[1], true) == AppCacheFiles::kError);            // второй раз — нет такого
  CHECK(c.open("TSAFARI", "H.BIN", AppCacheFiles::kRead, &f[1], &size) == AppCacheFiles::kOk);
  c.closeAll();
  uint32_t got = 0;
  uint8_t byte = 0;
  CHECK(c.read(f[0], 0, &byte, 1, &got) == AppCacheFiles::kError);   // после closeAll — нет
  CHECK(c.remove("TSAFARI", "H.BIN") == AppCacheFiles::kOk);
  CHECK(c.remove("TSAFARI", "H.BIN") == AppCacheFiles::kNotFound);
  printf("ok handles_run_out\n");
}

void volume_change_closes_handles() {
  AppCacheFiles c(g_root.c_str());
  writeFile(c, "TSAFARI", "V.BIN", pattern(100, 1), true);
  void* r = nullptr;
  void* w = nullptr;
  uint32_t size = 0, got = 0;
  CHECK(c.open("TSAFARI", "V.BIN", AppCacheFiles::kRead, &r, &size) == AppCacheFiles::kOk);
  CHECK(c.open("TSAFARI", "W.BIN", AppCacheFiles::kWrite, &w, &size) == AppCacheFiles::kOk);
  CHECK(c.write(w, "abc", 3) == AppCacheFiles::kOk);
  c.setVolume(0);                                           // флешку вынули
  uint8_t buf[4];
  CHECK(c.read(r, 0, buf, 4, &got) == AppCacheFiles::kError);
  CHECK(c.open("TSAFARI", "V.BIN", AppCacheFiles::kRead, &r, &size) == AppCacheFiles::kNotFound);
  CHECK(c.list("TSAFARI", "", [](void*, const char*, uint32_t, uint32_t) {}, nullptr) == AppCacheFiles::kNotFound);
  c.setVolume(2);                                           // вставили снова
  CHECK(!exists(pathOf("TSAFARI", "W.BIN.$$$")));          // недописанное — прочь
  CHECK(!exists(pathOf("TSAFARI", "W.BIN")));
  CHECK(c.close(w, true) == AppCacheFiles::kError);
  CHECK(readFile(c, "TSAFARI", "V.BIN") == pattern(100, 1));
  printf("ok volume_change_closes_handles\n");
}

void close_all_drops_writes() {
  AppCacheFiles c(g_root.c_str());
  void* w = nullptr;
  uint32_t size = 0;
  CHECK(c.open("TSAFARI", "IMAGES/CLOSEALL.IMG", AppCacheFiles::kWrite, &w, &size) == AppCacheFiles::kOk);
  CHECK(c.write(w, "abc", 3) == AppCacheFiles::kOk);
  c.closeAll();                                             // выгрузка приложения
  CHECK(!exists(pathOf("TSAFARI", "IMAGES/CLOSEALL.IMG")));
  CHECK(!exists(pathOf("TSAFARI", "IMAGES/CLOSEALL.IMG.$$$")));
  printf("ok close_all_drops_writes\n");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: app_cache_files_host <root>\n");
    return 2;
  }
  g_root = argv[1];
  for (char& ch : g_root) {
    if (ch == '\\') {
      ch = '/';
    }
  }
  write_then_read();
  aborted_write_keeps_old();
  interleaved_write_and_read();
  list_reports_files();
  bad_names_are_refused();
  handles_run_out();
  volume_change_closes_handles();
  close_all_drops_writes();
  return 0;
}
