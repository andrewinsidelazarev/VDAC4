#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>

namespace zifi {

constexpr uint8_t kSync = 0x5A;
// Internal framing of raw SPI media DMA: AUDIO_DATA, MOD_PUT and commands the running ELF app
// enabled (setAppMediaRange), no data checksum.
constexpr uint8_t kMediaSync = 0xA6;
// Сколько байт управления запроса raw media приложение может поставить перед данными (номер
// операции, смещение — что ему нужно): прошивка кладёт их в начало тела кадра.
constexpr size_t kAppMediaPrefixMax = 8;
// Управление порции окна чтения SMB (kVfsReadMedia) перед данными.
constexpr size_t kVfsReadMediaPrefix = 6;
// Управление куска файла данных приложения (kDataPiece, 0.1.166): [номер запроса][смещение LE32].
constexpr size_t kDataPiecePrefix = 5;
constexpr size_t kMaxMediaPayload = 8192 + kAppMediaPrefixMax; // MOD_PUT adds a file offset
constexpr size_t kMaxPayload = 1024;
constexpr uint32_t kFrameTimeoutMs = 500;
// Наибольшее тело события ESP -> Z80 (kEvent*): столько вмещает очередь
// событий между ядрами.
constexpr size_t kMaxEventPayload = 63;

// Команды работающего приложения ELF, которым можно слать порции DMA без суммы (raw media):
// first..last задаёт само приложение (zm_core_t::link_media, ABI 1.13), first > last — ни одной;
// при выгрузке приложения — снова ни одной. Без явного разрешения такие порции принимаются
// только звуком и модулями: команды записи файлов данных без проверки не получают. Исключение —
// чтение SMB с карты Evo (kVfsReadMedia, 0.1.131): «быстрый путь как в плеерах», по слову
// пользователя 12.11.2026 — без суммы, ради скорости. Так же — куски файлов данных приложений
// с карты Evo (kDataPiece, 0.1.166): тот же путь, что у их доставки на флешку (MOD_PUT).
// Встроены в заголовок: их зовут и канал SPI, и разбор кадров, и приложение — без лишних связей
// между единицами сборки (тесты собирают их порознь).
inline std::atomic<uint16_t> appMediaRangeValue{0x0100};   // first << 8 | last; 1..0 — ни одной
inline void setAppMediaRange(uint8_t first, uint8_t last) {
  appMediaRangeValue.store(static_cast<uint16_t>(first << 8 | last), std::memory_order_release);
}
inline bool appMediaCommand(uint8_t command) {
  const uint16_t range = appMediaRangeValue.load(std::memory_order_acquire);
  return command >= (range >> 8) && command <= (range & 0xFF);
}

enum Command : uint8_t {
  kEcho = 0x00,
  kWifiConnect = 0x01,
  kSysInfo = 0x02,
  kWifiIni = 0x03,
  kPing = 0x04,
  kGetStep = 0x05,
  kFtpStart = 0x06,
  kFtpStop = 0x07,
  kUpdateStart = 0x08,
  kUpdateStop = 0x09,
  kFtpRamStats = 0x0A,
  kSmbStart = 0x0B,
  kSmbStop = 0x0C,
  kOnlineUpdate = 0x0D,
  kOnlineUpdateCheck = 0x0E,
  kSysReset = 0x0F,
  kNetOpen = 0x10,
  kNetSend = 0x11,
  kNetRecv = 0x12,
  kNetClose = 0x13,
  kNetHttpGet = 0x14,
  // Виртуальный диск VDAC4 VFS (zifi/vdisk_service.hpp): устройство 6 WC вместо SD2.
  kVdiskInfo = 0x15,
  kVdiskRead = 0x16,   // [lba LE32][смещение LE16][длина <= 248]
  kVdiskReset = 0x17,
  kVdiskWrite = 0x18,  // [lba LE32][данные 512]: только SD2 = карта Tang
  kVdiskMode = 0x19,   // [0 — том VFS, 1 — карта Tang посекторно]
  kVdiskReadN = 0x1E,  // (0.1.127) [lba LE32][секторов 1…255][режим] -> по сектору два кадра 0x9E
  // Обновление всей платы VDAC4 из сети (с 0.1.201 — с Git-сервера автора платы, прежде с GitHub; плагин VDAC4 Online Update 2, VDAC4UPD.WMF; устройство —
  // Network/Online Update/DESIGN.md): прошивки ESP и BL616, слоты flash ПЛИС, CORES на карте Tang,
  // плагины и модули ESP на карте Evo. START: [флаги] (бит 0 — и карта Evo); APPLY: номера строк
  // по байту; STOP; SYNC — список и последнее состояние заново. События — коды kEventWcuState и
  // kEventWcuEntry с форматом строки обновлятора платы (Docs/PROTOCOL.md): сеанс у ESP один.
  kVupStart = 0x1A,
  kVupApply = 0x1B,
  kVupStop = 0x1C,
  kVupSync = 0x1D,
  kNetPing = 0x20,
  kNetIpConfig = 0x21,
  kNetNtp = 0x22,
  kNetProxyStatus = 0x23,
  // Запись погоды для заставки WC: место из zifi.ini (country:, zip:),
  // payload пуст. Ответ kRespWeatherGet, формат в weather_parse.hpp.
  kWeatherGet = 0x24,
  // Проверка и обновление Wild Commander по каталогу его репозитория (с 0.1.202 — зеркало на Git-сервере
  // автора платы, прежде GitHub; плагин
  // VDAC4WCU.WMF). START: [repo]\0[ветка]\0[каталог]\0[защищённые пути]\0\0;
  // затем ESP сам читает SD через VFS-запросы и шлёт kEventWcuState/Entry.
  // APPLY: номера файлов по байту; STOP завершает сеанс.
  kWcuStart = 0x25,
  kWcuApply = 0x26,
  kWcuStop = 0x27,
  // Выдать заново все строки списка и последнее состояние: плагин заметил,
  // что событие потерялось (дыра в номерах, итог не пришёл).
  kWcuSync = 0x28,
  // Часы ESP по часам Evo (плагин NTP Time Sync, когда NTP не ответил):
  // [год LE16][месяц][число][часы][минуты][секунды] — местное время по time: из zifi.ini.
  kSysClock = 0x29,
  // Папка программы Evo на SD — path.cfg во flash ESP (path_table.hpp). Программа берёт её
  // по имени и серийному номеру тома FAT32, проверяет в ней свои файлы и, если их там нет,
  // ищет по карте и записывает найденную. Ответ сразу, без ACK.
  // GET: [серийный LE32][имя, 0] -> kRespPathGet [1 — есть / 0 — нет][кластер LE32].
  // SET: [серийный LE32][кластер LE32][имя, 0] -> kRespPathSet [1 — записано / 0 — нет].
  kPathGet = 0x2A,
  kPathSet = 0x2B,
  // Ядра ПЛИС для кэша BL616 на microSD Tang (/CORES/, core_store.hpp; плагин VDAC4 Cores):
  // CORE_LIST → [1][число][записи: имя 16 байт, длина LE32, флаги: 0 — есть ИМЯ.ELF] или
  // [0][текст ошибки, 0]; CORE_APP [имя, 0] — слой ESP ядра: ИМЯ.ELF с SD Tang в кэш модулей и
  // запуск (своего ELF нет — встроенный общий слой «CORE») → [итог int8][приложение, 0][версия, 0]
  kCoreList = 0x2C,
  kCoreApp = 0x2D,
  // Окно проигрывателя (PLAYER.ELF): спектр или уровни каналов, позиция,
  // длительность. Не #3E: этот код у kLinkProbe, его перехватывает ядро.
  kAudioView = 0x2F,

