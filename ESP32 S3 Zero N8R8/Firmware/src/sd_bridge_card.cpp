#include "zifi/sd_bridge_card.hpp"

#include <string.h>

namespace zifi {
namespace {

constexpr uint32_t kSlowKhz = 400;      // инициализация
constexpr uint32_t kFastKhz = 25000;    // режим SPI карты — до 25 МГц
constexpr uint32_t kInitMs = 1000;      // ACMD41: карта готова не позже чем через 1 с
constexpr uint32_t kYieldAfterMs = 2;     // операция дольше — ждать, отдавая процессор (SdBridgeIo::yield)
constexpr uint32_t kYieldEveryMs = 50;    // и не реже раза за столько: файл — тысячи блоков подряд
constexpr uint32_t kOpMs = 2000;        // одна операция моста (BUSY записи — до 250 мс у SDHC)
constexpr uint32_t kTokenBytes = 250000;   // ожидание маркера данных (~100 мс на 18,6 МГц)
// (0.1.198) Конец записи ждать до 5 с, как драйвер Espressif (SDMMC_WRITE_CMD_TIMEOUT_MS). До этого ждали
// ~0,43 с: по спецификации SDHC укладывается в 250 мс, но бывают карты, что перекладывают свои блоки
// flash дольше. Такая карта оставалась посреди серии CMD25, и запись на неё портила том.
constexpr uint32_t kWriteBusyMs = 5000;
constexpr uint32_t kBusyBytes = 1000000;   // одна операция BUSY (~430 мс на 18,6 МГц; счётчик моста — 20 бит)
constexpr uint32_t kSlowBusyBytes = 25000; // то же на 400 кГц (~0,5 с)
constexpr uint8_t kNoAnswer = 0xFF;        // вместо R1: карта молчит
constexpr uint8_t kCrcError = 0x08;        // R1, бит 3: команда дошла искажённой, карта её не выполняла
// Второй байт ответа на CMD13: сбой записи — «ошибка», «ошибка контроллера», «ECC», «защита записи»,
// «за концом карты». Остальное (карта закрыта паролем, стирание) к записи блока не относится.
constexpr uint8_t kWriteFaults = 0xBC;
constexpr uint32_t kChunk = 16;            // слов за обмен LINK

uint32_t ceilDiv(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// Блок с CRC16, как он пришёл с карты; вызывающие держат LINK, поэтому один на всех
uint8_t g_raw[SdBridgeCard::kBlock + 2];

bool crcOk() {
  constexpr uint32_t n = SdBridgeCard::kBlock;
  return sdCrc16(g_raw, n) == static_cast<uint16_t>((g_raw[n] << 8) | g_raw[n + 1]);
}

}  // namespace

const SdBridgeLayout kSdLayoutStd = {0x100, 0x104, 0x108, 0, 0x2000, 0x2000, 512};
const SdBridgeLayout kSdLayoutVideo = {0x110, 0x114, 0x118, 0x11C, 0x2000, 0x3000, 16};

// (0.1.139) CRC16 по таблице: байт за шаг, а не бит. Побитный расчёт — ~100 мкс процессора на блок
// записи и чтения, при копии на карту Tang ядро 1 ESP было занято до 79 %.
struct Crc16Table {
  uint16_t value[256];
  constexpr Crc16Table() : value() {
    for (int i = 0; i < 256; ++i) {
      uint16_t crc = static_cast<uint16_t>(i << 8);
      for (int b = 0; b < 8; ++b) {
        crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
      }
      value[i] = crc;
    }
  }
};
constexpr Crc16Table kCrc16Table;

uint16_t sdCrc16(const uint8_t* data, size_t size) {
  uint16_t crc = 0;
  for (size_t i = 0; i < size; ++i) {
    crc = static_cast<uint16_t>((crc << 8) ^ kCrc16Table.value[((crc >> 8) ^ data[i]) & 0xFF]);
  }
  return crc;
}

uint8_t sdCrc7(const uint8_t* data, size_t size) {
  uint8_t crc = 0;
  for (size_t i = 0; i < size; ++i) {
    uint8_t byte = data[i];
    for (int b = 0; b < 8; ++b) {
      crc <<= 1;
      if (((byte & 0x80) != 0) != ((crc & 0x80) != 0)) {
        crc ^= 0x09;
      }
      byte <<= 1;
    }
  }
  return static_cast<uint8_t>(((crc & 0x7F) << 1) | 1);
}

bool SdBridgeCard::present() {
  uint32_t stat = 0;
  return io_.read(io_.ctx, layout_->cmd, &stat, 1) && (stat >> 16) == kStatMagic;
}

bool SdBridgeCard::setCtrl(uint32_t div, bool cs) {
  div_ = div & 0xFF;
  const uint32_t v = (cs ? 0x100U : 0U) | div_;
  return io_.write(io_.ctx, layout_->ctrl, &v, 1);
}

bool SdBridgeCard::setPtr(uint32_t word, uint32_t blockBytes) {
  const uint32_t v = ((blockBytes & 0x7FF) << 16) | (word & 0x1FF);
  return io_.write(io_.ctx, layout_->ptr, &v, 1);
}

bool SdBridgeCard::op(uint32_t kind, uint32_t count, uint32_t* stat) {
  return opStart(kind, count) && opWait(stat);
}

bool SdBridgeCard::opStart(uint32_t kind, uint32_t count) {
  const uint32_t v = ((kind & 7) << 20) | (count & 0xFFFFF);
  return io_.write(io_.ctx, layout_->cmd, &v, 1);
}

bool SdBridgeCard::opWait(uint32_t* stat) {
  // Команда доходит до моста раньше, чем следующее чтение LINK выдаёт слово (24 такта SCK)
  const uint32_t start = io_.nowMs(io_.ctx);
  if (io_.yield != nullptr && start - lastYieldMs_ >= kYieldEveryMs) {
    io_.yield(io_.ctx);
    lastYieldMs_ = start;
  }
  for (;;) {
    uint32_t s = 0;
    if (!io_.read(io_.ctx, layout_->cmd, &s, 1) || (s >> 16) != kStatMagic) {
      return false;
    }
    if ((s & 1) == 0) {
      *stat = s;
      return true;
    }
    const uint32_t spent = io_.nowMs(io_.ctx) - start;
    if (spent > kOpMs) {
      return false;
    }
    if (spent >= kYieldAfterMs && io_.yield != nullptr) {
      io_.yield(io_.ctx);              // карта занята (конец записи): не держать ядро ESP
      lastYieldMs_ = io_.nowMs(io_.ctx);
    }
  }
}

bool SdBridgeCard::txPut(const uint8_t* bytes, uint32_t count, uint32_t word) {
  uint32_t words[kChunk];
  const uint32_t total = ceilDiv(count, 4);
  for (uint32_t w = 0; w < total; w += kChunk) {
    const uint32_t n = total - w < kChunk ? total - w : kChunk;
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t at = 4 * (w + i);
      if (at + 4 <= count) {            // целое слово — без проверки каждого байта
        words[i] = (static_cast<uint32_t>(bytes[at]) << 24) | (static_cast<uint32_t>(bytes[at + 1]) << 16) |
                   (static_cast<uint32_t>(bytes[at + 2]) << 8) | bytes[at + 3];
        continue;
      }
      uint32_t v = 0;
      for (uint32_t k = 0; k < 4; ++k) {
        v = (v << 8) | (at + k < count ? bytes[at + k] : 0xFF);
      }
      words[i] = v;
    }
    if (!io_.write(io_.ctx, layout_->txWindow + 4 * (word + w), words, n)) {
      return false;
    }
  }
  return true;
}

bool SdBridgeCard::rxGet(uint8_t* bytes, uint32_t count, uint32_t word) {
  uint32_t words[kChunk];
  const uint32_t total = ceilDiv(count, 4);
  for (uint32_t w = 0; w < total; w += kChunk) {
    const uint32_t n = total - w < kChunk ? total - w : kChunk;
    if (!io_.read(io_.ctx, layout_->rxWindow + 4 * (word + w), words, n)) {
      return false;
    }
    for (uint32_t i = 0; i < n; ++i) {
      for (uint32_t k = 0; k < 4; ++k) {
        const uint32_t at = 4 * (w + i) + k;
        if (at < count) {
          bytes[at] = static_cast<uint8_t>(words[i] >> (24 - 8 * k));
        }
      }
    }
  }
  return true;
}

// Карта свободна? (0.1.198) BUSY моста кончается на первом 0xFF, а между ответом на блок и «занята» карта
// вправе выдать один такой байт — поэтому нужны два подряд, как у драйвера Espressif. false — за
// kWriteBusyMs не освободилась или не отвечает мост.
bool SdBridgeCard::waitFree() {
  const uint32_t bytes = div_ == divFast_ ? kBusyBytes : kSlowBusyBytes;
  const uint32_t start = io_.nowMs(io_.ctx);
  for (;;) {
    uint32_t stat = 0;
    if (!op(kBusy, bytes, &stat)) {
      return false;
    }
    if ((stat & 2) == 0) {
      if (!op(kFill, 1, &stat)) {
        return false;
      }
      if (((stat >> 8) & 0xFF) == 0xFF) {
        return true;
      }
    }
    if (io_.nowMs(io_.ctx) - start > kWriteBusyMs) {
      return false;
    }
  }
}

// WAIT моста: байт карты, что не 0xFF. Кончиться на 0xFF без отметки «не дождались» она не может — значит,
// команда мосту пропала на LINK, и её надо повторить: иначе ответ карты сошёл бы за молчание (0.1.198)
bool SdBridgeCard::waitByte(uint32_t count, uint32_t* stat) {
  bool ok = op(kWait, count, stat);
  if (ok && (*stat & 2) == 0 && ((*stat >> 8) & 0xFF) == 0xFF) {
    ok = op(kWait, count, stat);
  }
  return ok;
}

// Карта освободилась — но дописала ли? (0.1.198) CMD13 после записи, как у драйвера Espressif: сбой самой
// записи карта сообщает только здесь, а карта, у которой пропало питание, на неё не ответит.
bool SdBridgeCard::written() {
  const uint8_t r1 = command(13, 0, 0);
  uint32_t stat = 0;
  if (r1 == kNoAnswer || !op(kFill, 1, &stat)) {
    lost_ = true;
    return false;
  }
  if ((r1 & 0x04) != 0) {
    return true;                        // такой команды карта не знает: спросить не у кого
  }
  return (r1 & kCrcError) == 0 && ((stat >> 8) & kWriteFaults) == 0;
}

// Команда, дошедшая до карты искажённой (CRC7, 0.1.198: проверку включает CMD59), не выполнена — повторить
uint8_t SdBridgeCard::command(uint8_t index, uint32_t arg, uint8_t crc) {
  uint8_t r1 = commandOnce(index, arg, crc);
  for (int i = 0; i < 2 && r1 != kNoAnswer && (r1 & kCrcError) != 0; ++i) {
    r1 = commandOnce(index, arg, crc);
  }
  return r1;
}

uint8_t SdBridgeCard::commandOnce(uint8_t index, uint32_t arg, uint8_t crc) {
  // 0xFF перед командой — 8 тактов после прошлого ответа; затем 6 байтов команды
  uint8_t frame[7] = {0xFF, static_cast<uint8_t>(0x40 | index), static_cast<uint8_t>(arg >> 24),
                      static_cast<uint8_t>(arg >> 16), static_cast<uint8_t>(arg >> 8),
                      static_cast<uint8_t>(arg), crc};
  if (crc == 0) {
    frame[6] = sdCrc7(frame + 1, 5);
  }
  uint32_t stat = 0;
  if (!setPtr(0, kBlock + 2) || !txPut(frame, 7) || !op(kXfer, 7, &stat) || !waitByte(16, &stat) ||
      (stat & 2) != 0) {
    return kNoAnswer;
  }
  return static_cast<uint8_t>(stat >> 8);
}

uint8_t SdBridgeCard::appCommand(uint8_t index, uint32_t arg) {
  const uint8_t r1 = command(55, 0, 0);
  if (r1 > 1) {
    return r1;
  }
  return commandOnce(index, arg, 0);    // повторять — вместе с CMD55: искажённая команда её отменяет
}

const char* SdBridgeCard::init() {
  seriesOpen_ = false;                  // карта начинает заново (CMD0): прежних серий нет
  readOpen_ = false;
  fetching_ = false;
  readEnd_ = UINT32_MAX;
  lost_ = false;
  const bool guarded = crcOn_;          // до сих пор карта сверяла CRC16 блоков
  crcOn_ = false;                       // CMD0 проверку CRC выключает
  memset(cid_, 0, sizeof(cid_));
  ready_ = false;
  sdhc_ = false;
  sectors_ = 0;
  if (!present()) {
    return "no SD bridge in the Tang core (TS-Config 1.30+ only)";
  }
  uint32_t ctrl = 0;
  if (!io_.read(io_.ctx, layout_->ctrl, &ctrl, 1)) {
    return "LINK read failed";
  }
  clk10k_ = ctrl >> 16;
  const uint32_t clkKhz = clk10k_ * 10;
  if (clkKhz == 0) {
    return "SD bridge reports no clock";
  }
  // полупериод SCK — div + 1 тактов моста
  const uint32_t divSlow = ceilDiv(clkKhz, 2 * kSlowKhz) - 1;
  const uint32_t fast = ceilDiv(clkKhz, 2 * kFastKhz);
  divFast_ = fast > 0 ? fast - 1 : 0;
  if (divSlow > 255) {
    return "SD bridge clock too fast for 400 kHz";
  }

  uint32_t stat = 0;
  // (0.1.197) ESP перезапустился посреди чтения: мост может ещё принимать блок, а занятый мост
  // новых команд не слышит — дождаться конца
  if (!opWait(&stat)) {
    return "SD bridge stays busy";
  }
  if (!setCtrl(divSlow, false) || !op(kFill, 10, &stat)) {    // 80 тактов при неактивном CS
    return "LINK write failed";
  }
  if (!setCtrl(divSlow, true)) {
    return "LINK write failed";
  }
  // (0.1.138) Серия записи CMD25 могла остаться открытой: ESP перезапустился посреди копии на карту.
  // Карта тогда ждёт блок или «стоп» и CMD0 не слышит. Маркер «стоп» и конец «занята» её закрывают;
  // карте вне серии 0xFD — не команда, она его пропускает. (0.1.198) Карта, занятая записью, не слышит
  // и «стопа» — сначала дождаться её.
  static const uint8_t stop[2] = {0xFF, 0xFD};
  uint8_t r1 = kNoAnswer;
  // Второй раз — если карта приняла мусор за начало блока: он её занял, а «стоп» прошёл мимо (0.1.198)
  for (int round = 0; round < 2 && r1 != 0x01; ++round) {
    if (!waitFree()) {
      release();
      return "SD card stays busy";      // пишет дольше 5 с: команд она сейчас не услышит
    }
    if (!setPtr(0, kBlock + 2) || !txPut(stop, 2) || !op(kXfer, 2, &stat) || !op(kFill, 1, &stat)) {
      return "LINK write failed";
    }
    waitFree();
    // Карта могла ждать и одиночный блок (CMD24 прошла, а кадр до моста не дошёл): «стопа» и CMD0 она тогда
    // не слышит. Дать ей блок из 0xFF: их CRC16 — не 0xFFFF, и карта его отвергнет. Только если она CRC
    // сверяет — иначе записала бы его. (0.1.198)
    static const uint8_t junk[2] = {0xFF, 0xFE};
    if (round > 0 && guarded && setPtr(0, kBlock + 2) && txPut(junk, 2) && op(kXfer, 2, &stat) &&
        op(kFill, kBlock + 2, &stat) && op(kWait, 8, &stat)) {
      waitFree();
    }
    // (0.1.197) То же с серией чтения CMD18: карта шлёт блоки подряд и ждёт CMD12. Если за 2000 байтов
    // (40 мс, это почти четыре блока) она молчит — серии нет, и лишняя команда ей ни к чему.
    if (op(kWait, 2000, &stat) && (stat & 2) == 0) {
      stopTransmission();
    }
    for (int i = 0; i < 10 && r1 != 0x01; ++i) {
      r1 = command(0, 0, 0x95);
    }
  }
  if (r1 != 0x01) {
    release();
    return r1 == 0xFF ? "no SD card in the Tang slot" : "SD card does not enter SPI mode (CMD0)";
  }
  bool v2 = false;
  r1 = command(8, 0x1AA, 0x87);
  if (r1 == 0x01) {
    uint8_t r7[4];
    if (!op(kFill, 4, &stat) || !rxGet(r7, 4)) {
      return "LINK failed";
    }
    if ((r7[2] & 0x0F) != 0x01 || r7[3] != 0xAA) {
      release();
      return "SD card rejects 3.3 V (CMD8)";
    }
    v2 = true;
  } else if ((r1 & 0x04) == 0) {
    release();
    return "SD card: bad answer to CMD8";
  }
  // (0.1.198) CMD59: пусть карта сама сверяет CRC7 команд и CRC16 блоков. В режиме SPI это выключено, и
  // карта записывала бы блок, испорченный на проводе, а команду с искажённым адресом выполняла бы не
  // там. Бывает, что карта соглашается со второго раза (так у Espressif); не согласилась — без проверки.
  for (int i = 0; i < 2 && !crcOn_; ++i) {
    crcOn_ = command(59, 1, 0) <= 0x01;
  }
  const uint32_t start = io_.nowMs(io_.ctx);
  do {
    r1 = appCommand(41, v2 ? 0x40000000 : 0);
  } while ((r1 == 0x01 || (r1 != kNoAnswer && (r1 & kCrcError) != 0)) && io_.nowMs(io_.ctx) - start < kInitMs);
  if (r1 != 0x00) {
    release();
    return "SD card does not leave idle state (ACMD41)";
  }
  if (v2) {
    if (command(58, 0, 0) != 0x00) {
      release();
      return "SD card: no OCR (CMD58)";
    }
    uint8_t ocr[4];
    if (!op(kFill, 4, &stat) || !rxGet(ocr, 4)) {
      return "LINK failed";
    }
    sdhc_ = (ocr[0] & 0x40) != 0;
  }
  if (!sdhc_ && command(16, kBlock, 0) != 0x00) {
    release();
    return "SD card: block length 512 not accepted (CMD16)";
  }
  if (!setCtrl(divFast_, true)) {
    return "LINK write failed";
  }
  sckKhz_ = clkKhz / (2 * (divFast_ + 1));
  uint8_t csd[16];
  bool intact = false;
  if (!readRegister(9, csd, &intact)) {
    release();
    return "SD card: no CSD (CMD9)";
  }
  // CID — паспорт карты с серийным номером: по нему reattach() отличает её от другой (0.1.198)
  if (!readRegister(10, cid_, &intact) || !intact) {
    memset(cid_, 0, sizeof(cid_));      // не прочитался: сверять придётся по объёму
  }
  if ((csd[0] >> 6) == 1) {
    // CSD 2.0: C_SIZE [69:48], блоков — (C_SIZE + 1) · 1024
    const uint32_t cSize = (static_cast<uint32_t>(csd[7] & 0x3F) << 16) | (static_cast<uint32_t>(csd[8]) << 8) | csd[9];
    sectors_ = (cSize + 1) * 1024;
  } else {
    // CSD 1.0: (C_SIZE + 1) · 2^(C_SIZE_MULT + 2) · 2^READ_BL_LEN / 512
    const uint32_t readBlLen = csd[5] & 0x0F;
    const uint32_t cSize = (static_cast<uint32_t>(csd[6] & 0x03) << 10) | (static_cast<uint32_t>(csd[7]) << 2) | (csd[8] >> 6);
    const uint32_t mult = ((csd[9] & 0x03) << 1) | (csd[10] >> 7);
    sectors_ = (cSize + 1) << (mult + 2 + readBlLen - 9);
  }
  lost_ = false;
  ready_ = true;
  return nullptr;
}

bool SdBridgeCard::readRegister(uint8_t index, uint8_t out[16], bool* intact) {
  bool got = false;
  *intact = false;
  for (int attempt = 0; attempt < 3 && !*intact; ++attempt) {
    uint32_t stat = 0;
    uint8_t raw[18];
    if (command(index, 0, 0) != 0x00 || !setPtr(0, 18) || !op(kReadOp, kTokenBytes, &stat) || (stat & 2) != 0 ||
        ((stat >> 8) & 0xFF) != 0xFE || !rxGet(raw, 18)) {
      continue;
    }
    memcpy(out, raw, 16);
    got = true;
    *intact = sdCrc16(raw, 16) == static_cast<uint16_t>((raw[16] << 8) | raw[17]);
  }
  return got;
}

// (0.1.198) Карта перестала отвечать или не дописала — подключить её заново, не снимая тома. За это время
// карту могли и сменить: FatFs и WC помнят таблицу файлов прежней и записали бы её в чужую карту.
const char* SdBridgeCard::reattach() {
  uint8_t was[16];
  memcpy(was, cid_, sizeof(was));
  const uint32_t sectors = sectors_;
  const char* problem = init();
  if (problem != nullptr) {
    memcpy(cid_, was, sizeof(cid_));    // паспорт прежней карты нужен следующей попытке
    sectors_ = sectors;
    return problem;
  }
  static const uint8_t none[16] = {};
  const bool known = memcmp(was, none, 16) != 0 && memcmp(cid_, none, 16) != 0;
  if (sectors_ != sectors || (known && memcmp(was, cid_, 16) != 0)) {
    release();
    ready_ = false;
    memcpy(cid_, was, sizeof(cid_));
    sectors_ = sectors;
    return "another SD card is in the Tang slot";
  }
  return nullptr;
}

// Карта слышит команды: потерянную — подключить заново
bool SdBridgeCard::usable() {
  if (!ready_ || !lost_) {
    return ready_;
  }
  ++revives_;
  return reattach() == nullptr;
}

bool SdBridgeCard::readBlock(uint32_t lba, uint8_t* data) {
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (attempt > 0) {
      ++crcRetries_;
    }
    if (!usable()) {
      break;
    }
    const uint8_t r1 = command(17, sdhc_ ? lba : lba * kBlock, 0);
    if (r1 != 0x00) {
      lost_ = r1 == kNoAnswer;
      continue;
    }
    uint32_t stat = 0;
    if (!setPtr(0, kBlock + 2) || !op(kReadOp, kTokenBytes, &stat) || (stat & 2) != 0 ||
        ((stat >> 8) & 0xFF) != 0xFE || !rxGet(g_raw, kBlock + 2) || !crcOk()) {
      continue;
    }
    memcpy(data, g_raw, kBlock);
    return true;
  }
  ++errors_;
  return false;
}

