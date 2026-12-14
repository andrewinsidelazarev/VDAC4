#pragma once

#include "zifi/app.hpp"
#include "zifi/board.hpp"

#if ZIFI_HAS_AUDIO

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "zifi/zm_cache.hpp"
#include "zifi/ft_detach_guard.hpp"
#include "zm_app.h"

struct esp_tls;                          // соединение TLS ESP-IDF (esp_tls.h) — сокеты ABI 1.12

namespace zifi {

class AudioPlayer;
class HttpStream;

// Узел модулей ESP: приложения и декодеры — файлы ELF из /WC/ESP/ на карте Evo
// (modules/sdk/include/zm_app.h). Плагин доставляет файл (MOD_QUERY / PUT /
// COMMIT), ядро держит копию в кэше flash (ZmCache) и по APP_START грузит
// приложение в PSRAM. Активно одно приложение; команды Z80 из его диапазона
// ядро отдаёт ему, а без приложения они идут по-старому (AudioApp).
//
// Ресурсы (банк MIDI, ПЗУ OPL4) живут в PSRAM до перезапуска ESP. Если в разъёме
// USB модуля флешка FAT32 или exFAT, ядро держит их копии и там
// (/SYSTEM/CACHE/MUSIC, ResourceDiskCache): ресурс, которого нет в PSRAM, при
// годной копии (та же длина, время не старее файла на карте Evo) грузится с
// флешки, и плагин его не передаёт; принятый с карты ресурс ядро сразу пишет
// на флешку. Флешки нет или она не годится — всё как без неё.
//
// Стоит первым в списке приложений ядра.
class ModuleApp : public App {
 public:
  ModuleApp(AppHost& host, AudioPlayer& player);

  const char* name() const override { return "modules"; }
  void begin() override;
  bool handleCommand(const PacketView& packet) override;
  void pollNetworkCore(uint32_t now) override;
  // Codex: владельцу канала разрешено выгрузить ELF, даже когда Z80 уже ушёл.
  void pollCore1(uint32_t now);
  void reapTasks();                        // кончившиеся задачи со стеком в PSRAM — снять (ядро 1)
  // Приложение качает поток (net_open, интернет-радио): Wi-Fi без энергосбережения.
  bool keepsWifiAwake() const override;
  // Кристалл ESP, десятые доли °C (раз в секунду); INT16_MIN — датчика нет.
  int16_t temperatureTenths() const;
  // Экран приложения оверлеем Tang (player_overlay, ABI 1.5): снимок и обложка у запущенного
  // приложения, из задачи экрана. ZM_BUSY — приложение сейчас запускается или выгружается,
  // ZM_NOT_FOUND — приложения нет или экрана у него нет.
  static int uiModel(zm_ui_model_t* model);
  static int uiCover(uint16_t* pixels, uint16_t side);
  // Резерв исполняемого ОЗУ под code_ram (0.1.158): звать первым делом при старте прошивки (setup),
  // пока внутреннее ОЗУ SRAM1 не раздроблено, — до Wi-Fi, USB и канала.
  static void reserveCodeRam();

 private:
  static constexpr size_t kMaxTasks = 8;
  static constexpr size_t kMaxSync = 16;
  // Модулей, открытых приложением сразу (0.1.159: было 4 — Metal Slug открывает 4 больших модуля
  // и MSCODE4 для code_ram). Места — в PSRAM (modules_).
  static constexpr size_t kMaxModules = 8;
  static constexpr size_t kMaxResources = 4;
  static constexpr size_t kMaxStreams = 2;
  static constexpr size_t kMaxSockets = 5;

  struct TaskSlot {
    TaskHandle_t handle;
    zm_task_fn fn;
    void* arg;
    volatile bool running;
    bool psram;                            // стек в PSRAM (ZM_TASK_STACK_PSRAM): снимать WithCaps
    volatile bool finished;                // стек в PSRAM: функция кончилась, задача стоит — снять (reapTasks)
  };
  struct LoadedModule {
    bool used;
    char name[13];
    bool inCodeRam;          // код (.text) — в куске code_ram (ABI 1.19)
    void* elf;               // esp_elf_t* в PSRAM
  };
  struct Resource {
    char name[13];
    uint8_t* data;
    size_t size;
    uint32_t stamp;                    // время FAT файла: обновлённый банк того же размера — другой
  };

