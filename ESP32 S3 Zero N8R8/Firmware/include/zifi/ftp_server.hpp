#pragma once

#include <WiFi.h>

#include <stddef.h>
#include <stdint.h>

#include "zifi/vfs_bridge.hpp"

namespace zifi {

// FTP-сервер с несколькими управляющими сессиями. Сокеты принадлежат сетевой
// задаче ядра 0, а единственный VFS-тракт последовательно обслуживает файловые
// команды через владельца канала на ядре 1.
class FtpServer {
 public:
  static constexpr size_t kMaxSessions = 3;
  static constexpr uint16_t kPassivePort = 2122;
  static constexpr uint16_t kLastPassivePort =
      kPassivePort + static_cast<uint16_t>(kMaxSessions) - 1;
  using EventSink = bool (*)(void* context, uint8_t command,
                             const uint8_t* data, uint16_t length);

  FtpServer(VfsBridge& bridge, EventSink eventSink, void* eventContext);

  // Тело команды — как его шлёт плагин VDAC4FTP.WMF:
  // [port LE16][user\0][password\0][возможности плагина][том], хвост необязателен.
  // Возможности (с VDAC4FTP 0.18): бит 0 — DELETE плагина удаляет и пустой каталог.
  // Том (0.1.184): Volume ниже; без байта — том WC, как прежде.
  bool start(const uint8_t* payload, uint16_t length,
             uint16_t& actualPort, char* error, size_t errorSize);

  // Что отдаёт FTP (0.1.184; пользователь: «FTP сервер при старте если находит SD-Card Tang
  // и/или Flash Drive ESP должен выводить список выбора что расшаривать»): том WC — карта Evo,
  // как прежде, весь обмен через Z80; microSD Tang и флешка в USB-C ESP32 — местные источники
  // моста VFS (attachLocal, те же, что у шар SMB TANG и USB), их файлы ESP читает сама.
  enum Volume : uint8_t {
    kVolumeEvo = 0,
    kVolumeTang = 1,
    kVolumeUsb = 2,
    kVolumeCount = 3,
    // Байт тома #FF — только вопрос «какие тома есть»: сервер не запускается.
    kVolumeQuery = 0xFF,
  };
  using VolumeProbe = bool (*)(void* context);
  // Местный том: корень его источника у моста VFS и проба «том есть сейчас».
  void setLocalVolume(uint8_t volume, const char* root, VolumeProbe probe, void* context);
  // Тома, которые есть сейчас: бит N — том N (бит 0, том WC, есть всегда).
  uint8_t availableVolumes() const;
  // FTP_START с байтом тома kVolumeQuery — вопрос о томах, а не запуск.
  static bool isVolumeQuery(const uint8_t* payload, uint16_t length);
  // Том, который отдаёт запущенный сервер.
  uint8_t volume() const { return volume_; }
  void stop();
  void poll();

  // Пояс из zifi.ini (time:, целые часы). В FAT хранится местное время, а
  // MDTM, MFMT и MLSD по RFC 3659 передают UTC: пояс нужен для перевода.
  void setTimezoneHours(int8_t hours) {
    timezoneSeconds_ = static_cast<int32_t>(hours) * 3600;
  }

  bool running() const { return running_; }
  uint16_t port() const { return port_; }
  size_t makeRamStats(uint8_t* output, size_t capacity) const;

 private:
  static constexpr size_t kMaxLine = 512;
  static constexpr size_t kMaxPath = 255;
  static constexpr size_t kDataChunk = 1024;
  // RMD: имена одного прохода по каталогу ([признак каталога][имя][0]…) — в PSRAM.
  static constexpr size_t kRemoveNamesBytes = 4096;
  static constexpr uint8_t kPluginCapRemoveDirectory = 0x01;
  // (0.1.187) Перекодировка имён для клиента без OPTS UTF8 ON (Проводник Windows — CP1251): аргумент
  // команды, переведённый в UTF-8 (CP1251 → до 3 байт на знак), и имя для ответа. Буфер — в PSRAM, берётся
  // при первой перекодировке: внутренней памяти у ESP мало.
  static constexpr size_t kArgumentUtf8Bytes = kMaxLine * 3 + 1;
  static constexpr size_t kClientNameBytes = 512;

  using WaitHook = void (*)(void* context);

  // LIST — строки в духе «ls -l», NLST — только имена, MLSD — факты RFC 3659.
  enum class ListFormat : uint8_t { kLong, kNames, kMachine };

  struct Session {
    Session();

    WiFiServer passiveServer;
    WiFiClient controlClient;
    WiFiClient dataClient;

    bool active;
    bool passiveListening;
    bool loggedIn;
    bool userAccepted;
    bool discardLine;
    bool activeEndpointSet;
    bool pendingCommand;
    // (0.1.187) Имена клиенту — в UTF-8 (OPTS UTF8 ON или он сам прислал имя в UTF-8), иначе в CP1251
    bool utf8Names;
    uint16_t passivePort;
    uint16_t activePort;
    IPAddress activeAddress;
    uint32_t lastControlActivityMs;