bool SdBridgeCard::writeBlock(uint32_t lba, const uint8_t* data) {
  static uint8_t frame[kBlock + 4];
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (!usable()) {
      break;
    }
    const uint8_t r1 = command(24, sdhc_ ? lba : lba * kBlock, 0);
    if (r1 != 0x00) {
      lost_ = r1 == kNoAnswer;
      continue;
    }
    frame[0] = 0xFF;
    frame[1] = 0xFE;
    memcpy(frame + 2, data, kBlock);
    const uint16_t crc = sdCrc16(data, kBlock);
    frame[kBlock + 2] = static_cast<uint8_t>(crc >> 8);
    frame[kBlock + 3] = static_cast<uint8_t>(crc);
    uint32_t stat = 0;
    bool sent = setPtr(0, kBlock + 2) && txPut(frame, kBlock + 4) && op(kXfer, kBlock + 4, &stat);
    // (0.1.198) Пока карта принимает блок, она отвечает 0xFF. Последним байтом остался ноль — ответ R1 на
    // CMD24: команда мосту пропала на LINK, блок не ушёл, и карта всё ещё ждёт его
    if (sent && ((stat >> 8) & 0xFF) == 0x00) {
      sent = op(kXfer, kBlock + 4, &stat);
    }
    if (!sent || !waitByte(8, &stat) || (stat & 2) != 0) {
      lost_ = true;                     // дошёл ли блок, не известно
      continue;
    }
    const uint8_t response = static_cast<uint8_t>(stat >> 8) & 0x1F;
    // конец записи ждать и при отказе: карта занята, пока не закончит
    if (!waitFree()) {
      lost_ = true;
      break;
    }
    if (response == 0x05 && written()) {
      return true;
    }
  }
  ++errors_;
  return false;
}