  // Таблица ядра для приложения: статические функции идут к единственному узлу.
  static ModuleApp* instance_;
  static void* coreAlloc(size_t size, uint32_t caps);
  static void* coreRealloc(void* pointer, size_t size);
  static void coreFree(void* pointer);
  static void coreLog(const char* format, ...);
  static uint32_t coreMillis();
  static void coreDelay(uint32_t ms);
  static int coreTaskStart(zm_task_fn fn, void* arg, uint32_t stack, uint8_t priority,
                           int8_t cpu);
  static void taskTrampoline(void* slot);
  static void* coreMutexCreate();
  static void coreMutexLock(void* mutex);
  static void coreMutexUnlock(void* mutex);
  static void* coreSignalCreate();
  static void coreSignalGive(void* signal);
  static int coreSignalWait(void* signal, uint32_t timeoutMs);
  static int coreReply(uint8_t response, const void* data, uint16_t length);
  static int coreEvent(uint8_t code, const void* data, uint16_t length, uint32_t waitMs);
  static int corePcmOpen(const zm_pcm_format_t* format);
  static int corePcmWrite(const float* frames, uint32_t count);
  static uint32_t corePcmQueuedMs();
  static void corePcmFlush();
  static void corePcmClose();
  static void corePcmPause(int paused);
  static void coreSetVolume(uint8_t volume);
  static uint8_t coreVolume();
  static uint16_t corePcmFaults();
  static int coreModuleOpen(const char* name, void* arg1, void* arg2, void** handle,
                            int* entryResult);
  static void coreModuleClose(void* handle);
  static int coreResource(const char* name, const uint8_t** data, size_t* size);
  static void coreResourceRelease(const char* name);
  static int16_t coreTemperature();
  static void* coreNetOpen(const char* url, const char* extra, uint32_t timeoutMs, int* status);
  static const char* coreNetHeader(void* stream, const char* name);
  static int coreNetRead(void* stream, void* data, uint32_t count, uint32_t timeoutMs);
  static void coreNetClose(void* stream);
  // FT812 эмулятора Tang (ABI minor 3): ESP — хост, ft_host.hpp
  static int coreFtOpen(uint32_t timeoutMs);
  static int coreFtWrite(uint32_t address, const uint32_t* words, uint32_t count);
  static int coreFtRead(uint32_t address, uint32_t* value);
  static int coreFtHostCmd(uint8_t command, uint8_t parameter);
  static void coreFtClose();
  bool ftOpened_ = false;
  FtDetachGuard ftDetach_;
  // ABI 1.4: ядра ПЛИС из кэша BL616, LINK, сокеты
  static int coreCoreLoad(const char* name, uint32_t* version);
  static int coreCoreBack(uint32_t timeoutMs);
  // Загрузка ядра — в своей задаче прошивки (coreLoaderTask): приложение лишь ждёт её. Выгрузка
  // приложения посреди загрузки снимает только ждущую задачу приложения, а загрузка кончается
  // как должна — с файлами, замком карты и LINK — и сама возвращает слот 0 (разбор Codex, № 11).
  static void coreLoaderTask(void*);
  struct CoreJob {
    char name[16];
    uint32_t version;
    int result;
    volatile bool running;
    volatile bool abandoned;             // приложение выгружено, пока ядро грузилось
  };
  // статические: приложение одно, а Application (ядро 1) держит бюджет статической RAM
  static CoreJob coreJob_;
  static SemaphoreHandle_t coreJobGo_;
  static SemaphoreHandle_t coreJobDone_;
  static TaskHandle_t coreLoader_;
  static int coreLinkRead(uint32_t address, uint32_t* words, uint32_t count);
  static int coreLinkReadChecked(uint32_t address, uint32_t* words, uint32_t count);   // ABI 1.21
  static int coreLinkWrite(uint32_t address, const uint32_t* words, uint32_t count);
  static int coreSockOpen(int udp, const char* host, uint16_t port, uint32_t timeoutMs);
  static int coreSockSend(int sock, const void* data, uint32_t count);
  static int coreSockRecv(int sock, void* data, uint32_t count, uint32_t timeoutMs);
  static void coreSockClose(int sock);
  static int coreNetResolve(const char* host, char ip[16]);
  static int coreWifiInfo(char ssid[33], char ip[16], char mac[18]);
  static int coreWifiRssi(int* dbm);
  static int coreSockOpenTls(const char* host, uint16_t port, uint32_t timeoutMs);
  static int coreLinkMedia(uint8_t first, uint8_t last);
  static int coreHandoffPut(const char* to, void* block, uint32_t size);
  static void* coreHandoffTake(uint32_t* size);
  bool handoffFor(const char* app) const;
  void dropHandoff(const char* why);
  static int coreUiAvailable();
  static void coreAppDone();
  static int coreSdList(const char*, const char*, uint32_t, zm_sd_entry_t*, uint32_t,
                        uint32_t*, int*, const volatile int*);
  static int coreSdRead(const char*, uint8_t**, size_t*, size_t, const volatile int*);
  static int coreSdWrite(const char*, const uint8_t*, size_t, const volatile int*);
  static int coreSdOpen(const char*, int, uint32_t*, void**);
  static int coreSdPread(void*, uint32_t, uint8_t*, uint32_t);
  static int coreSdPwrite(void*, uint32_t, const uint8_t*, uint32_t);
  static void coreSdClose(void*);
  static int coreSdCreate(const char*, uint32_t);
  static int coreSd2Open(uint32_t, uint32_t, void**, int*);
  static int coreSd2Read(void*, uint32_t, uint8_t*, uint32_t, uint32_t*);
  static int coreSd2Stream(void*, uint32_t, uint32_t, uint32_t*);
  static void coreSd2Close(void*);
  static int coreLinkBurst(uint32_t, const uint32_t*, uint32_t);
  static int coreLinkBurstDma(uint32_t, const uint32_t*, uint32_t, uint32_t);   // ABI 1.22
  static int coreLinkBurstWait();                                              // ABI 1.22
  static uint32_t corePcmLowLatency(int on);
  // ABI 1.19: исполняемое внутреннее ОЗУ для кода модулей (code_ram, module_open_ex)
  static int coreCodeRam(uint32_t bytes, uint32_t* granted);
  static int coreModuleOpenEx(const char* name, uint32_t flags, void* arg1, void* arg2,
                              void** handle, int* entryResult, uint32_t* placed);
  // ABI 1.20: файлы данных приложения с карты Evo в кэше на флешке (app_data_files.hpp, 0.1.165)
  static int coreDataOpen(const char* name, void** file, uint32_t* size);
  static int coreDataRead(void* file, uint32_t offset, void* data, uint32_t count, uint32_t* got);
  static void coreDataClose(void* file);
  // ABI 1.23: свой кэш приложения на флешке USB (app_cache_files.hpp, 0.1.193)
  static int coreCacheReady();
  static int coreCacheOpen(const char* name, int mode, void** file, uint32_t* size);
  static int coreCacheRead(void* file, uint32_t offset, void* data, uint32_t count, uint32_t* got);
  static int coreCacheWrite(void* file, const void* data, uint32_t count);
  static int coreCacheClose(void* file, int keep);
  static int coreCacheRemove(const char* name);
  static int coreCacheList(const char* dir, void (*each)(void*, const char*, uint32_t, uint32_t), void* context);
  // MOD_QUERY с флагом 0x04: файл данных приложения app — на флешку (0.1.165); программа Z80 назвала
  // номер файла (index >= 0) — на учёт, читать у неё по запросу (0.1.166 — без флешки, 0.1.167 — всегда,
  // флешку для файлов данных не трогать)
  void handleDataQuery(const char* name, uint32_t size, uint32_t stamp, const char* app, int index);
  // 0.1.166: кусок файла данных с карты Evo у программы Z80 (AppDataFiles::Fetch) и её ответ kDataPiece
  static bool remoteFetch(void* context, uint8_t index, uint32_t offset, void* data, uint32_t count);
  void handleDataPiece(const PacketView& packet);
  static int openModule(const char* name, bool internal, void* arg1, void* arg2, void** handle,
                        int* entryResult, uint32_t* placed);
  // Кусок code_ram приложения: статический — у Application бюджет статической RAM.
  struct CodeRam {
    uint8_t* data;           // адрес шины данных (через него пишет загрузчик)
    uint32_t size;
    uint32_t used;           // занято модулями подряд от начала
    uint32_t modules;        // модулей, чей код лежит в куске
    bool execOpen;           // исполнение во внутреннем ОЗУ данных разрешено (PMS)
  };
  static CodeRam codeRam_;
  static uint8_t* codeReserve_;     // резерв под code_ram (куча с низшим приоритетом), nullptr — нет
  static void logCodeRamReserve();  // из begin: журнал уже работает, а reserveCodeRam был раньше
  void releaseCodeRam();    // выгрузка приложения: кусок — в кучу, исполнение — запретить
  bool coreLoaded_ = false;               // приложение загрузило ядро из кэша: при выгрузке — слот 0
  int sockets_[kMaxSockets] = {-1, -1, -1, -1, -1};
  // Сокет с TLS (ABI 1.12): его соединение esp_tls; nullptr — обычный сокет или место свободно.
  ::esp_tls* tls_[kMaxSockets] = {};
  portMUX_TYPE sockLock_ = portMUX_INITIALIZER_UNLOCKED;

