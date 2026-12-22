// Проверка драйвера microSD Tang (src/sd_bridge_card.cpp) на ПК: модель моста ядра TS-Config 1.30
// (fpga/vdac2/rtl/fb_sdspi.sv — регистры, буферы TX/RX, операции XFER, FILL, WAIT, READ, BUSY) и
// модель карты в режиме SPI (как tb/sd_card_model.sv: CMD0/8/9/12/16/17/18/24/25/55/58, ACMD41;
// SDHC — адрес блоками, SDSC — байтами). Помехи: искажённый байт в блоке (CRC16 не сходится), отказ
// записи, долгий ACMD41, карты нет, ядро без моста; запись регистра моста, пропавшая на LINK, и
// задача ESP, вытесненная сразу за командой моста (0.1.197, серия чтения CMD18).
// Печатает итоги сценариев и «ТЕСТ ПРОЙДЕН».
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <deque>
#include <map>
#include <vector>

#include "zifi/fat32_map.hpp"
#include "zifi/sd_bridge_card.hpp"

using zifi::SdBridgeCard;
using zifi::SdBridgeIo;

namespace {

int failures = 0;
#define CHECK(cond, ...)                                  \
  do {                                                    \
    if (!(cond)) {                                        \
      ++failures;                                         \
      printf("ОШИБКА %s:%d: ", __FILE__, __LINE__);       \
      printf(__VA_ARGS__);                                \
      printf("\n");                                       \
    }                                                     \
  } while (0)

// ---- карта ----
struct Card {
  bool present = true;
  bool sdhc = true;            // false — SDSC v1 (CMD8 недопустима, адрес байтами)
  uint32_t sectors = 131072;   // 64 МБ
  int acmd41Needed = 2;
  int nac = 40;
  int busy = 30;
  int corruptReads = 0;        // столько чтений подряд — с искажённым байтом
  int rejectWrites = 0;        // столько записей — ответ «ошибка CRC»
  std::map<uint32_t, std::vector<uint8_t>> blocks;
  std::deque<uint8_t> q;
  uint8_t cmd[6] = {};
  int cn = 0;
  bool idle = true, app = false;
  int acmd41 = 0;
  int wstate = 0, wn = 0;
  uint32_t wblk = 0;
  uint8_t wbuf[514] = {};
  bool cs = false;
  std::vector<uint32_t> readAddrs, writeAddrs;
  int multiWrites = 0;         // команд CMD25
  int multiBlocks = 0;         // блоков, принятых сериями
  int failMultiAt = -1;        // столько блоков серии принять, следующий — отказ
  int badCrc = 0;
  bool streaming = false;      // CMD18: блоки подряд, пока не придёт CMD12
  uint32_t sblk = 0;
  uint32_t badCrcBlock = UINT32_MAX;   // этот блок карта отдаёт с неверным CRC16
  std::vector<uint32_t> seriesAddrs;   // адреса команд CMD18
  std::map<uint32_t, int> corruptAt;   // блок — сколько раз подряд отдать его искажённым
  int stops = 0;               // команд CMD12, остановивших серию
  int deaf = 0;                // команд посреди серии, кроме CMD12: карта их не слышит
  int pastEnd = 0;             // сколько раз карта успела отдать маркер «блок за концом карты»
  bool ending = false;         // этот маркер — последний байт очереди