bool SdBridgeCard::read(uint32_t lba, uint8_t* data, uint32_t count) {
  // Открытую серию записи — сначала закрыть. Не закрылась — записанное раньше могло не дойти до карты:
  // об этом вызывающий должен узнать, а карту подключит заново следующее обращение (0.1.198)
  if (!ready_ || !flush() || !usable()) {
    return false;
  }
  // (0.1.197) Соседние блоки — серией CMD18. До этого на каждый блок уходила своя CMD17: команда,
  // ответ и время, за которое карта находит блок, — 4 КБ стоили в 8 раз дороже 512 байтов.
  // Одиночный блок вразброс (FAT, каталоги) дешевле прочитать CMD17: серию пришлось бы закрывать.
  const bool onward = lba == readEnd_;  // продолжение прошлого чтения
  uint32_t done = 0;
  while (done < count) {
    if ((onward || count - done > 1) && lba + done < sectors_) {
      done += readSeries(lba + done, data + done * kBlock, count - done, onward);
      if (done == count) {
        break;
      }
      ++readBreaks_;                    // серия оборвалась на этом блоке: он — прежним путём
    }
    closeRead();
    if (!readBlock(lba + done, data + done * kBlock)) {
      readEnd_ = UINT32_MAX;
      return false;
    }
    ++done;
  }
  readEnd_ = lba + count;
  return true;
}

