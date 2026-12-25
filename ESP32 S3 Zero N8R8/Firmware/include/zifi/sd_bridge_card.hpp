#pragma once

#include <stddef.h>
#include <stdint.h>

namespace zifi {

// microSD самой Tang Nano 20K через мост ядра TS-Config 1.30 (fpga/vdac2/rtl/fb_sdspi.sv):
// карта в режиме SPI, мост делает побайтный обмен, ожидание ответа и приём блока за маркером;
// протокол SD — здесь. Код переносимый: LINK и время — через SdBridgeIo (на ESP — tang::read/
// write; на ПК — модель моста и карты, tests/sd_bridge_host.cpp).
//
// Регистры моста (LINK): 0x100 SD_CTRL, 0x104 SD_PTR, 0x108 SD_CMD / SD_STAT; буферы TX и RX —
// окно 0x2000…0x27FC (запись — TX, чтение — RX), байт 0 — старший байт слова. В ядре видео 1.47
// (там 0x100… и окно 0x2000 — звук) — 0x110…, TX в окне 0x2000 (16 слов: только команды), RX — 0x3000,
// и операция STREAM: блоки CMD18 мимо ESP — в медиа-FIFO ядра (stream). Раскладку выбирает
// вызывающий (setLayout) по ядру на LINK.
//
// Блок — 512 байтов. Чтение нескольких блоков или продолжение прошлого — серией CMD18 (0.1.197):
// карта шлёт блоки подряд, а мост принимает следующий, пока ESP забирает прошлый. Одиночный блок
// вразброс — CMD17. CRC16 сверяется; сбой посреди серии — серия закрывается, и этот блок читается
// прежним путём, CMD17 с повторами. Запись — CMD24 с CRC16, ответ данных и ожидание конца записи; несколько блоков — серией CMD25
// (0.1.137), при отказе посреди серии остаток — по одному блоку; кадр следующего блока серии
// готовится, пока мост передаёт текущий (0.1.139). SDSC адресуется байтами, SDHC и SDXC — блоками.
//
// Карта после блока и после конца серии занята — пишет свою flash; ждать её до 5 с (0.1.198, waitFree).
// Занятая карта не слышит ничего, поэтому «стоп» серии и команды — только свободной. Замолчала или
// не дописала — lost_: следующее обращение подключает её заново (reattach), а запись, которую она могла
// потерять, возвращает false. CRC команд и блоков сверяет и сама карта (CMD59).
struct SdBridgeIo {
  void* ctx;
  bool (*read)(void* ctx, uint32_t address, uint32_t* words, size_t count);         // до 16 слов
  bool (*write)(void* ctx, uint32_t address, const uint32_t* words, size_t count);  // до 16 слов
  uint32_t (*nowMs)(void* ctx);
  // Отдать процессор, пока операция моста ждёт (конец записи блока — до сотен мс): без этого запись
  // файла держит ядро ESP дольше сторожевого таймера задач (5 с). nullptr — не нужно (ПК).
  void (*yield)(void* ctx);
};

// Раскладка моста в ядре: адреса LINK (байтовые)
struct SdBridgeLayout {
  uint32_t ctrl, ptr, cmd;      // SD_CTRL, SD_PTR, SD_CMD / SD_STAT
  uint32_t strm;                // SD_STRM операции STREAM; 0 — её нет
  uint32_t txWindow, rxWindow;  // окно TX (запись) и RX (чтение)
  uint32_t txWords;             // слов TX: меньше 129 — блок не записать (ядро видео)
};
// TS-Config 1.30+, NES 0.7+, Amiga, Mega Drive и прочие ядра с мостом по прежним адресам
extern const SdBridgeLayout kSdLayoutStd;
// Ядро видео 1.47+ (личность 05, HAS_VIDEO): только чтение и STREAM в медиа-FIFO
extern const SdBridgeLayout kSdLayoutVideo;

class SdBridgeCard {
 public:
  static constexpr uint32_t kRegCtrl = 0x100;
  static constexpr uint32_t kRegPtr = 0x104;
  static constexpr uint32_t kRegCmd = 0x108;
  static constexpr uint32_t kWindow = 0x2000;
  static constexpr uint32_t kStatMagic = 0x5D01;
  static constexpr uint32_t kBlock = 512;