  std::vector<uint8_t>& block(uint32_t b) {
    auto& v = blocks[b];
    if (v.empty()) {
      v.resize(512);
      for (int i = 0; i < 512; ++i) v[i] = static_cast<uint8_t>(i * 7 + b * 13 + 5);
    }
    return v;
  }
  void push(uint8_t b) { q.push_back(b); }
  void pushBlock(uint32_t b) {
    for (int k = 0; k < nac; ++k) push(0xFF);
    if (b >= sectors) { push(0x08); ending = true; return; }
    push(0xFE);
    std::vector<uint8_t> d = block(b);
    uint16_t crc = zifi::sdCrc16(d.data(), 512);
    if (b == badCrcBlock) crc ^= 0x0100;
    spoil(b, d);
    for (int k = 0; k < 512; ++k) push(d[k]);
    push(crc >> 8); push(crc & 0xFF);
  }
  void spoil(uint32_t b, std::vector<uint8_t>& d) {
    auto it = corruptAt.find(b);
    if (it != corruptAt.end() && it->second > 0) { --it->second; d[200] ^= 0x04; }
  }
  uint8_t pop() {
    if (q.empty() && streaming) pushBlock(sblk++);
    if (q.empty()) return 0xFF;
    uint8_t b = q.front();
    q.pop_front();
    if (ending && q.empty()) { ending = streaming = false; ++pastEnd; }
    return b;
  }
  void exec() {
    const uint8_t idx = cmd[0] & 0x3F;
    const uint32_t arg = (uint32_t(cmd[1]) << 24) | (uint32_t(cmd[2]) << 16) | (uint32_t(cmd[3]) << 8) | cmd[4];
    if (zifi::sdCrc7(cmd, 5) != cmd[5]) ++badCrc;
    if (streaming && idx != 12) { ++deaf; return; }
    if (idx == 12) {                 // стоп потока: что карта не отдала — пропадает; байт мусора
      if (streaming) ++stops;
      ending = false;
      streaming = false;
      q.clear();
      push(0x3C);
    }
    push(0xFF);
    const bool wasApp = app;
    app = false;
    if (wasApp && idx == 41) {
      ++acmd41;
      if (acmd41 >= acmd41Needed) idle = false;
      push(idle ? 1 : 0);
      return;
    }
    switch (idx) {
      case 0: idle = true; acmd41 = 0; push(0x01); break;
      case 8:
        if (!sdhc) { push(0x05); break; }
        push(idle ? 1 : 0); push(0); push(0); push((arg >> 8) & 0x0F); push(arg & 0xFF);
        break;
      case 55: app = true; push(idle ? 1 : 0); break;
      case 58: push(idle ? 1 : 0); push(sdhc ? 0xC0 : 0x80); push(0xFF); push(0x80); push(0x00); break;
      case 16: push(idle ? 1 : 0); break;
      case 9: {
        uint8_t csd[16] = {};
        if (sdhc) {
          const uint32_t c = sectors / 1024 - 1;
          csd[0] = 0x40; csd[5] = 0x59; csd[7] = (c >> 16) & 0x3F; csd[8] = (c >> 8) & 0xFF; csd[9] = c & 0xFF;
        } else {
          // 2^(mult+2) · 2^READ_BL_LEN · (C_SIZE + 1) / 512: READ_BL_LEN 9, mult 7 → C_SIZE + 1 = sectors / 512
          const uint32_t c = sectors / 512 - 1;
          csd[0] = 0x00; csd[5] = 0x09; csd[6] = (c >> 10) & 3; csd[7] = (c >> 2) & 0xFF; csd[8] = (c & 3) << 6;
          csd[9] = 0x03; csd[10] = 0x80;
        }
        push(0x00);
        for (int k = 0; k < 4; ++k) push(0xFF);
        push(0xFE);
        for (int k = 0; k < 16; ++k) push(csd[k]);
        push(0); push(0);
        break;
      }
      case 17: {
        const uint32_t b = sdhc ? arg : arg / 512;
        readAddrs.push_back(arg);
        push(0x00);
        for (int k = 0; k < nac; ++k) push(0xFF);
        if (b >= sectors || (!sdhc && arg % 512)) { push(0x08); break; }
        push(0xFE);
        std::vector<uint8_t> d = block(b);
        const uint16_t crc = zifi::sdCrc16(d.data(), 512);
        if (corruptReads > 0) { --corruptReads; d[100] ^= 0x40; }
        spoil(b, d);
        for (int k = 0; k < 512; ++k) push(d[k]);
        push(crc >> 8); push(crc & 0xFF);
        break;
      }
      case 18:
        seriesAddrs.push_back(arg);
        push(0x00);
        streaming = true;
        sblk = sdhc ? arg : arg / 512;
        break;
      case 12:                       // дошла до конца карты — в ответе «ошибка адреса», но серию закрыла
        push(sblk > sectors ? 0x40 : 0x00);
        sblk = 0;
        for (int k = 0; k < 6; ++k) push(0x00);
        break;
      case 24:
        writeAddrs.push_back(arg);
        push(0x00);
        wstate = 1;
        wblk = sdhc ? arg : arg / 512;
        break;
      case 25:                       // серия: блоки за маркером 0xFC, конец — 0xFD
        writeAddrs.push_back(arg);
        ++multiWrites;
        push(0x00);
        wstate = 3;
        wblk = sdhc ? arg : arg / 512;
        break;
      default: push(0x04 | (idle ? 1 : 0)); break;
    }
  }
  void got(uint8_t b) {
    if (wstate == 1) {
      if (b == 0xFE) { wstate = 2; wn = 0; }
      return;
    }
    if (wstate == 3) {               // серия: ждём маркер блока либо «стоп»
      if (b == 0xFC) { wstate = 4; wn = 0; }
      if (b == 0xFD) {
        wstate = 0;
        push(0xFF);                  // байт паузы, затем занята
        for (int k = 0; k < busy; ++k) push(0x00);
      }
      return;
    }
    if (wstate == 4) {
      wbuf[wn++] = b;
      if (wn == 514) {
        wstate = 3;
        const uint16_t crc = uint16_t((wbuf[512] << 8) | wbuf[513]);
        if (crc != zifi::sdCrc16(wbuf, 512) || rejectWrites > 0 || multiBlocks == failMultiAt) {
          if (rejectWrites > 0) --rejectWrites;
          failMultiAt = -1;
          push(0xEB);
        } else {
          memcpy(block(wblk++).data(), wbuf, 512);
          ++multiBlocks;
          push(0xE5);
          for (int k = 0; k < busy; ++k) push(0x00);
        }
      }
      return;
    }
    if (wstate == 2) {
      wbuf[wn++] = b;
      if (wn == 514) {
        wstate = 0;
        const uint16_t crc = uint16_t((wbuf[512] << 8) | wbuf[513]);
        if (crc != zifi::sdCrc16(wbuf, 512) || rejectWrites > 0) {
          if (rejectWrites > 0) --rejectWrites;
          push(0xEB);
        } else {
          memcpy(block(wblk).data(), wbuf, 512);
          push(0xE5);
          for (int k = 0; k < busy; ++k) push(0x00);
        }
      }
      return;
    }
    if (cn == 0) {
      if ((b & 0xC0) == 0x40) { cmd[0] = b; cn = 1; }
    } else {
      cmd[cn++] = b;
      if (cn == 6) { cn = 0; exec(); }
    }
  }
  uint8_t exchange(uint8_t in) {
    if (!present || !cs) return 0xFF;
    const uint8_t out = pop();
    got(in);
    return out;
  }
};

// ---- мост ----
struct Bridge {
  bool exists = true;
  uint32_t clk10k = 7425;
  uint32_t div = 92, ptr = 0, blkLen = 514;
  bool csOn = false;
  uint32_t tx[512] = {}, rx[512] = {};
  uint8_t last = 0xFF;
  bool tmo = false;
  Card* card = nullptr;
  uint64_t sckCycles = 0;       // тактов SCK всего (для оценки времени)
  uint32_t linkOps = 0;
  // ядро видео 1.47: регистры с 0x110, TX 16 слов (окно 0x2000 по кругу), RX — 0x3000, STREAM
  bool video = false;
  uint32_t blocks = 0;
  bool crcBad = false;
  std::vector<uint8_t> streamed;   // байты потока STREAM — в медиа-FIFO
  // 0.1.139: операция «идёт» от записи CMD и выполняется на втором чтении SD_STAT (0.1.197: первое
  // застаёт мост занятым) — по TX, каким он стал к этому чтению. PTR и CMD, пока она идёт, мост не
  // принимает (как fb_sdspi), TX — принимает: кадр, записанный поверх передаваемого, испортил бы
  // блок. Место приёма блока портится сразу: читать его, пока мост в него пишет, нельзя. Но ESP
  // забирает блок вдвое быстрее, чем мост его пишет, и может успеть — тогда прежний блок цел (slow).
  bool pending = false;
  bool polled = false;             // SD_STAT этой операции уже читали: было «занят»
  uint32_t pendingCmd = 0;
  // Помехи LINK (0.1.197), по счёту: сколько записей PTR и CMD ещё пройдёт до пропавшей; сколько
  // операций — до той, что кончится раньше первого чтения SD_STAT (задачу ESP вытеснили)
  int loseWrite = -1, hurry = -1;
  bool slow = false;
  int ctrlBusy = 0;                // скорость или CS сменили посреди операции
  bool lost() { return loseWrite >= 0 && loseWrite-- == 0; }