uint32_t SdBridgeCard::readSeries(uint32_t lba, uint8_t* data, uint32_t count, bool ahead) {
  if (readOpen_ && lba != readNext_) {
    closeRead();                        // не подряд: прежнюю серию — закрыть
  }
  if (!readOpen_) {
    const uint8_t r1 = command(18, sdhc_ ? lba : lba * kBlock, 0);
    readOpen_ = true;
    readNext_ = lba;
    readWord_ = 0;
    if (r1 != 0x00) {
      closeRead();                      // ответа не разобрали, а карта могла и начать: CMD12
      return 0;
    }
  }
  uint32_t done = 0;
  while (done < count) {
    // Блок readNext_ мост уже принимает (просили заранее) либо просим сейчас
    uint32_t stat = 0;
    if (!(fetching_ || fetch()) || !opWait(&stat) || (stat & 2) != 0 || ((stat >> 8) & 0xFF) != 0xFE) {
      break;
    }
    const uint32_t word = readWord_;
    fetching_ = false;
    readWord_ ^= kTwinWord;
    // Следующий блок — в другую половину RX, пока ESP забирает этот. За концом карты блоков нет.
    const bool more = (done + 1 < count || ahead) && readNext_ + 1 < sectors_;
    const bool asked = !more || fetch();
    if (!rxGet(g_raw, kBlock + 2, word)) {
      break;
    }
    if (!crcOk()) {
      ++crcRetries_;
      break;
    }
    memcpy(data + done * kBlock, g_raw, kBlock);
    ++done;
    ++readNext_;
    if (!asked) {
      break;                            // повторять просьбу нельзя: мост мог её и выполнить (fetch)
    }
  }
  // Серия оборвалась (done < count), просьба не подтвердилась или карта кончилась — закрыть
  if (done < count || readNext_ >= sectors_ || (ahead && !fetching_)) {
    closeRead();
  }
  return done;
}

