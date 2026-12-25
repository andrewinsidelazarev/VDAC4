// Онлайн-обновление на карту Tang целиком (0.1.198): настоящая FatFs прошивки поверх драйвера
// src/sd_bridge_card.cpp, а под ним — модель моста и карты (sd_card_model.hpp).
//
// Повод — 25.12.2026: карты SDHC 16 и 32 ГБ читались, но обновление портило на них файлы, а старая карта
// 2 ГБ работала. Причина в коде: драйвер ждал занятую карту ~0,43 с, слал «стоп» серии карте, которая его не
// слышала, и та оставалась посреди серии. Здесь карта время от времени пишет свою flash до 4 с, а в других
// прогонах — теряет питание посреди обновления. Шаги с файлами — как в Vdac4BoardEsp::tangSdWrite:
// запись рядом, чтение обратно, прежний файл в сторону, новый на его место.
// После каждого прогона том монтируется заново и сверяется целиком. Печатает «ТЕСТ ПРОЙДЕН».
#include <stdlib.h>

#include <random>
#include <set>
#include <string>

#include "sd_card_model.hpp"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "diskio.h"
#include "ff.h"

namespace {

int failures = 0;
#define CHECK(cond, ...)                                  \
  do {                                                    \
    if (!(cond)) {                                        \
      ++failures;                                         \
      printf("ОШИБКА :%d: ", __LINE__);                   \
      printf(__VA_ARGS__);                                \
      printf("\n");                                       \
    }                                                     \
  } while (0)

SdBridgeCard* g_sd = nullptr;
std::set<uint32_t> g_asked;        // секторы, которые FatFs просила записать

}  // namespace

// Те же функции, что в tang_sd.cpp
extern "C" DSTATUS disk_initialize(BYTE) { return g_sd != nullptr && g_sd->ready() ? 0 : STA_NOINIT; }
extern "C" DSTATUS disk_status(BYTE pdrv) { return disk_initialize(pdrv); }
extern "C" DRESULT disk_read(BYTE, BYTE* data, LBA_t sector, UINT count) {
  return g_sd->read(static_cast<uint32_t>(sector), data, count) ? RES_OK : RES_ERROR;
}
extern "C" DRESULT disk_write(BYTE, const BYTE* data, LBA_t sector, UINT count) {
  for (UINT i = 0; i < count; ++i) g_asked.insert(static_cast<uint32_t>(sector) + i);
  return g_sd->write(static_cast<uint32_t>(sector), data, count) ? RES_OK : RES_ERROR;
}
extern "C" DRESULT disk_ioctl(BYTE, BYTE command, void* out) {
  switch (command) {
    case CTRL_SYNC: return g_sd->flush() ? RES_OK : RES_ERROR;
    case GET_SECTOR_COUNT: *static_cast<LBA_t*>(out) = g_sd->sectors(); return RES_OK;
    case GET_SECTOR_SIZE: *static_cast<WORD*>(out) = 512; return RES_OK;
    case GET_BLOCK_SIZE: *static_cast<DWORD*>(out) = 1; return RES_OK;
    default: return RES_PARERR;
  }
}
extern "C" PARTITION VolToPart[FF_VOLUMES] = {{0, 0}, {1, 0}};
extern "C" DWORD get_fattime(void) { return (46UL << 25) | (12UL << 21) | (25UL << 16); }
extern "C" void* ff_memalloc(UINT size) { return malloc(size); }
extern "C" void ff_memfree(void* block) { free(block); }
extern "C" int ff_mutex_create(int) { return 1; }
extern "C" void ff_mutex_delete(int) {}
extern "C" int ff_mutex_take(int) { return 1; }
extern "C" void ff_mutex_give(int) {}