  // Звук платы VDAC4 (I2S -> PCM5102). Все команды отвечают сразу, без ACK:
  // поток MP3 идёт кадрами AUDIO_DATA, и лишний кадр на каждый был бы обузой.
  // Форматы — Docs/VDAC4.md. Прошивка переходника ZiFi этих команд не знает.
  kAudioOpen = 0x30,    // начать поток MP3
  kAudioData = 0x31,    // данные аудио: до 1024 байт в кадре, до 8192 через raw DMA
  kAudioClose = 0x32,   // [0] оборвать, [1] доиграть накопленное
  kAudioStatus = 0x33,
  kAudioTone = 0x34,    // [каналы][частота LE16][мс LE16][уровень]
  kAudioVolume = 0x35,  // [0..255]
  kAudioPause = 0x36,   // [1] пауза, [0] продолжить
  kAudioProbe = 0x37,   // тест линий ЦАП: напряжения на BCK, LRCK, DIN
  kAudioSeek = 0x38,    // модуль: [шаг по таблице порядка, со знаком]
  kAudioFlush = 0x39,   // MP3 после перемотки: [время нового места, мс LE32]
  kAudioInfo = 0x3A,    // формат, каналы, длина и название того, что играет
  kAudioCover = 0x3B,   // кусок метки ID3 для обложки: [смещение LE32][данные]
  kAudioThumb = 0x3C,   // миниатюра обложки: [часть 0..3]
  // Картинка файлом из папки трека (cover.jpg) — команда приложения PLAYER.ELF.
  kAudioPicture = 0x3D, // [длина файла LE32][смещение LE32][данные]
  kAudioTags = 0x3F,    // метки: название, исполнитель, альбом, год, номер