  uint8_t xchg(uint8_t b) {
    card->cs = csOn;
    sckCycles += 8;
    return card->exchange(b);
  }
  void run(uint32_t v) {
    const uint32_t kind = (v >> 20) & 7, n = v & 0xFFFFF;
    tmo = false;
    crcBad = false;
    if (n == 0 || (kind == 5 && (!video || blocks == 0))) { tmo = kind >= 2; return; }
    if (kind == 5) {
      // STREAM: блоки — ожидание маркера, blkLen байтов; все, кроме двух последних (CRC), — в поток
      uint32_t wait = n;
      while (blocks) {
        uint32_t i = 0;
        uint8_t r = 0xFF;
        for (; i < wait && (r = xchg(0xFF)) == 0xFF; ++i) {}
        last = r;
        if (i == wait) { tmo = true; return; }
        if (r != 0xFE) return;                       // маркер ошибки
        std::vector<uint8_t> b(blkLen);
        for (uint32_t k = 0; k < blkLen; ++k) b[k] = xchg(0xFF);
        streamed.insert(streamed.end(), b.begin(), b.end() - 2);
        if (zifi::sdCrc16(b.data(), blkLen - 2) != uint16_t((b[blkLen - 2] << 8) | b[blkLen - 1])) crcBad = true;
        --blocks;
        wait = 0x100000;
      }
      return;
    }
    auto store = [&](uint32_t i, uint8_t b) {
      uint32_t& w = rx[(ptr + i / 4) & 511];
      const int sh = 24 - 8 * int(i % 4);
      if (i % 4 == 0) w = 0xFFFFFFFF;
      w = (w & ~(0xFFU << sh)) | (uint32_t(b) << sh);
    };
    if (kind == 0 || kind == 1) {
      for (uint32_t i = 0; i < n; ++i) {
        const uint8_t t = kind == 0 ? uint8_t(tx[(ptr + i / 4) & 511] >> (24 - 8 * (i % 4))) : 0xFF;
        const uint8_t r = xchg(t);
        store(i, r);
        last = r;
      }
      return;
    }
    for (uint32_t i = 0; i < n; ++i) {
      const uint8_t r = xchg(0xFF);
      last = r;
      const bool met = kind == 4 ? r == 0xFF : r != 0xFF;
      if (!met) continue;
      if (kind == 3 && r == 0xFE && blkLen) {
        for (uint32_t k = 0; k < blkLen; ++k) store(k, xchg(0xFF));
      }
      return;
    }
    tmo = true;
  }
  uint32_t stat() const {
    return exists ? (0x5D01U << 16) | (uint32_t(last) << 8) | (crcBad ? 4 : 0) | (tmo ? 2 : 0) : 0;
  }
};

Bridge bridge;
uint32_t fakeMs = 0;

bool ioRead(void*, uint32_t a, uint32_t* w, size_t n) {
  ++bridge.linkOps;
  ++fakeMs;                     // грубо: по мс на обмен — таймауты драйвера срабатывают
  if (n > 16) return false;
  const uint32_t base = bridge.video ? 0x110 : 0x100, rx = bridge.video ? 0x3000 : 0x2000;
  for (size_t i = 0; i < n; ++i, a += 4) {
    if (a >= rx && a < rx + 0x800) w[i] = bridge.exists ? bridge.rx[(a - rx) / 4 % 512] : 0;
    else if (a == base) w[i] = bridge.exists ? (bridge.clk10k << 16) | (bridge.csOn ? 0x100 : 0) | bridge.div : 0;
    else if (a == base + 4) w[i] = bridge.exists ? (bridge.blkLen << 16) | bridge.ptr : 0;
    else if (a == base + 8) {
      const bool rush = bridge.pending && !bridge.polled && bridge.hurry >= 0 && bridge.hurry-- == 0;
      if (bridge.pending && !bridge.polled && !rush) {
        bridge.polled = true;
        w[i] = bridge.stat() | 1;
        continue;
      }
      if (bridge.pending) { bridge.pending = false; bridge.run(bridge.pendingCmd); }
      w[i] = bridge.stat();
    }
    else w[i] = bridge.video && a == 0x108 ? 0x5D01FFFF : 0;   // ядро видео: там часы звука, не мост
  }
  return true;
}

bool ioWrite(void*, uint32_t a, const uint32_t* w, size_t n) {
  ++bridge.linkOps;
  ++fakeMs;
  if (n > 16) return false;
  const uint32_t base = bridge.video ? 0x110 : 0x100;
  for (size_t i = 0; i < n; ++i, a += 4) {
    if (!bridge.exists) continue;
    if (a >= 0x2000 && a < 0x2800) bridge.tx[((a - 0x2000) / 4) & (bridge.video ? 15 : 511)] = w[i];
    else if (a == base) { bridge.ctrlBusy += bridge.pending; bridge.div = w[i] & 0xFF; bridge.csOn = (w[i] >> 8) & 1; bridge.card->cs = bridge.csOn; }
    else if (a == base + 4) {
      if (!bridge.pending && !bridge.lost()) { bridge.ptr = w[i] & 0x1FF; bridge.blkLen = (w[i] >> 16) & 0x7FF; }
    }
    else if (a == base + 8) {
      if (!bridge.pending && !bridge.lost()) {
        bridge.pending = true;
        bridge.polled = false;
        bridge.pendingCmd = w[i];
        if (((w[i] >> 20) & 7) == 3 && !bridge.slow) {
          for (uint32_t k = 0; k < (bridge.blkLen + 3) / 4; ++k) bridge.rx[(bridge.ptr + k) & 511] = 0xDEADBEEF;
        }
      }
    }
    else if (bridge.video && a == 0x11C) bridge.blocks = w[i] & 0xFFF;
  }
  return true;
}

uint32_t nowMs(void*) { return fakeMs; }

const SdBridgeIo io = {nullptr, ioRead, ioWrite, nowMs};

void reset(Card& c) {
  bridge = Bridge();
  bridge.card = &c;
  fakeMs = 0;
}

void pattern(uint8_t* d, uint32_t n, uint32_t seed) {
  for (uint32_t i = 0; i < n; ++i) d[i] = uint8_t((i * 31 + seed * 17) ^ (i >> 8));
}

}  // namespace