// Запись по LINK никто не подтверждает. Потеряйся здесь одна из них — в половине буфера остался бы
// позапрошлый блок с верной CRC16, и он сошёл бы за новый. Поэтому место и состояние моста сразу
// читаются обратно (регистры соседние — один обмен): блок идёт по проводу не меньше 0,2 мс, и мост
// обязан быть занят. Свободен — либо запись пропала, либо задачу вытеснили надолго и блок уже принят:
// не различить, поэтому серию вызывающий закрывает, а не просит ещё раз — иначе пропустил бы блок.
bool SdBridgeCard::fetch() {
  const uint32_t want = ((kBlock + 2) << 16) | readWord_;
  uint32_t back[2] = {0, 0};            // PTR и STAT
  fetching_ = setPtr(readWord_, kBlock + 2) && opStart(kReadOp, kTokenBytes) &&
              io_.read(io_.ctx, layout_->ptr, back, 2) && back[0] == want &&
              (back[1] >> 16) == kStatMagic && (back[1] & 1) != 0;
  return fetching_;
}

void SdBridgeCard::closeRead() {
  if (!readOpen_) {
    return;
  }
  readOpen_ = false;
  fetching_ = false;
  // Мост ещё принимает блок, который просили заранее: пока он занят, команд не слышит. Ответ на CMD12
  // не важен: дойдя до конца карты, она ставит в нём ошибку адреса, но серию закрывает.
  uint32_t stat = 0;
  opWait(&stat);
  stopTransmission();
}