  void replyQuery(uint8_t state);
  void handleQuery(const PacketView& packet);
  uint8_t* allocateDelivery(const char* name, uint32_t size, bool resource);
  void handlePut(const PacketView& packet);
  void handleCommit();
  // Ресурс — в свободное место таблицы; false — мест нет.
  bool adoptResource(const char* name, uint8_t* data, size_t size, uint32_t stamp);
  // Ресурс delivery_ с флешки, если там годная копия: true — он уже в таблице.
  bool loadResourceFromDrive(const char* name, uint32_t size, uint32_t stamp);
  // Только что принятый ресурс — на флешку (если она есть и ресурс кэшируется).
  void copyResourceToDrive(const Resource& resource);
  // Кэш ELF на флешке (/usb/ELF, 0.1.146). Годная копия модуля — отметка «с флешки»
  // (таблица в module_app.cpp, в PSRAM): true — передавать с карты не нужно.
  bool moduleFromDrive(const char* name, uint32_t size, uint32_t stamp);
  // Только что принятый модуль — в /usb/ELF: true — записан, запуск будет с флешки.
  bool storeModuleOnDrive(const char* name, const uint8_t* data, uint32_t size, uint32_t stamp);
  // Ядро ПЛИС с карты Evo (0.1.164, флаг 2 в MOD_QUERY): годная копия — передачи нет; иначе доставка.
  void handleCoreQuery(const char* name, uint32_t size, uint32_t stamp);
  // Принятое ядро: битстрим проверен — флешка /usb/cores или PSRAM, отметка для core_load.
  // Где оно лежит (для журнала); nullptr — отказ.
  const char* commitCore();
  void handleStart(const PacketView& packet);
  // Ядра ПЛИС (плагин VDAC4 Cores): список /CORES/ на SD Tang и слой ESP ядра
  void handleCoreList();
  void handleCoreApp(const PacketView& packet);
  // CORE_APP ядра с карты Evo (0.1.164): ИМЯ.ELF из кэша модулей или с флешки, иначе общий слой
  void startEvoCoreLayer(const char* name);
  // Приложение из прошивки, без ELF (общий слой ядра): как startApp
  int startBuiltin(const zm_app_t* app, const char* name);
  void replyApp(uint8_t response, int result, const char* fallbackText);
  // internal: .text — в остаток куска code_ram, если помещается (*inCodeRam — легло ли туда).
  int loadElf(const char* name, void* arg1, void* arg2, void** elfOut, int* entryResult,
              bool internal = false, bool* inCodeRam = nullptr);
  void unloadElf(void* elf);
  int startApp(const char* name);
  bool moduleInUse(const char* name) const;   // само приложение или загруженный им модуль
  void stopApp();
  void freeAllocations();
  void closeStreams();
  void dropDelivery();
  static void temperatureTask(void* self);