  // Модули ESP (приложения и декодеры — ELF из /WC/ESP/, modules/sdk): доставка
  // в кэш flash и запуск приложения (ModuleApp, Docs/VDAC4.md).
  // Флаги MOD_QUERY: бит 0 — ресурс (банк SF2, ПЗУ); бит 1 — ядро ПЛИС ИМЯ.BIN с карты Evo
  // (0.1.164): кэш на флешке USB /cores, без флешки — кэш ядер BL616; грузит его core_load
  // (core_store.hpp).
  kModQuery = 0x69,     // [флаги][длина LE32][время FAT LE32][имя, 0]; флаг 0x04 — ещё [приложение, 0]
                        // и (0.1.166) [номер файла у программы Z80] — она умеет читать его по запросу
  kModPut = 0x6A,       // [смещение LE32][данные]
  kModCommit = 0x6B,
  kAppStart = 0x6C,     // [имя, 0]
  kAppStop = 0x6D,
  // Файлы данных приложения по запросу (0.1.166 — без флешки, 0.1.167 — всегда, если программа Z80
  // назвала номер файла; app_data_files.hpp): MOD_QUERY ответил 5 — файл остался на карте Evo. Приложение читает — ESP шлёт событие kEventDataRead [номер запроса]
  // [номер файла][смещение LE32][длина LE16] (смещение кратно 512, длина до 32 КБ); программа Z80
  // отвечает кусками kDataPiece [номер запроса][смещение LE32][данные] по порядку — быстрым путём DMA
  // до 8 КБ или кадрами; кусок без данных — не прочитала. Ответа на kDataPiece нет: не дошло за
  // 4 с — ESP спрашивает снова (до трёх раз) с новым номером запроса.
  kEventDataRead = 0x6E,
  kDataPiece = 0x6F,

  // Наладка платы VDAC4: проверка обмена через DMA ведомого SPI (команды
  // 03/04 контроллера и DMA TS-Config на стороне Evo). Тело: [действие]
  // [длина LE16][зерно узора]; действия — SpiLink::DmaProbe. Ответ сразу, без ACK.
  kLinkProbe = 0x3E,