namespace {

using Bytes = std::vector<uint8_t>;

Bytes content(uint32_t seed, uint32_t size) {
  std::mt19937 rnd(seed);
  Bytes out(size);
  for (auto& b : out) b = static_cast<uint8_t>(rnd() >> 7);
  return out;
}

// Файл целиком; отказ чтения — пусто и false
bool load(const std::string& path, Bytes& out) {
  out.clear();
  FIL f = {};
  if (f_open(&f, path.c_str(), FA_READ) != FR_OK) return false;
  out.resize(static_cast<size_t>(f_size(&f)));
  UINT got = 0;
  bool ok = true;
  for (size_t at = 0; ok && at < out.size(); at += got) {
    const UINT want = static_cast<UINT>(out.size() - at < 4096 ? out.size() - at : 4096);
    ok = f_read(&f, out.data() + at, want, &got) == FR_OK && got == want;
  }
  f_close(&f);
  return ok;
}

bool there(const std::string& path) {
  FILINFO info = {};
  return f_stat(path.c_str(), &info) == FR_OK;
}

// Как Vdac4BoardEsp::tangSdWrite; nullptr — записан
const char* update(const std::string& full, const Bytes& data) {
  const std::string temp = full + ".tmp", old = full + ".zifi-old";
  if (!there(full) && there(old)) f_rename(old.c_str(), full.c_str());
  const char* problem = nullptr;
  FIL f = {};
  if (f_open(&f, temp.c_str(), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return "cannot create the file";
  for (size_t at = 0; at < data.size() && problem == nullptr; at += 4096) {
    const UINT want = static_cast<UINT>(data.size() - at < 4096 ? data.size() - at : 4096);
    UINT put = 0;
    if (f_write(&f, data.data() + at, want, &put) != FR_OK || put != want) problem = "write failed";
  }
  if (f_close(&f) != FR_OK && problem == nullptr) problem = "write failed (close)";
  Bytes back;
  if (problem == nullptr && (!load(temp, back) || back != data)) problem = "read-back does not match";
  if (problem == nullptr) {
    const bool had = there(full);
    if (had) f_unlink(old.c_str());
    if (had && f_rename(full.c_str(), old.c_str()) != FR_OK) {
      problem = "cannot set the previous file aside";
    } else if (f_rename(temp.c_str(), full.c_str()) != FR_OK) {
      if (had) f_rename(old.c_str(), full.c_str());
      problem = "rename failed";
    } else if (!load(full, back) || back != data) {
      f_unlink(full.c_str());
      if (had) f_rename(old.c_str(), full.c_str());
      problem = "file differs after rename";
    } else if (had) {
      f_unlink(old.c_str());
    }
  }
  if (problem != nullptr) f_unlink(temp.c_str());
  return problem;
}

constexpr int kFiles = 10;
std::string nameOf(int i) { return "0:/CORES/CORE" + std::to_string(i) + ".BIN"; }

// Прогон: карта с прежними файлами, обновление всех, новая сборка тома и сверка. blink — перед какой по
// счёту операцией моста у карты пропадает питание (-1 — не пропадает). Сколько файлов не обновилось.
int run(const char* name, bool sdhc, BYTE format, bool pauses, int blink, uint32_t seed) {
  Card card;
  card.sdhc = sdhc;
  card.sectors = sdhc ? 262144 : 131072;          // 128 МБ FAT32 и 64 МБ FAT16 — структура та же
  reset(card);
  SdBridgeCard sd(io);
  g_sd = &sd;
  g_asked.clear();
  const char* e = sd.init();
  CHECK(e == nullptr, "%s: %s", name, e ? e : "");
  static BYTE work[4096];
  MKFS_PARM options = {};
  options.fmt = format;
  options.au_size = sdhc ? 1024 : 2048;
  options.n_fat = 2;               // как у карт с завода и после Windows
  static FATFS fs;
  fs = {};
  CHECK(f_mkfs("0:", &options, work, sizeof work) == FR_OK && f_mount(&fs, "0:", 1) == FR_OK, "%s: том не создан", name);
  CHECK(f_mkdir("0:/CORES") == FR_OK, "%s: папка", name);
  std::vector<Bytes> was(kFiles), now(kFiles);
  for (int i = 0; i < kFiles; ++i) {
    was[i] = content(seed + i, 30000 + 9000 * i);
    now[i] = content(seed + 100 + i, 34567 + 9001 * i);
    const char* p = update(nameOf(i), was[i]);
    CHECK(p == nullptr, "%s: прежний файл %d: %s", name, i, p ? p : "");
  }
  // отсюда — обновление
  std::mt19937 rnd(seed);
  int longOnes = 0;
  uint64_t longest = 0;
  if (pauses) {
    card.busyOf = [&](bool stop) -> uint64_t {
      if (rnd() % (stop ? 12 : 90) != 0) return 300000 + rnd() % 2000000;
      const uint64_t ns = 300000000ULL + rnd() % 3700000000ULL;      // 0,3…4 с
      ++longOnes;
      if (ns > longest) longest = ns;
      return ns;
    };
  }
  int left = blink;
  bridge.onOp = [&] { if (blink >= 0 && left-- == 0) card.reboot(); };
  int missed = 0;
  std::vector<bool> fresh(kFiles);
  for (int i = 0; i < kFiles; ++i) {
    const char* p = update(nameOf(i), now[i]);
    fresh[i] = p == nullptr;
    missed += p != nullptr;
    CHECK(blink >= 0 || p == nullptr, "%s: файл %d не обновлён: %s", name, i, p);
  }
  bridge.onOp = nullptr;
  card.busyOf = nullptr;
  CHECK(sd.flush() || blink >= 0, "%s: flush", name);
  CHECK(card.talkedBusy == 0, "%s: занятой карте послано %d байтов", name, card.talkedBusy);
  // том — заново, как после перезагрузки: всё берётся с карты
  f_mount(nullptr, "0:", 0);
  SdBridgeCard again(io);
  g_sd = &again;
  e = again.init();
  fs = {};
  CHECK(e == nullptr && f_mount(&fs, "0:", 1) == FR_OK, "%s: том не смонтирован заново", name);
  DWORD used = 1 + (format == FM_FAT32 ? 1 : 0);  // папка CORES и корень FAT32
  const DWORD cluster = fs.csize * 512UL;
  for (int i = 0; i < kFiles; ++i) {
    Bytes back;
    const bool ok = load(nameOf(i), back);
    // не обновился — на месте должен быть прежний файл целиком
    CHECK(ok && (back == now[i] || (!fresh[i] && back == was[i])), "%s: файл %d испорчен (%s, обновлён: %d)", name, i,
          ok ? "другое содержимое" : "не читается", int(fresh[i]));
    CHECK(fresh[i] || blink >= 0, "%s: файл %d", name, i);
    used += static_cast<DWORD>((back.size() + cluster - 1) / cluster);
  }
  for (uint32_t b : card.written) {
    if (g_asked.count(b) == 0) { CHECK(false, "%s: записан сектор %u, которого FatFs не просила", name, b); break; }
  }
  if (blink < 0) {
    // ничейных кластеров нет, обе таблицы FAT одинаковы
    const DWORD total = fs.n_fatent - 2;
    DWORD open = 0, value = 0;
    for (DWORD c = 2; c < fs.n_fatent; ++c) {
      const uint32_t per = format == FM_FAT32 ? 128 : 256;
      const uint8_t* s = card.block(static_cast<uint32_t>(fs.fatbase + c / per)).data();
      const uint8_t* p = s + (c % per) * (512 / per);
      value = format == FM_FAT32 ? (p[0] | p[1] << 8 | p[2] << 16 | (p[3] & 0x0F) << 24) : (p[0] | p[1] << 8);
      open += value == 0;
    }
    CHECK(total - open == used, "%s: занято кластеров %u, а файлам нужно %u", name, unsigned(total - open), unsigned(used));
    for (DWORD i = 0; i < fs.fsize; ++i) {
      if (card.block(uint32_t(fs.fatbase + i)) != card.block(uint32_t(fs.fatbase + fs.fsize + i))) {
        CHECK(false, "%s: таблицы FAT разошлись", name);
        break;
      }
    }
  }
  f_mount(nullptr, "0:", 0);
  if (blink < 0) {
    printf("%s: %d файлов обновлены; долгих пауз %d, самая длинная %.1f с; подключений заново %u\n", name, kFiles,
           longOnes, longest / 1e9, sd.revives());
  }
  return missed;
}

}  // namespace

int main() {
  run("SDHC, FAT32", true, FM_FAT32, false, -1, 1);
  run("SDSC, FAT16", false, FM_FAT, false, -1, 2);
  for (uint32_t seed = 10; seed < 16; ++seed) run("SDHC, FAT32, паузы", true, FM_FAT32, true, -1, seed);
  run("SDSC, FAT16, паузы", false, FM_FAT, true, -1, 20);
  // питание карты моргает посреди обновления: потерян может быть один файл, и на его месте — прежний
  int missed = 0, worst = 0, runs = 0;
  for (int at = 50; at < 60000; at += 2503) {
    const int m = run("питание моргнуло", true, FM_FAT32, false, at, 30 + at % 7);
    missed += m;
    ++runs;
    if (m > worst) worst = m;
  }
  CHECK(worst <= 1, "из-за одного сбоя питания не обновились %d файла", worst);
  printf("питание карты моргнуло в %d прогонах: не обновлено файлов %d (не больше %d за прогон), прежние целы\n", runs,
         missed, worst);
  printf("%s\n", failures ? "ТЕСТ НЕ ПРОЙДЕН" : "ТЕСТ ПРОЙДЕН");
  return failures ? 1 : 0;
}