bool SdBridgeCard::write(uint32_t lba, const uint8_t* data, uint32_t count) {
  if (!ready_ || layout_->txWords < ceilDiv(kBlock + 4, 4)) {
    return false;                       // ядро видео: TX — только команды
  }
  closeRead();                          // открытая серия чтения — сначала закрыть
  // (0.1.137) Несколько блоков — одной серией CMD25: одиночная CMD24 на каждый блок ждала полный цикл
  // программирования карты, и запись на карту Tang шла ~4,6 мс на блок (~111 КБ/с, 12.11.2026).
  // (0.1.138) Серия не закрывается в конце вызова: следующая запись подряд её продолжает. Каждая
  // запись FatFs (до 16 КиБ) открывала свою серию и закрывала её «стопом», а после «стопа» карта
  // дописывает серию целиком и долго занята — копия на карту Tang всё равно шла ~148 КБ/с при
  // свободном процессоре ESP. Отказ посреди серии — остаток прежним путём, по блоку с повтором.
  if (seriesOpen_ && lba != seriesNext_ && !flush()) {
    return false;                       // прежняя серия не закрылась: её хвост мог не дойти до карты
  }
  if (!usable()) {
    return false;
  }
  uint32_t done = 0;
  bool opened = seriesOpen_;            // карта приняла CMD25: в этом вызове или в прошлых
  if ((count > 1 || opened) && writeMulti(lba, data, count, done, opened)) {
    return true;
  }
  if (lost_ && opened) {
    ++errors_;                          // карта замолчала посреди серии: принятое она могла не дописать
    return false;
  }
  for (uint32_t i = done; i < count; ++i) {
    if (!writeBlock(lba + i, data + i * kBlock)) {
      return false;
    }
  }
  return true;
}