  kVfsStat = 0x40,
  kVfsOpenDir = 0x41,
  kVfsReadDir = 0x42,
  kVfsFsInfo = 0x43,
  kVfsFatWindow = 0x44,

  // Регистры Tang по LINK (tang_link.hpp) — для плагина настроек видео. Ответ сразу, без ACK.
  // READ: [адрес LE16][число слов 1…16] -> kRespTangRead [1 — прочитано / 0 — нет LINK]
  // [слова LE32]. WRITE: [адрес LE16][число слов][слова LE32] -> kRespTangWrite [1 / 0].
  // Писать можно только регистры настроек SCRATCH 0x3C, CTRL 0x40, ADJUST 0x44, UI_KEY 0x50
  // (нажатия для меню Tang, ядро 1.3) и таблицу поправок 0x60…0x7C: мост к flash Tang
  // (0x48, 0x80…) с Z80 недоступен.
  kTangRead = 0x45,
  kTangWrite = 0x46,
  kVfsOpen = 0x50,
  kVfsRead = 0x51,
  kVfsWriteLegacy = 0x52,
  kVfsClose = 0x53,
  kVfsDelete = 0x54,
  kVfsMkdir = 0x55,
  kVfsBlock = 0x56,
  kVfsWriteWindow = 0x57,
  kVfsReadWindow = 0x58,
  kVfsRename = 0x59,
  kVfsExtend = 0x5A,
  kVfsSeek = 0x5B,
  kVfsSetEof = 0x5C,
  kVfsMoveRename = 0x5D,
  kVfsSetMetadata = 0x5E,
  // (0.1.131) Порция окна чтения SMB быстрым путём плееров: raw media DMA до 8 КиБ без суммы —
  // [признаки][номер][смещение LE16][длина окна LE16] и данные. Только если плагин объявил это
  // в OPEN (бит 3) и ESP попросила (4-й байт READ_WINDOW).
  kVfsReadMedia = 0x5F,

  kEventFtpClient = 0x60,
  kEventFtpCommand = 0x61,
  kEventSmbClient = 0x62,
  kEventSmbCommand = 0x63,
  // Ход текущей передачи файла отдельной строкой. Идёт редко и с готовым
  // текстом, поэтому плагину не нужно ни считать байты, ни делить их.
  kEventSmbProgress = 0x64,
  // [этап][проценты] автономной загрузки firmware.bin с сервера обновлений.
  kEventOnlineUpdateProgress = 0x65,
  // Готовая ASCII-шкала уровня Wi-Fi для поля Status FTP/SMB-плагина. Отдельное
  // событие не вызывает SYS_INFO и не смешивается с его диагностическим текстом.
  kEventWifiSignal = 0x66,
  // Обновлятор WC: [этап][текущий LE16][всего LE16][процент][текст] и запись
  // файла [номер][состояние][флаги][длина на SD LE24][длина на сервере LE24]
  // [путь]; путь длиннее события — его хвост. Формат — Docs/PROTOCOL.md.
  kEventWcuState = 0x67,
  kEventWcuEntry = 0x68,