  explicit SdBridgeCard(const SdBridgeIo& io) : io_(io) {}

  // Раскладка ядра на LINK (по умолчанию — kSdLayoutStd). Ядро сменилось — снова init().
  void setLayout(const SdBridgeLayout& layout) { layout_ = &layout; }
  const SdBridgeLayout& layout() const { return *layout_; }

  // Мост есть (SD_STAT[31:16] = 0x5D01; в ядре FT812 и до 1.30 его нет).
  bool present();
  // Карта: 80 тактов, CMD0, CMD8, ACMD41, CMD58, CSD — объём; затем быстрый SCK (≤ 25 МГц).
  // nullptr — готова; иначе — что не так.
  const char* init();
  // Та же карта — заново, том на ней остаётся в силе (0.1.198): init() и сверка паспорта CID. В слоте
  // другая карта — отказ, и ready() = false, пока её не подключат через init().
  const char* reattach();
  bool ready() const { return ready_; }
  bool crcChecked() const { return crcOn_; }   // карта сверяет CRC сама
  bool highCapacity() const { return sdhc_; }
  uint32_t sectors() const { return sectors_; }
  uint32_t sckKhz() const { return sckKhz_; }

  bool read(uint32_t lba, uint8_t* data, uint32_t count);
  bool write(uint32_t lba, const uint8_t* data, uint32_t count);   // TX мал (ядро видео) — false
  // Поток (ядро видео 1.47, операция STREAM): CMD18 с блока lba, blocks целых блоков (1…4095) — в
  // медиа-FIFO ядра, в конце CMD12. Ход операции опрашивается с yield между опросами: LINK не
  // занят на всё время потока (звук и оверлеи ядра идут). *crcError — в каком-то блоке CRC16 не
  // сошёлся (данные уже в FIFO: повтора нет). false — STREAM нет, карта не ответила или поток
  // оборвался (сколько блоков ушло — не известно: поток начинать заново).
  bool stream(uint32_t lba, uint32_t blocks, bool* crcError);
  // CS неактивен (между сеансами карта не держит шину); открытую серию — закрыть
  void release();
  // Закрыть открытую серию записи CMD25 (0.1.138): маркер «стоп» и конец «занята». Серия остаётся
  // открытой между вызовами write(), пока запись идёт подряд; её закрывает и любая другая
  // операция с картой. FatFs зовёт это по CTRL_SYNC (закрытие файла). false — карта не дописала.
  bool flush();
  // Серия записи CMD25 открыта (карта ждёт следующий блок или «стоп»)
  bool writing() const { return seriesOpen_; }
  // Серия чтения CMD18 открыта (0.1.197): карта ждёт тактов, чтобы отдать следующий блок. Серия
  // остаётся открытой между вызовами read(), её закрывает любая другая операция с картой.
  bool reading() const { return readOpen_; }
  void closeRead();

  // Счётчики: повторов чтения по CRC, ошибок
  uint32_t crcRetries() const { return crcRetries_; }
  uint32_t errors() const { return errors_; }
  // Сколько раз серия чтения CMD18 оборвалась и блок пришлось читать отдельно
  uint32_t readBreaks() const { return readBreaks_; }
  // Сколько раз карту пришлось подключать заново (0.1.198)
  uint32_t revives() const { return revives_; }

 private:
  static constexpr uint32_t kXfer = 0, kFill = 1, kWait = 2, kReadOp = 3, kBusy = 4, kStream = 5;
  // Кадр блока серии — 516 байтов (129 слов); второй кадр — с этого слова TX (0.1.139)
  static constexpr uint32_t kFrameWords = 129;
  static constexpr uint32_t kTwinWord = 256;
  // Кадр блока серии (0xFF, маркер 0xFC, 512 байтов, CRC16) — в TX моста со слова word
  bool putFrame(const uint8_t* block, uint32_t word);
  // Блоки в серию CMD25 (открыть, если не открыта; 0.1.137/0.1.138). done — сколько блоков карта
  // приняла; opened — серию карта открыла; false — серия оборвана (и уже закрыта).
  bool writeMulti(uint32_t lba, const uint8_t* data, uint32_t count, uint32_t& done, bool& opened);
  bool seriesOpen_ = false;             // CMD25 открыта: следующий блок серии — seriesNext_
  uint32_t seriesNext_ = 0;

