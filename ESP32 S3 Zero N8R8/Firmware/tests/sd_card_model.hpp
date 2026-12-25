#pragma once

// Модель microSD Tang для стендов прошивки на ПК: мост ядра TS-Config 1.30 (fpga/vdac2/rtl/fb_sdspi.sv —
// регистры, буферы TX/RX, операции XFER, FILL, WAIT, READ, BUSY, STREAM) и карта в режиме SPI (как
// tb/sd_card_model.sv: CMD0/8/9/10/12/16/17/18/24/25/55/58/59, ACMD41; SDHC — адрес блоками, SDSC —
// байтами). Стенды: sd_bridge_host.cpp — драйвер src/sd_bridge_card.cpp по шагам; tang_card_fat_host.cpp —
// он же под настоящей FatFs, как при онлайн-обновлении (0.1.198).

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <deque>
#include <functional>
#include <map>
#include <vector>

#include "zifi/sd_bridge_card.hpp"

using zifi::SdBridgeCard;
using zifi::SdBridgeIo;

namespace {

// ---- карта ----
// Время модели, нс: идёт с каждым байтом SPI и с каждым обменом LINK. Карта занята до срока, а не на
// столько-то байтов: настоящая пишет свою flash независимо от тактов.
uint64_t g_clockNs = 0;
constexpr uint64_t kLinkOpNs = 5000;

struct Card {
  bool present = true;
  bool sdhc = true;            // false — SDSC v1 (CMD8 недопустима, адрес байтами)
  uint32_t sectors = 131072;   // 64 МБ
  int acmd41Needed = 2;
  int nac = 40;
  uint64_t busyNs = 13000;     // обычная занятость после блока и после «стопа»
  // (0.1.198) Занятая карта ничего не слышит. Долгая занятость: после блока longAt (по счёту принятых)
  // и (или) после ближайшего конца серии; deadAt — с этого блока не освобождается, пока не reboot()
  uint64_t longNs = 0;
  int longAt = -1, deadAt = -1;
  bool longStop = false;
  uint64_t busyUntil = 0;
  std::function<uint64_t(bool stop)> busyOf;    // занятость после каждого блока и «стопа» — от стенда
  bool gap = false;            // между ответом на блок и «занята» — байт 0xFF
  int talkedBusy = 0;          // байтов не 0xFF, посланных занятой карте: она их не услышала
  int accepted = 0;            // принятых блоков всего
  std::vector<uint32_t> written;       // куда карта записала — по порядку
  // Проверка CRC картой (CMD59): без неё карта в режиме SPI ни CRC7, ни CRC16 не сверяет
  bool knowsCrc = true, crcOn = false;
  int garbleCmd = -1, garbleBlock = -1;    // через столько команд (блоков) — один искажён на проводе
  int crcRejects = 0;
  bool errorNeedsStop = false; // после блока с ошибкой серия ждёт CMD12, маркера «стоп» ей мало
  uint32_t serial = 0x12345678;
  bool native = false;         // только что включена: до CMD0 — не в режиме SPI, команд не слышит
  // Принятое, но ещё не дописанное в flash: у карты без питания оно пропадает
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> undo;
  bool wearFault = false;      // ближайшая запись не удалась внутри карты: узнать можно только по CMD13
  uint8_t r2 = 0;
  void reboot() {
    while (!undo.empty()) { block(undo.back().first) = undo.back().second; undo.pop_back(); }
    r2 = 0;
    q.clear(); cn = 0; wstate = 0; streaming = ending = app = crcOn = false; busyUntil = 0; deadAt = -1; idle = native = true;
  }
  void hold(bool stop) {
    uint64_t ns = busyNs;
    if (stop ? longStop : accepted == longAt) { ns = longNs; if (stop) longStop = false; }
    if (busyOf) ns = busyOf(stop);
    if (!stop && accepted == deadAt) ns = UINT64_MAX / 2;
    if (gap) push(0xFF);
    busyUntil = g_clockNs + ns;
  }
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
  void pushRegister(const uint8_t* d) {
    push(0x00);
    for (int k = 0; k < 4; ++k) push(0xFF);
    push(0xFE);
    const uint16_t crc = zifi::sdCrc16(d, 16);
    for (int k = 0; k < 16; ++k) push(d[k]);
    push(crc >> 8); push(crc & 0xFF);
  }
  // Блок с маркером принят целиком: сверить CRC16 (если включена) и записать. true — принят
  bool take() {
    if (garbleBlock >= 0 && garbleBlock-- == 0) wbuf[77] ^= 0x20;
    const bool bad = uint16_t((wbuf[512] << 8) | wbuf[513]) != zifi::sdCrc16(wbuf, 512);
    if (bad && crcOn) ++crcRejects;
    if ((bad && crcOn) || rejectWrites > 0 || multiBlocks == failMultiAt || wblk >= sectors) {
      if (rejectWrites > 0) --rejectWrites;
      failMultiAt = -1;
      push(0xEB);
      return false;
    }
    if (wearFault) { wearFault = false; r2 = 0x04; }
    else { undo.emplace_back(wblk, block(wblk)); memcpy(block(wblk).data(), wbuf, 512); }
    written.push_back(wblk);
    ++accepted;
    push(0xE5);
    hold(false);
    return true;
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
    const bool intact = zifi::sdCrc7(cmd, 5) == cmd[5];
    if (native && (idx != 0 || !intact)) return;
    // CRC7 у CMD0 и CMD8 карта сверяет всегда; в состоянии «idle» знает только команды подключения
    if ((idx == 0 || idx == 8) && !intact) { ++badCrc; push(0xFF); push(0x08 | (idle ? 1 : 0)); return; }
    if (idle && (idx == 12 || (idx >= 16 && idx <= 25))) { push(0xFF); push(0x05); return; }
    if (streaming && idx != 12) { ++deaf; return; }
    if (wstate == 5) {               // серия оборвана ошибкой блока: ждёт CMD12
      if (idx != 12) return;
      wstate = 0;
    }
    if (!intact) {
      ++badCrc;
      if (crcOn && idx != 12) { push(0xFF); push(0x08 | (idle ? 1 : 0)); app = false; ++crcRejects; return; }
    }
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
      case 0: idle = true; native = crcOn = false; acmd41 = 0; push(0x01); break;
      case 59:
        if (!knowsCrc) { push(0x04 | (idle ? 1 : 0)); break; }
        crcOn = (arg & 1) != 0;
        push(idle ? 1 : 0);
        break;
      case 13: push(0x00); push(r2); r2 = 0; break;
      case 10: {
        uint8_t cid[16] = {0x27, 'P', 'H', 'S', 'D', '1', '6', 'G', 0x30};
        for (int k = 0; k < 4; ++k) cid[9 + k] = uint8_t(serial >> (24 - 8 * k));
        pushRegister(cid);
        break;
      }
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
        pushRegister(csd);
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
        hold(true);
      }
      return;
    }
    if (wstate == 4) {
      wbuf[wn++] = b;
      if (wn == 514) {
        wstate = 3;
        if (take()) {
          ++wblk;
          ++multiBlocks;
        } else if (errorNeedsStop) {
          wstate = 5;
        }
      }
      return;
    }
    if (wstate == 2) {
      wbuf[wn++] = b;
      if (wn == 514) {
        wstate = 0;
        take();
      }
      return;
    }
    if (cn == 0) {
      if ((b & 0xC0) == 0x40) { cmd[0] = b; cn = 1; }
    } else {
      cmd[cn++] = b;
      if (cn == 6) {
        cn = 0;
        if (garbleCmd >= 0 && garbleCmd-- == 0) cmd[3] ^= 0x10;   // бит адреса
        exec();
      }
    }
  }
  uint8_t exchange(uint8_t in) {
    if (!present || !cs) return 0xFF;
    if (q.empty() && g_clockNs < busyUntil) {
      talkedBusy += in != 0xFF;
      return 0x00;
    }
    if (wstate == 0 && q.empty()) undo.clear();        // свободна и вне серии — всё дописала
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
  int loseTx = -1;                 // то же для записей в окно TX (0.1.198)
  int failIo = -1;                 // этот по счёту обмен LINK отказал: канал не дождались (0.1.198)
  bool refused() { return failIo >= 0 && failIo-- == 0; }
  std::function<void()> onOp;      // перед каждой операцией моста: помеха посреди работы

  uint8_t xchg(uint8_t b) {
    card->cs = csOn;
    sckCycles += 8;
    g_clockNs += 8ULL * 2 * (div + 1) * 100000 / clk10k;
    return card->exchange(b);
  }
  void run(uint32_t v) {
    const uint32_t kind = (v >> 20) & 7, n = v & 0xFFFFF;
    tmo = false;
    crcBad = false;
    // Долгая занятость — не байт за байтом: столько 0x00, сколько карта занята или мост считает
    if (kind == 4 && csOn && card->present && card->q.empty() && g_clockNs < card->busyUntil) {
      const uint64_t byteNs = 8ULL * 2 * (div + 1) * 100000 / clk10k;
      uint64_t skip = (card->busyUntil - g_clockNs) / byteNs;
      if (skip > n - 1) skip = n - 1;
      g_clockNs += skip * byteNs;
      sckCycles += 8 * skip;
    }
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
bool ioRead(void*, uint32_t a, uint32_t* w, size_t n) {
  ++bridge.linkOps;
  g_clockNs += kLinkOpNs;
  if (n > 16 || bridge.refused()) return false;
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
      if (bridge.pending) {
        bridge.pending = false;
        if (bridge.onOp) bridge.onOp();
        bridge.run(bridge.pendingCmd);
      }
      w[i] = bridge.stat();
    }
    else w[i] = bridge.video && a == 0x108 ? 0x5D01FFFF : 0;   // ядро видео: там часы звука, не мост
  }
  return true;
}

bool ioWrite(void*, uint32_t a, const uint32_t* w, size_t n) {
  ++bridge.linkOps;
  g_clockNs += kLinkOpNs;
  if (n > 16 || bridge.refused()) return false;
  const uint32_t base = bridge.video ? 0x110 : 0x100;
  for (size_t i = 0; i < n; ++i, a += 4) {
    if (!bridge.exists) continue;
    if (a >= 0x2000 && a < 0x2800) { if (i == 0 && bridge.loseTx >= 0 && bridge.loseTx-- == 0) return true; }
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

uint32_t nowMs(void*) { return static_cast<uint32_t>(g_clockNs / 1000000); }

const SdBridgeIo io = {nullptr, ioRead, ioWrite, nowMs};

void reset(Card& c) {
  bridge = Bridge();
  bridge.card = &c;
  g_clockNs = 0;
}

}  // namespace