int main() {
  // CRC7 команд: CMD0 — 0x95, CMD8(0x1AA) — 0x87
  {
    const uint8_t c0[5] = {0x40, 0, 0, 0, 0}, c8[5] = {0x48, 0, 0, 1, 0xAA};
    CHECK(zifi::sdCrc7(c0, 5) == 0x95, "CRC7 CMD0 %02X", zifi::sdCrc7(c0, 5));
    CHECK(zifi::sdCrc7(c8, 5) == 0x87, "CRC7 CMD8 %02X", zifi::sdCrc7(c8, 5));
  }

  // CRC16 блока SD: 512 байтов 0xFF — 0x7FA1 (пример спецификации SD); таблица (0.1.139) = побитный
  {
    static uint8_t ff[512];
    memset(ff, 0xFF, sizeof ff);
    CHECK(zifi::sdCrc16(ff, 512) == 0x7FA1, "CRC16 512 x 0xFF: %04X", zifi::sdCrc16(ff, 512));
    static uint8_t d[4096];
    pattern(d, sizeof d, 3);
    const size_t sizes[] = {0, 1, 2, 511, 512, 4096};
    for (size_t n : sizes) {
      uint16_t ref = 0;
      for (size_t i = 0; i < n; ++i) {
        ref ^= static_cast<uint16_t>(d[i] << 8);
        for (int b = 0; b < 8; ++b) ref = (ref & 0x8000) ? uint16_t((ref << 1) ^ 0x1021) : uint16_t(ref << 1);
      }
      CHECK(zifi::sdCrc16(d, n) == ref, "CRC16 %u байтов: %04X, ждали %04X", unsigned(n), zifi::sdCrc16(d, n), ref);
    }
  }

  // 1. SDHC: инициализация, объём, быстрый SCK, чтение и запись, адреса блоками
  {
    Card card;
    reset(card);
    SdBridgeCard sd(io);
    const char* e = sd.init();
    CHECK(e == nullptr, "SDHC init: %s", e ? e : "");
    CHECK(sd.highCapacity(), "SDHC не распознана");
    CHECK(sd.sectors() == card.sectors, "объём %u, ждали %u", sd.sectors(), card.sectors);
    CHECK(bridge.div == 1, "быстрый делитель %u (ждали 1: 74,25 МГц / 4 = 18,6 МГц)", bridge.div);
    CHECK(sd.sckKhz() == 18562, "SCK %u кГц", sd.sckKhz());
    CHECK(card.badCrc == 0, "команд с неверным CRC7: %d", card.badCrc);
    static uint8_t buf[8 * 512], back[8 * 512];
    CHECK(sd.read(100, buf, 4), "чтение 4 блоков");
    bool same = true;
    for (int b = 0; b < 4; ++b) same = same && memcmp(buf + 512 * b, card.block(100 + b).data(), 512) == 0;
    CHECK(same, "прочитано не то");
    CHECK(card.seriesAddrs.size() == 1 && card.seriesAddrs[0] == 100 && card.readAddrs.empty(),
          "4 блока — одна серия CMD18 с блока 100 (%zu серий, %zu CMD17)", card.seriesAddrs.size(), card.readAddrs.size());
    pattern(buf, sizeof buf, 1);
    const uint32_t ops0 = bridge.linkOps;
    const uint64_t sck0 = bridge.sckCycles;
    CHECK(sd.write(2000, buf, 8), "запись 8 блоков");
    const uint32_t opsW = bridge.linkOps - ops0;
    CHECK(sd.read(2000, back, 8) && memcmp(buf, back, sizeof buf) == 0, "записанное не читается");
    const uint32_t opsR = bridge.linkOps - ops0 - opsW;
    printf("SDHC 64 МБ: init за %u обменов LINK; блок: запись — %u обменов, чтение — %u; SCK на блок чтения ~%llu тактов\n",
           ops0, opsW / 8, opsR / 8, static_cast<unsigned long long>((bridge.sckCycles - sck0) / 16));
    CHECK(card.writeAddrs.back() == 2000, "SDHC: адрес серии %u", card.writeAddrs.back());
    CHECK(card.multiWrites == 1 && card.multiBlocks == 8, "8 блоков — одна серия CMD25 (%d серий, %d блоков)",
          card.multiWrites, card.multiBlocks);
    // серия с отказом посреди: остаток — по одному блоку, данные целы
    static uint8_t big[20 * 512];
    pattern(big, sizeof big, 9);
    card.multiBlocks = 0;
    card.multiWrites = 0;
    CHECK(sd.write(3000, big, 20), "серия 20 блоков");
    static uint8_t bigBack[20 * 512];
    CHECK(sd.read(3000, bigBack, 20) && memcmp(big, bigBack, sizeof big) == 0, "серия 20 блоков не читается");
    CHECK(card.multiWrites == 1 && card.multiBlocks == 20, "20 блоков — одна серия (%d, %d)", card.multiWrites,
          card.multiBlocks);
    pattern(big, sizeof big, 11);
    card.multiBlocks = 0;
    card.multiWrites = 0;
    card.failMultiAt = 5;            // шестой блок серии карта не примет
    CHECK(sd.write(4000, big, 20), "серия с отказом посреди");
    CHECK(sd.read(4000, bigBack, 20) && memcmp(big, bigBack, sizeof big) == 0, "после отказа серии данные не те");
    CHECK(card.multiBlocks == 5, "серия до отказа: %d блоков", card.multiBlocks);
    // 0.1.138: запись подряд продолжает открытую серию; не подряд, чтение и flush её закрывают
    pattern(big, sizeof big, 13);
    card.multiBlocks = 0;
    card.multiWrites = 0;
    CHECK(sd.write(5000, big, 8) && sd.write(5008, big + 8 * 512, 8) && sd.write(5016, big + 16 * 512, 1),
          "запись подряд тремя вызовами");
    CHECK(card.multiWrites == 1 && card.multiBlocks == 17, "подряд — одна серия (%d серий, %d блоков)",
          card.multiWrites, card.multiBlocks);
    CHECK(sd.write(6000, big, 2), "запись не подряд");
    CHECK(card.multiWrites == 2, "не подряд — новая серия (%d)", card.multiWrites);
    CHECK(sd.flush(), "flush");
    CHECK(sd.read(5000, bigBack, 17) && memcmp(big, bigBack, 17 * 512) == 0, "серия тремя вызовами не читается");
    CHECK(sd.read(6000, bigBack, 2) && memcmp(big, bigBack, 2 * 512) == 0, "вторая серия не читается");
    CHECK(sd.write(7000, big, 4), "серия перед чтением");
    CHECK(sd.read(7000, bigBack, 4) && memcmp(big, bigBack, 4 * 512) == 0, "чтение сразу за открытой серией");
    CHECK(!sd.writing(), "чтение не закрыло серию");
    // ESP перезапустился посреди серии: новый init() закрывает её маркером «стоп», карта отвечает
    CHECK(sd.write(8000, big, 8) && sd.writing(), "серия перед перезапуском");
    {
      SdBridgeCard again(io);
      const char* re = again.init();
      CHECK(re == nullptr, "init посреди открытой серии: %s", re ? re : "");
      CHECK(again.read(8000, bigBack, 8) && memcmp(big, bigBack, 8 * 512) == 0, "серия до перезапуска не читается");
    }
    CHECK(sd.init() == nullptr, "init после перезапуска");
    sd.release();
    CHECK(!bridge.csOn, "release: CS остался активным");
  }

  // 1б. Серия чтения CMD18 (0.1.197)
  {
    Card card;
    reset(card);
    SdBridgeCard sd(io);
    CHECK(sd.init() == nullptr, "init");
    static uint8_t buf[64 * 512];
    auto good = [&](uint32_t lba, uint32_t n) {
      for (uint32_t b = 0; b < n; ++b) if (memcmp(buf + 512 * b, card.block(lba + b).data(), 512) != 0) return false;
      return true;
    };
    auto series = [&] { return card.seriesAddrs.size(); };
    auto singles = [&] { return card.readAddrs.size(); };

    // по одному блоку подряд: первый — CMD17, со второго — одна серия на все вызовы
    bool ok = true;
    for (uint32_t b = 0; b < 40 && ok; ++b) ok = sd.read(200 + b, buf, 1) && good(200 + b, 1);
    CHECK(ok, "по блоку подряд: данные не те");
    CHECK(series() == 1 && singles() == 1 && sd.reading(), "по блоку подряд: серий %zu, CMD17 %zu", series(), singles());
    // вразброс по одному блоку — без серий, прежняя закрыта
    for (uint32_t b : {900u, 17u, 5000u, 18u}) CHECK(sd.read(b, buf, 1) && good(b, 1), "вразброс: блок %u", b);
    CHECK(series() == 1 && singles() == 5 && !card.streaming, "вразброс: серий %zu, CMD17 %zu", series(), singles());
    // несколько блоков за вызов: подряд — одна серия, не подряд — новая
    CHECK(sd.read(600, buf, 16) && good(600, 16) && sd.read(616, buf, 64) && good(616, 64), "два вызова подряд");
    CHECK(series() == 2, "два вызова подряд: серий %zu", series());
    CHECK(sd.read(700, buf, 8) && good(700, 8) && sd.read(300, buf, 8) && good(300, 8), "не подряд");
    CHECK(series() == 4 && card.stops == 3, "не подряд: серий %zu, остановок %d", series(), card.stops);
    // блок, который мост принял заранее, тем временем переписали: читается новый
    CHECK(sd.read(308, buf, 2) && sd.reading(), "подряд перед записью");
    static uint8_t fresh[512];
    pattern(fresh, 512, 77);
    CHECK(sd.write(310, fresh, 1) && !sd.reading(), "запись посреди серии чтения");
    CHECK(sd.read(310, buf, 1) && memcmp(buf, fresh, 512) == 0, "прочитан старый блок, принятый до записи");
    CHECK(card.deaf == 0, "посреди серии карте ушло команд, кроме CMD12: %d", card.deaf);
    CHECK(sd.crcRetries() == 0 && sd.readBreaks() == 0, "без помех: повторов %u, обрывов %u", sd.crcRetries(), sd.readBreaks());

    // искажённый блок посреди серии: он — CMD17, дальше снова серия
    card.corruptAt[1003] = 1;
    const size_t s0 = series(), r0 = singles();
    CHECK(sd.read(1000, buf, 12) && good(1000, 12), "сбой CRC посреди серии: данные не те");
    CHECK(series() == s0 + 2 && singles() == r0 + 1 && sd.readBreaks() == 1, "сбой CRC: серий %zu, CMD17 %zu, обрывов %u",
          series() - s0, singles() - r0, sd.readBreaks());
    card.corruptAt[1012] = 4;                 // подряд, и блок не читается никак: серия и три CMD17
    CHECK(!sd.read(1012, buf, 4), "четыре сбоя CRC подряд — должна быть ошибка");
    CHECK(sd.read(1012, buf, 4) && good(1012, 4), "после ошибки чтение снова идёт");

    // конец карты: дальше последнего блока серия не заглядывает
    CHECK(sd.read(card.sectors - 9, buf, 4) && good(card.sectors - 9, 4), "у конца карты");
    for (uint32_t b = card.sectors - 5; b < card.sectors; ++b) CHECK(sd.read(b, buf, 1) && good(b, 1), "у конца карты: %u", b);
    CHECK(card.pastEnd == 0 && !card.streaming, "за концом карты просили блоков: %d", card.pastEnd);
    CHECK(!sd.read(card.sectors, buf, 1) && !sd.read(card.sectors - 1, buf, 2), "за концом карты — должна быть ошибка");
    CHECK(sd.read(3, buf, 4) && good(3, 4), "после конца карты чтение идёт");

    // сколько стоит блок подряд: тактов SCK и обменов LINK
    CHECK(sd.read(20000, buf, 1), "замер");
    const uint32_t ops = bridge.linkOps;
    const uint64_t sck = bridge.sckCycles;
    for (uint32_t i = 0; i < 8; ++i) CHECK(sd.read(20001 + 64 * i, buf, 64), "замер");
    printf("серия CMD18: блок — %.1f обмена LINK, %.0f тактов SCK\n", (bridge.linkOps - ops) / 512.0,
           double(bridge.sckCycles - sck) / 512);
    CHECK(sd.init() == nullptr, "init посреди своей серии");
    CHECK(sd.read(40, buf, 4) && good(40, 4) && card.streaming, "чтение после init");
    sd.release();
    CHECK(!card.streaming && !bridge.csOn, "release не закрыл серию чтения");
  }

  // 1в. ESP перезапустился посреди серии чтения: мост ещё принимает блок, карта шлёт дальше
  for (int zero = 0; zero < 2; ++zero) {
    Card card;
    reset(card);
    static uint8_t buf[8 * 512];
    if (zero) for (uint32_t b = 50; b < 80; ++b) card.block(b).assign(512, 0);   // в данных нет 0xFF
    SdBridgeCard sd(io);
    CHECK(sd.init() == nullptr && sd.read(50, buf, 1) && sd.read(51, buf, 4) && card.streaming, "серия перед перезапуском");
    CHECK(bridge.pending, "мост не принимает следующий блок заранее");
    bridge.polled = false;                    // он только начал: первое же чтение SD_STAT — «занят»
    SdBridgeCard again(io);
    const char* e = again.init();
    CHECK(e == nullptr, "init посреди серии чтения: %s", e ? e : "");
    CHECK(bridge.ctrlBusy == 0, "init сменил скорость или CS, пока мост принимал блок");
    CHECK(card.deaf == 0 && card.stops == 1, "карта посреди серии не слышала команд: %d", card.deaf);
    CHECK(again.read(60, buf, 8) && memcmp(buf, card.block(60).data(), 512) == 0, "чтение после перезапуска");
  }

  // 1г. Запись PTR или CMD пропала на LINK, либо задачу вытеснили сразу за командой моста — по
  // очереди на каждом шаге чтения. Блок может прочитаться не с первого раза, но чужим быть не может.
  {
    static uint8_t buf[12 * 512];
    const char* const names[] = {"пропавшая запись", "вытеснение", "пропавшая запись, мост отстаёт"};
    int hits = 0;
    for (int kind = 0; kind < 3; ++kind) {
      for (int step = 0; step < 90; ++step) {
        Card card;
        reset(card);
        SdBridgeCard sd(io);
        CHECK(sd.init() == nullptr && sd.read(99, buf, 1), "init");
        bridge.slow = kind == 2;
        (kind == 1 ? bridge.hurry : bridge.loseWrite) = step;
        bool ok = sd.read(100, buf, 5) && sd.read(105, buf + 5 * 512, 1) && sd.read(106, buf + 6 * 512, 6);
        if ((kind == 1 ? bridge.hurry : bridge.loseWrite) < 0) ++hits;
        bridge.hurry = bridge.loseWrite = -1;
        CHECK(ok, "%s, шаг %d: чтение отказало", names[kind], step);
        for (uint32_t b = 0; ok && b < 12; ++b) {
          CHECK(memcmp(buf + 512 * b, card.block(100 + b).data(), 512) == 0, "%s, шаг %d: блок %u чужой", names[kind],
                step, 100 + b);
        }
      }
    }
    printf("помехи LINK: %d шагов, чужих блоков нет\n", hits);
    CHECK(hits > 60, "помехи не дошли до чтения: %d", hits);
  }

  // 1д. Случайные чтения и записи вперемешку, с искажёнными блоками, против образа в памяти
  {
    Card card;
    card.sectors = 1024;
    reset(card);
    SdBridgeCard sd(io);
    CHECK(sd.init() == nullptr, "init");
    std::vector<uint8_t> image(1024 * 512);
    for (uint32_t b = 0; b < 1024; ++b) memcpy(&image[512 * b], card.block(b).data(), 512);
    static uint8_t buf[24 * 512];
    uint32_t seed = 12345, lba = 0, blocks = 0;
    auto rnd = [&](uint32_t n) { seed = seed * 1103515245 + 12345; return (seed >> 16) % n; };
    int bad = 0;
    for (int i = 0; i < 20000 && !bad; ++i) {
      const uint32_t n = rnd(3) ? 1 : 1 + rnd(24);
      if (rnd(4) == 0 || lba + n > 1024) lba = rnd(1024 - n);   // чаще — подряд
      if (rnd(40) == 0) card.corruptAt[lba + rnd(n)] = 1;
      bridge.hurry = rnd(60) == 0 ? int(rnd(20)) : -1;
      if (rnd(5) == 0) {
        bridge.hurry = -1;
        pattern(buf, n * 512, seed);
        bad = !sd.write(lba, buf, n);
        memcpy(&image[512 * lba], buf, n * 512);
      } else {
        bad = !sd.read(lba, buf, n) || memcmp(&image[512 * lba], buf, n * 512) != 0;
      }
      blocks += n;
      if (bad) CHECK(false, "случайные обращения: шаг %d, блок %u, всего %u", i, lba, n);
      lba += n;
      if (rnd(300) == 0) sd.release(), sd.init();
    }
    CHECK(card.deaf == 0 && card.pastEnd == 0 && sd.errors() == 0, "случайные обращения: глухих команд %d, за концом %d, ошибок %u",
          card.deaf, card.pastEnd, sd.errors());
    sd.release();
    for (uint32_t b = 0; b < 1024; ++b) if (memcmp(&image[512 * b], card.block(b).data(), 512) != 0) ++bad;
    CHECK(!bad, "случайные обращения: на карте не то");
    printf("случайные обращения: 20000 вызовов, %u блоков, серий CMD18 %zu, CMD17 %zu, обрывов %u\n", blocks,
           card.seriesAddrs.size(), card.readAddrs.size(), sd.readBreaks());
  }

  // 2. Помехи: один искажённый блок — повтор; три подряд — ошибка
  {
    Card card;
    reset(card);
    SdBridgeCard sd(io);
    CHECK(sd.init() == nullptr, "init");
    static uint8_t buf[512];
    card.corruptReads = 1;
    CHECK(sd.read(7, buf, 1) && memcmp(buf, card.block(7).data(), 512) == 0, "чтение после одного сбоя CRC");
    CHECK(sd.crcRetries() == 1, "повторов %u", sd.crcRetries());
    card.corruptReads = 3;
    CHECK(!sd.read(108, buf, 1), "три сбоя CRC подряд — должна быть ошибка");
    CHECK(sd.errors() == 1, "ошибок %u", sd.errors());
    card.corruptReads = 0;
    CHECK(sd.read(108, buf, 1), "после сбоев чтение снова идёт");
    // запись: один отказ — повтор; два — ошибка
    pattern(buf, 512, 5);
    card.rejectWrites = 1;
    CHECK(sd.write(9, buf, 1) && memcmp(card.block(9).data(), buf, 512) == 0, "запись после одного отказа");
    card.rejectWrites = 2;
    CHECK(!sd.write(10, buf, 1), "два отказа записи — должна быть ошибка");
    // блок за концом карты — ошибка, не зависание
    CHECK(!sd.read(card.sectors + 5, buf, 1), "чтение за концом карты");
  }

  // 3. SDSC v1: CMD8 недопустима, адрес байтами, CMD16, CSD 1.0
  {
    Card card;
    card.sdhc = false;
    card.sectors = 2 * 1024 * 1024 / 512 * 64;   // 64 МБ
    reset(card);
    SdBridgeCard sd(io);
    const char* e = sd.init();
    CHECK(e == nullptr, "SDSC init: %s", e ? e : "");
    CHECK(!sd.highCapacity(), "SDSC принята за SDHC");
    CHECK(sd.sectors() == card.sectors, "SDSC объём %u, ждали %u", sd.sectors(), card.sectors);
    static uint8_t buf[512];
    CHECK(sd.read(33, buf, 1) && memcmp(buf, card.block(33).data(), 512) == 0, "SDSC чтение");
    CHECK(card.readAddrs.back() == 33 * 512, "SDSC: адрес байтами (%u)", card.readAddrs.back());
    static uint8_t run[4 * 512];
    CHECK(sd.read(40, run, 4) && memcmp(run + 1536, card.block(43).data(), 512) == 0, "SDSC серия");
    CHECK(card.seriesAddrs.back() == 40 * 512, "SDSC: адрес серии байтами (%u)", card.seriesAddrs.back());
  }

  // 4. Долгий ACMD41 (готова на 50-й раз), карта не выходит из idle, карты нет, моста нет
  {
    Card card;
    card.acmd41Needed = 50;
    reset(card);
    SdBridgeCard sd(io);
    CHECK(sd.init() == nullptr, "долгий ACMD41");
    Card stuck;
    stuck.acmd41Needed = 1000000;
    reset(stuck);
    SdBridgeCard sd2(io);
    const char* e = sd2.init();
    CHECK(e != nullptr && strstr(e, "ACMD41"), "карта в idle: %s", e ? e : "nullptr");
    Card none;
    none.present = false;
    reset(none);
    SdBridgeCard sd3(io);
    e = sd3.init();
    CHECK(e != nullptr && strstr(e, "no SD card"), "карты нет: %s", e ? e : "nullptr");
    CHECK(!bridge.csOn, "карты нет: CS остался активным");
    Card c4;
    reset(c4);
    bridge.exists = false;
    SdBridgeCard sd4(io);
    CHECK(!sd4.present(), "мост найден в ядре без моста");
    e = sd4.init();
    CHECK(e != nullptr && strstr(e, "no SD bridge"), "ядро без моста: %s", e ? e : "nullptr");
  }

  // 5. Ядро видео 1.47: раскладка 0x110…, RX 0x3000, TX 16 слов (запись блока — отказ), поток STREAM
  {
    Card card;
    reset(card);
    bridge.video = true;
    SdBridgeCard sd(io);
    sd.setLayout(zifi::kSdLayoutVideo);
    CHECK(sd.present(), "ядро видео: мост не найден по 0x118");
    const char* e = sd.init();
    CHECK(e == nullptr, "ядро видео: init: %s", e ? e : "");
    static uint8_t buf[512];
    CHECK(sd.read(77, buf, 1) && memcmp(buf, card.block(77).data(), 512) == 0, "ядро видео: чтение (RX 0x3000)");
    CHECK(!sd.write(78, buf, 1), "ядро видео: запись блока должна отказать (TX 16 слов)");
    CHECK(card.writeAddrs.empty(), "ядро видео: CMD24 ушла к карте");
    static uint8_t run[8 * 512];
    CHECK(sd.read(78, run, 8) && memcmp(run + 7 * 512, card.block(85).data(), 512) == 0 && sd.reading(),
          "ядро видео: серия чтения");
    bool crc = true;
    CHECK(sd.stream(300, 5, &crc), "поток 5 блоков");
    CHECK(card.deaf == 0, "поток не закрыл серию чтения");
    CHECK(!crc, "поток: ложная ошибка CRC");
    bool same = bridge.streamed.size() == 5 * 512;
    for (uint32_t b = 0; same && b < 5; ++b) same = memcmp(bridge.streamed.data() + 512 * b, card.block(300 + b).data(), 512) == 0;
    CHECK(same, "поток: байты не те (%zu)", bridge.streamed.size());
    CHECK(!card.streaming && bridge.stat() >> 16 == 0x5D01, "поток: CMD12 не остановила карту");
    CHECK(sd.read(301, buf, 1) && memcmp(buf, card.block(301).data(), 512) == 0, "чтение после потока");
    card.badCrcBlock = 401;
    bridge.streamed.clear();
    CHECK(sd.stream(400, 3, &crc), "поток с плохим CRC");
    CHECK(crc, "поток: ошибка CRC не замечена");
    CHECK(bridge.streamed.size() == 3 * 512, "поток с плохим CRC: данные не дошли");
    bridge.streamed.clear();
    CHECK(!sd.stream(card.sectors - 1, 3, &crc), "поток за концом карты — должен быть отказ");
    CHECK(bridge.streamed.size() == 512, "за концом карты: в потоке %zu байтов (ждали 512)", bridge.streamed.size());
    CHECK(sd.read(5, buf, 1), "после оборванного потока чтение идёт");
    // по прежнему адресу (0x108) у ядра видео — часы звука: с 26-й минуты потока их старшие биты
    // 0x5D01 — метку моста там не проверить, раскладку tang_sd выбирает по регистру BOOT (0xB01)
    zifi::SdBridgeCard old(io);
    CHECK(old.present(), "модель: часы звука с меткой 0x5D01 — проверка по метке обманулась бы");
  }

  // 6. FAT32 на сырых секторах (Fat32Map): суперфлоппи и раздел MBR, фрагменты, ошибки
  {
    static std::map<uint32_t, std::vector<uint8_t>> disk;
    auto sec = [](uint32_t lba) -> std::vector<uint8_t>& { auto& v = disk[lba]; if (v.empty()) v.assign(512, 0); return v; };
    auto put16 = [](uint8_t* p, uint32_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); };
    auto put32 = [](uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); };
    // том: 8 секторов в кластере, 32 зарезервировано, 2 FAT по 1024 сектора, 1 000 000 секторов
    auto make = [&](uint32_t base) {
      disk.clear();
      uint8_t* b = sec(base).data();
      b[0] = 0xEB; b[1] = 0x58; b[2] = 0x90;
      put16(b + 11, 512); b[13] = 8; put16(b + 14, 32); b[16] = 2; put16(b + 17, 0); put16(b + 19, 0);
      put16(b + 22, 0); put32(b + 32, 1000000); put32(b + 36, 1024); put32(b + 44, 2);
      b[510] = 0x55; b[511] = 0xAA;
      if (base) {
        uint8_t* m = sec(0).data();
        m[446 + 4] = 0x0C; put32(m + 446 + 8, base); put32(m + 446 + 12, 1000000);
        m[510] = 0x55; m[511] = 0xAA;
      }
    };
    auto fat = [&](uint32_t base, uint32_t c, uint32_t next) { put32(sec(base + 32 + c / 128).data() + 4 * (c % 128), next); };
    auto rd = [](void*, uint32_t lba, uint8_t* out) { auto it = disk.find(lba); if (it == disk.end()) memset(out, 0, 512); else memcpy(out, it->second.data(), 512); return true; };
    for (uint32_t base : {0u, 2048u}) {
      make(base);
      // файл 10 кластеров: 100…103, 200…201, 104…107 (последний — неполный: 37 001 байт)
      const uint32_t chain[] = {100, 101, 102, 103, 200, 201, 104, 105, 106, 107};
      for (int i = 0; i < 9; ++i) fat(base, chain[i], chain[i + 1]);
      fat(base, 107, 0x0FFFFFFF);
      zifi::Fat32Map map;
      const char* e = map.mount(rd, nullptr);
      CHECK(e == nullptr, "FAT32 (база %u): %s", base, e ? e : "");
      std::vector<zifi::Fat32Map::Run> runs;
      const uint32_t size = 9 * 4096 + 1000;
      e = map.chain(100, size, runs);
      CHECK(e == nullptr, "цепочка: %s", e ? e : "");
      const uint32_t data = base + 32 + 2 * 1024;
      CHECK(runs.size() == 3, "отрезков %zu (ждали 3)", runs.size());
      if (runs.size() == 3) {
        CHECK(runs[0].lba == data + 98 * 8 && runs[0].sectors == 32, "отрезок 1: %u/%u", runs[0].lba, runs[0].sectors);
        CHECK(runs[1].lba == data + 198 * 8 && runs[1].sectors == 16, "отрезок 2: %u/%u", runs[1].lba, runs[1].sectors);
        CHECK(runs[2].lba == data + 102 * 8 && runs[2].sectors == 26, "отрезок 3: %u/%u (неполный кластер)", runs[2].lba, runs[2].sectors);
      }
      uint32_t lba = 0, left = 0;
      CHECK(zifi::Fat32Map::locate(runs, 4 * 4096 + 513, &lba, &left) && lba == data + 198 * 8 + 1 && left == 15,
            "locate: %u/%u", lba, left);
      CHECK(map.clusterLba(100) == data + 98 * 8, "clusterLba");
      fat(base, 201, 0x0FFFFFFF);
      CHECK(map.chain(100, size, runs) != nullptr, "короткая цепочка не замечена");
      // петля (201 → 100): обход идёт по длине файла и кончается, а не крутится
      fat(base, 201, 100);
      const uint32_t big = size + 100 * 4096;
      map.chain(100, big, runs);
      uint32_t total = 0;
      for (const auto& r : runs) total += r.sectors;
      CHECK(total == (big + 511) / 512, "петля в FAT: обход не по длине (%u секторов)", total);
    }
    disk.clear();
    zifi::Fat32Map none;
    CHECK(none.mount(rd, nullptr) != nullptr, "пустая карта принята за FAT32");
  }

  printf("%s\n", failures ? "ТЕСТ НЕ ПРОЙДЕН" : "ТЕСТ ПРОЙДЕН");
  return failures ? 1 : 0;
}