bool SdBridgeCard::writeMulti(uint32_t lba, const uint8_t* data, uint32_t count, uint32_t& done,
                              bool& opened) {
  done = 0;
  if (!seriesOpen_) {
    const uint8_t r1 = command(25, sdhc_ ? lba : lba * kBlock, 0);
    if (r1 != 0x00) {
      lost_ = r1 == kNoAnswer;          // могла и начать серию: команду ей пошлёт уже reattach
      return false;
    }
    seriesOpen_ = opened = true;
    seriesNext_ = lba;
  }
  // (0.1.139) Кадр следующего блока (CRC16, упаковка, запись в TX) готовится, пока мост передаёт
  // текущий (516 байтов — ~0,22 мс на 18,6 МГц): кадры по очереди в двух половинах TX, со слова 0 и
  // kTwinWord. Запись окна TX мост принимает и во время операции (fb_sdspi: порт записи BSRAM
  // отдельный), PTR и CMD — нет: их — только после opWait. TX меньше двух кадров — по очереди.
  const bool twin = layout_->txWords >= kTwinWord + kFrameWords;
  bool ok = putFrame(data, 0);
  while (ok && done < count) {
    const uint32_t word = twin && (done & 1) != 0 ? kTwinWord : 0;
    uint32_t stat = 0;
    // (0.1.198) Запись по LINK не подтверждается: пропади PTR — ушла бы другая половина TX, то есть
    // прошлый блок с верной CRC16, и карта приняла бы его за этот. Поэтому PTR читается обратно.
    if (!setPtr(word, kBlock + 2) || !ptrIs(word, kBlock + 2) || !opStart(kXfer, kBlock + 4)) {
      ok = false;
      break;
    }
    const bool ahead = twin && done + 1 < count;
    const bool next = !ahead || putFrame(data + (done + 1) * kBlock, word ^ kTwinWord);
    // конец передачи ждать и при сбое кадра следующего: мост занят, PTR и CMD он сейчас не примет
    if (!opWait(&stat) || !next || !waitByte(8, &stat) || (stat & 2) != 0) {
      ok = false;
      break;
    }
    const uint8_t response = static_cast<uint8_t>(stat >> 8) & 0x1F;
    if (!waitFree()) {
      lost_ = true;                     // «стоп» занятая карта не услышит: серию бросить
      seriesOpen_ = false;
      return false;
    }
    if (response != 0x05) {
      ok = false;                       // блок не принят: он и дальше — заново, по одному
      break;
    }
    ++done;
    if (!twin && done < count && !putFrame(data + done * kBlock, 0)) {
      ok = false;
      break;
    }
  }
  seriesNext_ = lba + done;
  if (!ok) {
    // Оборванную серию — закрыть: остаток пойдёт по блоку. Блок, принятый с ошибкой, карты закрывают
    // по-разному: одним довольно маркера «стоп», другие ждут CMD12 (так в спецификации). Вне серии
    // CMD12 карте не вредит: она ответит «нет такой команды». А не ответит ничего — пропало питание, и
    // принятые раньше блоки она могла не дописать.
    if (closeSeries() && stopTransmission() == kNoAnswer) {
      lost_ = true;
    }
  }
  return ok;
}