  // Серия чтения CMD18 (0.1.197). Буфер RX моста — 512 слов, блок с CRC16 — 129: блоки ложатся по
  // очереди в две его половины, со слова 0 и kTwinWord.
  // Блоки подряд с lba; ahead — и после последнего просить у карты следующий (вызывающий читает
  // подряд, он скоро понадобится). Сколько блоков прочитано; меньше count — серия уже закрыта.
  uint32_t readSeries(uint32_t lba, uint8_t* data, uint32_t count, bool ahead);
  // Мосту — принять следующий блок серии в половину readWord_. false — мост команду не понял.
  bool fetch();
  bool readOpen_ = false;               // CMD18 открыта: следующий блок для вызывающего — readNext_
  bool fetching_ = false;               // мост принимает блок readNext_ (или уже принял)
  uint32_t readNext_ = 0;
  uint32_t readWord_ = 0;               // в какую половину RX идёт блок readNext_
  uint32_t readEnd_ = UINT32_MAX;       // блок за последним прочитанным: чтение с него — подряд
  uint32_t lastYieldMs_ = 0;            // когда операция моста последний раз отдавала процессор

  bool setCtrl(uint32_t div, bool cs);
  bool setPtr(uint32_t word, uint32_t blockBytes);
  // операция; *stat — SD_STAT после неё. opStart — только запустить, opWait — дождаться конца
  // (между ними можно писать в TX то, что мост сейчас не передаёт).
  bool op(uint32_t kind, uint32_t count, uint32_t* stat);
  bool opStart(uint32_t kind, uint32_t count);
  bool opWait(uint32_t* stat);
  // байты — в TX со слова word
  bool txPut(const uint8_t* bytes, uint32_t count, uint32_t word = 0);
  bool rxGet(uint8_t* bytes, uint32_t count, uint32_t word = 0);   // со слова word
  // команда: R1 (0xFF — ответа нет)
  uint8_t command(uint8_t index, uint32_t arg, uint8_t crc);       // искажённую в пути — повторить
  uint8_t commandOnce(uint8_t index, uint32_t arg, uint8_t crc);
  uint8_t appCommand(uint8_t index, uint32_t arg);
  bool waitFree();             // дождаться, пока карта допишет (до 5 с)
  bool usable();               // карта готова; потерянную — подключить заново
  bool ptrIs(uint32_t word, uint32_t blockBytes);   // PTR моста — тот, что записали
  bool readBlock(uint32_t lba, uint8_t* data);   // CMD17, до трёх попыток
  bool writeBlock(uint32_t lba, const uint8_t* data);
  // CMD9 — CSD, CMD10 — CID: 16 байтов, до трёх попыток; *intact — CRC16 сошёлся
  bool readRegister(uint8_t index, uint8_t out[16], bool* intact);
  uint8_t stopTransmission();  // CMD12: команда, байт мусора, R1, конец «занята»; ответ — R1
  bool closeSeries();          // маркер «стоп» серии CMD25 и конец «занята»
  bool written();              // CMD13: карта дописала без сбоя
  bool waitByte(uint32_t count, uint32_t* stat);    // WAIT моста, повтор пропавшей команды

  const SdBridgeIo& io_;
  const SdBridgeLayout* layout_ = &kSdLayoutStd;
  uint32_t clk10k_ = 0;
  uint32_t divFast_ = 0;
  uint32_t div_ = 0xFF;      // полупериод SCK − 1, что сейчас в SD_CTRL
  bool ready_ = false;
  bool lost_ = false;        // карта замолчала или не дописала: перед следующей командой — reattach
  bool crcOn_ = false;       // CMD59 принята
  uint8_t cid_[16] = {};     // паспорт карты; нули — не прочитан
  bool sdhc_ = false;
  uint32_t sectors_ = 0;
  uint32_t sckKhz_ = 0;
  uint32_t crcRetries_ = 0;
  uint32_t errors_ = 0;
  uint32_t readBreaks_ = 0;
  uint32_t revives_ = 0;
};

// CRC16-CCITT (полином 0x1021, начальное 0) блока данных SD и CRC7 команды
uint16_t sdCrc16(const uint8_t* data, size_t size);
uint8_t sdCrc7(const uint8_t* data, size_t size);

}  // namespace zifi