    char cwd[kMaxPath + 1];
    char line[kMaxLine + 1];
    size_t lineLength;
    char pendingLine[kMaxLine + 1];
  };

  struct StoreWaitContext {
    FtpServer* server;
    Session* session;
  };

  void acceptControl();
  void serviceSessions(Session* excluded = nullptr);
  void receiveControl(Session& session);
  void dispatchCommand(Session& session, char* line);
  void executeCommand(Session& session, char* line);
  void runPendingCommand();
  void dropControl(Session& session, const char* reason = nullptr);
  void sendClientState();
  void sendCommandEvent(const char* command, const char* argument);
  static bool commandUsesVfs(const char* line);

  bool reply(Session& session, const char* text);
  bool replyFormat(Session& session, const char* format, ...);
  static bool sendAll(WiFiClient& client, const uint8_t* data, size_t length,
                      uint32_t idleTimeoutMs);

  bool normalizePath(const Session& session, const char* argument,
                     char output[kMaxPath + 1]) const;
  // (0.1.187) Кодировка имён: аргумент — в UTF-8 (CP1251 переводится), имя для ответа — в CP1251 тому, кто
  // не просил UTF-8 (знаков вне CP1251 — как есть, в UTF-8: так их клиент вернёт обратно без потерь).
  bool ensureNameBuffers();
  char* decodeArgument(Session& session, char* argument);
  const char* clientName(const Session& session, const char* name);
  bool parsePort(const char* argument, IPAddress& address, uint16_t& port) const;
  bool parseEprt(const char* argument, IPAddress& address,
                 uint16_t& port) const;

  void closePassive(Session& session);
  void closeData(Session& session);
  bool openData(Session& session);
  void enterPassive(Session& session, bool extended);
  void setActive(Session& session, const char* argument, bool extended);

  bool requestVfs(VfsOperation operation, const char* path, uint32_t value,
                  VfsResult& result, uint32_t timeoutMs,
                  WaitHook hook = nullptr, void* hookContext = nullptr);
  bool awaitVfs(VfsOperation operation, VfsResult& result, uint32_t timeoutMs,
                WaitHook hook = nullptr, void* hookContext = nullptr);
  bool requestMetadata(const VfsMetadata& metadata, VfsResult& result);
  bool statPath(const char* path, VfsResult& result);
  bool resetBuffers();

  void changeDirectory(Session& session, const char* argument);
  void sendSize(Session& session, const char* argument);
  void list(Session& session, ListFormat format, const char* argument);
  void listSingle(Session& session, const char* argument);
  void sendModificationTime(Session& session, const char* argument);
  void setModificationTime(Session& session, const char* argument);
  void formatListDate(const VfsResult& entry, char* output,
                      size_t capacity) const;
  int formatFacts(const VfsResult& entry, const char* name, char* output,
                  size_t capacity) const;
  void retrieve(Session& session, const char* argument);
  void store(Session& session, const char* argument);
  void deleteFile(Session& session, const char* argument);
  void makeDirectory(Session& session, const char* argument);
  void removeDirectory(Session& session, const char* argument);
  bool removeTree(const char* root, char* failure, size_t failureSize);

  bool prefetchStore(Session& session);
  static void prefetchStoreThunk(void* context);

  VfsBridge& bridge_;
  EventSink eventSink_;
  void* eventContext_;
  WiFiServer controlServer_;
  Session sessions_[kMaxSessions];
  Session* vfsOwner_;

  bool running_;
  // Плагин удаляет каталоги (байт возможностей FTP_START). Без этого RMD на томе WC отказывает:
  // старый плагин ищет при DELETE только файлы — дерево опустело бы, а сам каталог остался.
  bool pluginRemovesDirectories_;
  // Отдаваемый том и корень его источника у моста VFS (nullptr — том WC: пути как есть).
  uint8_t volume_;
  const char* rootPrefix_;
  struct LocalVolume {
    const char* root;
    VolumeProbe probe;
    void* context;
  };
  LocalVolume localVolumes_[kVolumeCount];
  // (0.1.187) PSRAM: [аргумент в UTF-8: kArgumentUtf8Bytes][имя для ответа: kClientNameBytes]; nullptr —
  // ещё не нужен (или PSRAM не дала — тогда имена идут как есть, без перекодировки).
  char* nameBuffers_ = nullptr;
  uint16_t port_;
  int32_t timezoneSeconds_;

  char user_[33];
  char password_[65];
  char lastVfsError_[64];

  uint8_t ioBuffer_[kDataChunk];
  bool storEof_;
  bool storError_;
  uint32_t storReceived_;
  uint32_t storLastProgressMs_;

  uint8_t ramStatCount_;
  uint32_t ramStatAt_[2];
  uint32_t ramStatFree_[2];
};

}  // namespace zifi