  AppHost& host_;
  AudioPlayer& player_;
  class LittleFsStorage* storage_ = nullptr;
  ZmCache* cache_ = nullptr;
  static zm_core_t core_;  // одна таблица на прошивку: вне Application, у неё бюджет статической памяти

  // Доставка файла от плагина.
  char deliveryName_[13] = {};
  uint8_t* delivery_ = nullptr;
  uint32_t deliverySize_ = 0;
  uint32_t deliveryStamp_ = 0;
  uint32_t deliveryReceived_ = 0;
  bool deliveryResource_ = false;
  bool deliveryCore_ = false;      // доставка — ядро ПЛИС с карты Evo (0.1.164)
  bool deliveryData_ = false;      // доставка — файл данных приложения на флешку (0.1.165)

  // Активное приложение.
  void* appElf_ = nullptr;
  const zm_app_t* app_ = nullptr;
  char appName_[13] = {};
  bool appStale_ = false;                 // с запуска сменился образ приложения или его модуль
  bool appStarted_ = false;               // start() приложения прошёл (под appLock_)
  SemaphoreHandle_t appLock_ = nullptr;   // выгрузка против poll на сетевом ядре
  bool inCommand_ = false;
  bool appDone_ = false;                  // приложение в command позвало app_done: выгрузить
  uint32_t appCommandMs_ = 0;             // последняя команда приложению (или запуск): не брошено ли