bool SdBridgeCard::ptrIs(uint32_t word, uint32_t blockBytes) {
  uint32_t back = 0;
  return io_.read(io_.ctx, layout_->ptr, &back, 1) && back == (((blockBytes & 0x7FF) << 16) | (word & 0x1FF));
}

bool SdBridgeCard::putFrame(const uint8_t* block, uint32_t word) {
  static uint8_t frame[kBlock + 4];
  frame[0] = 0xFF;                      // пауза перед маркером
  frame[1] = 0xFC;                      // маркер блока серии
  memcpy(frame + 2, block, kBlock);
  const uint16_t crc = sdCrc16(block, kBlock);
  frame[kBlock + 2] = static_cast<uint8_t>(crc >> 8);
  frame[kBlock + 3] = static_cast<uint8_t>(crc);
  return txPut(frame, kBlock + 4, word);
}

bool SdBridgeCard::flush() {
  if (!seriesOpen_) {
    return true;
  }
  if (!closeSeries()) {
    return false;
  }
  if (!written()) {
    ++errors_;
    return false;
  }
  return true;
}

bool SdBridgeCard::closeSeries() {
  seriesOpen_ = false;
  // Конец серии: маркер «стоп», байт паузы, затем карта занята, пока не допишет. (0.1.198) Занятая карта
  // «стопа» не слышит и осталась бы в серии: CMD24 и CMD17 тогда без ответа, а байт 0xFC внутри любой
  // команды начинает «блок» из мусора. Поэтому сначала дождаться, пока она освободится.
  static const uint8_t stop[2] = {0xFF, 0xFD};
  uint32_t stat = 0;
  const bool stopped = waitFree() && setPtr(0, kBlock + 2) && txPut(stop, 2) && op(kXfer, 2, &stat) &&
                       op(kFill, 1, &stat) && waitFree();
  if (!stopped) {
    lost_ = true;
    ++errors_;
  }
  return stopped;
}

uint8_t SdBridgeCard::stopTransmission() {
  // байт за CMD12 — мусор (карта ещё шлёт данные), затем R1 и «занята», пока не остановится
  const uint8_t frame[7] = {0xFF, 0x40 | 12, 0, 0, 0, 0, 0x61};
  uint32_t stat = 0;
  if (!setPtr(0, kBlock + 2) || !txPut(frame, 7) || !op(kXfer, 7, &stat) || !op(kFill, 1, &stat) ||
      !waitByte(16, &stat)) {
    lost_ = true;
    return kNoAnswer;
  }
  // «Занята» ждать и при отказе в ответе (0.1.197): следующую команду занятая карта пропустит
  if (!waitFree()) {
    lost_ = true;
    return kNoAnswer;
  }
  return (stat & 2) != 0 ? kNoAnswer : static_cast<uint8_t>(stat >> 8);
}

bool SdBridgeCard::stream(uint32_t lba, uint32_t blocks, bool* crcError) {
  flush();
  closeRead();
  *crcError = false;
  if (layout_->strm == 0 || blocks == 0 || blocks > 0xFFF || !usable()) {
    return false;
  }
  const uint8_t r1 = command(18, sdhc_ ? lba : lba * kBlock, 0);
  if (r1 != 0x00) {
    ++errors_;
    stopTransmission();
    lost_ = lost_ || r1 == kNoAnswer;
    return false;
  }
  const uint32_t cmd = (kStream << 20) | kTokenBytes;
  bool ok = setPtr(0, kBlock + 2) && io_.write(io_.ctx, layout_->strm, &blocks, 1) &&
            io_.write(io_.ctx, layout_->cmd, &cmd, 1);
  // блок — ~0,22 мс на 18,6 МГц: опрос с yield между опросами (1 мс), LINK свободен для других
  const uint32_t start = io_.nowMs(io_.ctx);
  uint32_t stat = 1;
  while (ok) {
    if (!io_.read(io_.ctx, layout_->cmd, &stat, 1) || (stat >> 16) != kStatMagic) {
      ok = false;
    } else if ((stat & 1) == 0) {
      break;
    } else if (io_.nowMs(io_.ctx) - start > kOpMs + blocks) {
      ok = false;
    } else if (io_.yield != nullptr) {
      io_.yield(io_.ctx);
    }
  }
  // конец: не таймаут, последний маркер — 0xFE (маркер ошибки — поток оборвался)
  ok = ok && (stat & 2) == 0 && ((stat >> 8) & 0xFF) == 0xFE;
  *crcError = (stat & 4) != 0;
  if ((stopTransmission() & 0xFE) != 0) {
    ok = false;
  }
  if (!ok) {
    ++errors_;
  }
  return ok;
}

void SdBridgeCard::release() {
  flush();
  closeRead();
  uint32_t stat = 0;
  setCtrl(div_, false);
  op(kFill, 1, &stat);
}

}  // namespace zifi