  kRespSysInfo = 0x82,
  kRespWifiConnect = 0x81,
  kRespWifiIni = 0x83,
  kRespGetStep = 0x85,
  kRespFtpStart = 0x86,
  kRespFtpStop = 0x87,
  kRespUpdateStart = 0x88,
  kRespUpdateStop = 0x89,
  kRespFtpRamStats = 0x8A,
  kRespSmbStart = 0x8B,
  kRespSmbStop = 0x8C,
  kRespOnlineUpdate = 0x8D,
  kRespOnlineUpdateCheck = 0x8E,
  kRespNetOpen = 0x90,
  kRespNetSend = 0x91,
  kRespNetRecv = 0x92,
  kRespNetClose = 0x93,
  kRespNetHttpGet = 0x94,
  kRespNetIpConfig = 0xA0,
  kRespNetPing = 0xA1,
  kRespNetNtp = 0xA2,
  kRespNetProxyStatus = 0xA3,
  kRespWeatherGet = 0xA4,
  kRespWcuStart = 0xA5,  // [1 — сеанс запущен]
  kRespWcuApply = 0xA6,  // [1 — принято]
  kRespWcuStop = 0xA7,   // [1 — сеанс остановлен]
  kRespSysClock = 0xA9,  // [1 — часы ESP выставлены, 0 — время негодное]
  kRespPathGet = 0xAA,   // [1 — есть / 0 — нет][кластер LE32]
  kRespPathSet = 0xAB,
  kRespCoreList = 0xAC,
  kRespCoreApp = 0xAD,   // [1 — записано / 0 — нет]
  kRespVdiskInfo = 0x95,   // [итог][флаги][поколение LE32][секторов LE32][источников]
  kRespVdiskRead = 0x96,   // [итог][данные]
  kRespVdiskReset = 0x97,  // [итог][поколение LE32]
  kRespVdiskWrite = 0x98,  // [итог]
  kRespVdiskMode = 0x99,   // [итог][флаги][секторов LE32]
  kRespVdiskData = 0x9E,   // READN: 256 байт половины сектора; 1 байт — итог отказа (серия кончилась)
  kRespVupStart = 0x9A,    // [1 — сеанс запущен]
  kRespVupApply = 0x9B,    // [1 — принято]
  kRespVupStop = 0x9C,     // [1 — сеанс остановлен]
  kRespVupSync = 0x9D,     // [1 — повтор списка поставлен в очередь]
  kRespTangRead = 0xC5,  // [1 — прочитано / 0 — LINK к Tang не работает][слова LE32]
  kRespTangWrite = 0xC6, // [1 — записано / 0 — нет LINK или регистр не настройка]
  kRespWcuSync = 0xA8,   // [1 — повтор списка поставлен в очередь]
  kRespAudioView = 0xAF,    // [вид][число][длительность с LE16][позиция с LE16][значения 0..12]
  kRespAudioOpen = 0xB0,    // [1 — поток открыт][свободно LE32]
  kRespAudioData = 0xB1,    // [1 принято / 0 нет места / 2 поток закрыт][свободно LE32]
  kRespAudioClose = 0xB2,   // [1]
  kRespAudioStatus = 0xB3,  // запись состояния, 32 байта (до 0.1.20 — 24)
  kRespAudioTone = 0xB4,    // [1 — тон запущен]
  kRespAudioVolume = 0xB5,  // [1]
  kRespAudioPause = 0xB6,   // [1]
  kRespAudioProbe = 0xB7,   // [1 — измерено / 0 — идёт звук][24 байта, мВ/20]
  kRespAudioSeek = 0xB8,    // [1 — перешёл][позиция LE16]
  kRespAudioFlush = 0xB9,   // [1 — очередь пуста][свободно LE32]
  kRespAudioInfo = 0xBA,    // [формат][каналы][длина LE16][название, 0]
  kRespAudioCover = 0xBB,   // [0 — шли с места / 1 — собрана / 2 — нет][место LE32][свободно LE32]
  kRespAudioThumb = 0xBC,   // [0 — сводится / 1 — вот / 2 — нет][часть][512 байт]
  kRespAudioPicture = 0xBD, // [0 — шли дальше / 1 — собрана / 2 — нет][принято LE32][свободно LE32]
  kRespAudioTags = 0xBF,    // [название, 0][исполнитель, 0][альбом, 0][год, 0][номер, 0]
  kRespModQuery = 0xE9,     // [0 есть / 1 шли / 2 нет места / 3 плохое имя][свободно LE32]
  kRespModPut = 0xEA,       // [1 принято / 0 не то место][принято всего LE32]
  kRespModCommit = 0xEB,    // [1 положен / 0 нет]
  kRespAppStart = 0xEC,     // [итог int8][имя, 0][версия, 0]
  kRespAppStop = 0xED,      // [1]
  // [итог][действие][длина LE16][несовпавших байтов LE16][первый несовпавший LE16]
  kRespLinkProbe = 0xBE,
  kReady = 0xF0,
  kError = 0xEE,
  kAck = 0xFE,
};

// Команда 0x6F — кусок файла данных приложения (0.1.166), только если в ней есть управление куска:
// [номер запроса][смещение LE32], kDataPiecePrefix байт; пустой кусок («не прочитала») — ровно эти 5.
// Короче — не кусок. Тем же номером 0x6F плагин VDAC4 Cores с октября 2026 отвечает слою ядра (C64,
// NES, MD, AMIGA; диапазон команд слоёв 6E..7E) итогом запроса к карте Evo — ровно один байт [код].
// С 0.1.166 по 0.1.195 прошивка забирала себе любой 0x6F, и этот ответ до слоя не доходил (C64:
// «plugin does not answer SS_GAME», записи дисковода на карту Evo не шли); с 0.1.196 короткий 0x6F
// идёт приложению обычным путём (ModuleApp::handleCommand → app->command).
constexpr bool isDataPiece(uint8_t command, size_t length) {
  return command == kDataPiece && length >= kDataPiecePrefix;
}

enum OnlineUpdateRelation : uint8_t {
  kOnlineUpdateSame = 0,
  kOnlineUpdateNewer = 1,
  kOnlineUpdateOlder = 2,
  kOnlineUpdateDifferent = 3,
};

struct PacketView {
  uint8_t command = 0;
  const uint8_t* data = nullptr;
  uint16_t length = 0;
};

class FrameParser {
 public:
  FrameParser();