  // Что приложение завело: освобождается при выгрузке.
  portMUX_TYPE allocLock_ = portMUX_INITIALIZER_UNLOCKED;
  void* allocations_ = nullptr;           // голова списка заголовков
  // ABI 1.14: блок, оставленный приложением следующему (handoff_put) — вне allocations_, пока
  // получатель его не возьмёт (handoff_take) или не запустится другое приложение.
  void* handoff_ = nullptr;               // заголовок блока
  uint32_t handoffSize_ = 0;
  char handoffTo_[13] = {};               // получатель — имя без «.ELF»
  char handoffFrom_[13] = {};
  TaskSlot tasks_[kMaxTasks] = {};
  SemaphoreHandle_t sync_[kMaxSync] = {};
  // Места модулей: kMaxModules штук в PSRAM, выделяет begin (0.1.159). В статической RAM их держать
  // нельзя: бюджет Application на пределе (static_assert в main.cpp), а нужны они только при
  // открытии и закрытии модулей. Обход — for (LoadedModule& m : moduleSlots()); нет мест — пусто.
  LoadedModule* modules_ = nullptr;
  struct ModuleSlots {
    LoadedModule* first;
    LoadedModule* begin() const { return first; }
    LoadedModule* end() const { return first != nullptr ? first + kMaxModules : first; }
  };
  ModuleSlots moduleSlots() const { return ModuleSlots{modules_}; }
  Resource resources_[kMaxResources] = {};
  // Потоки HTTP(S) приложения (net_*): объекты живут до перезапуска ESP, занятость —
  // до net_close или выгрузки приложения.
  HttpStream* streams_[kMaxStreams] = {};
  volatile bool streamUsed_[kMaxStreams] = {};
  portMUX_TYPE streamLock_ = portMUX_INITIALIZER_UNLOCKED;
};

}  // namespace zifi

#endif  // ZIFI_HAS_AUDIO