  bool feed(uint8_t byte, uint32_t nowMs, PacketView& packet);
  bool checkTimeout(uint32_t nowMs);
  void reset();

  uint32_t badChecksumCount() const { return badChecksumCount_; }
  uint32_t resyncCount() const { return resyncCount_; }

 private:
  enum State : uint8_t { kWaitSync, kCommand, kLengthLow, kLengthHigh, kData, kChecksum };

  State state_;
  bool rawMedia_;
  uint8_t command_;
  uint16_t length_;
  uint16_t position_;
  uint8_t checksum_;
  uint32_t lastByteMs_;
  uint32_t badChecksumCount_;
  uint32_t resyncCount_;
  uint8_t payload_[kMaxMediaPayload];
};

using ByteWriter = bool (*)(void* context, const uint8_t* data, size_t length);

bool writeFrame(ByteWriter writer, void* context, uint8_t command,
                const uint8_t* data = nullptr, uint16_t length = 0);

uint16_t crc16CcittFalse(const uint8_t* data, size_t length);
uint16_t crc16CcittFalseUpdate(uint16_t crc, const uint8_t* data,
                               size_t length);
uint32_t crc32IsoHdlc(const uint8_t* data, size_t length);

inline uint16_t readLe16(const uint8_t* data) {
  return static_cast<uint16_t>(data[0]) |
         (static_cast<uint16_t>(data[1]) << 8);
}

inline uint32_t readLe32(const uint8_t* data) {
  return static_cast<uint32_t>(data[0]) |
         (static_cast<uint32_t>(data[1]) << 8) |
         (static_cast<uint32_t>(data[2]) << 16) |
         (static_cast<uint32_t>(data[3]) << 24);
}

inline void writeLe16(uint8_t* data, uint16_t value) {
  data[0] = static_cast<uint8_t>(value);
  data[1] = static_cast<uint8_t>(value >> 8);
}

inline void writeLe32(uint8_t* data, uint32_t value) {
  data[0] = static_cast<uint8_t>(value);
  data[1] = static_cast<uint8_t>(value >> 8);
  data[2] = static_cast<uint8_t>(value >> 16);
  data[3] = static_cast<uint8_t>(value >> 24);
}

}  // namespace zifi
