/* zm_app.h — интерфейс «ядро ESP ↔ приложение» платы VDAC4.
 *
 * Прошивка (ядро) — канал с Z80, Wi-Fi, FTP/SMB, обновление, вывод звука,
 * загрузчик модулей. Приложение — файл ELF из /WC/ESP/ на карте Evo (например,
 * PLAYER.ELF): ядро держит его копию в кэше своей flash и грузит в PSRAM, когда
 * плагин WC его запускает. Активно одно приложение; следующее выгружает
 * прежнее.
 *
 * Подключение: точка входа ELF — main(argc, argv). Ядро передаёт
 *   argv[1] — (const zm_core_t*) свою таблицу функций,
 *   argv[2] — (const zm_app_t**) место для указателя на таблицу приложения;
 * main возвращает ZM_APP_ABI_MAJOR. Символы ядра по имени не ищутся: всё, что
 * приложению нужно от ядра, — в zm_core_t, поэтому приложение не зависит от
 * версии ESP-IDF, с которой собрана прошивка.
 *
 * Совместимость: несовпадение ZM_APP_ABI_MAJOR — ядро приложение не запускает.
 * ZM_APP_ABI_MINOR растёт, когда в конец таблиц добавлены поля; поле size
 * каждой таблицы — её размер у той стороны, что её заполнила: читать можно
 * только поля, которые в него помещаются.
 */
#ifndef ZM_APP_H
#define ZM_APP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZM_APP_ABI_MAJOR 1
#define ZM_APP_ABI_MINOR 23   /* 1: temperature в zm_core_t; 2: net_* (поток HTTP/HTTPS); 3: ft_* (FT812);
                                4: core_* (ядра ПЛИС из кэша BL616), link_*, sock_* (TCP/UDP);
                                5: ui_* — экран приложения оверлеем Tang поверх картинки Evo;
                                6: app_done — приложение кончило работу: выгрузить;
                                11: wifi_rssi — уровень сигнала Wi-Fi;
                                12: sock_open_tls — сокет TCP с шифрованием TLS;
                                13: link_media — порции DMA до 8 КБ в команды приложения;
                                14: handoff_put, handoff_take — файл следующему приложению;
                                15: sd2_* — видео с SD2 WC (VDAC4 VFS), link_burst;
                                16: pcm_low_latency — короткий буфер DMA I2S для видео;
                                17: задачу со стеком в PSRAM, кончившуюся, снимает ядро 1 (0.1.152);
                                18: ZM_TASK_STACK_PSRAM_FIRST — стек сразу в PSRAM (0.1.153);
                                19: code_ram, module_open_ex — код модуля во внутреннем ОЗУ (0.1.157);
                                20: data_open, data_read, data_close — файлы данных приложения с карты
                                    Evo в кэше на флешке USB (0.1.165);
                                21: link_read_checked — проверенное чтение регистров ядра (0.1.168);
                                22: link_burst_dma, link_burst_wait — запись в окно ядра длинными
                                    транзакциями DMA (0.1.176);
                                23: cache_* — свой кэш приложения на флешке USB (0.1.193) */

/* cache_open (ABI minor 23): читать файл; записать файл заново (целиком — при cache_close с keep). */
#define ZM_CACHE_READ  0
#define ZM_CACHE_WRITE 1

/* link_burst_dma (ABI minor 22): слов в одной транзакции DMA — 1 КБ (прошивка 0.1.177; в 0.1.176 — 512
 * слов, 2 КБ). Окно ядра от address на столько
 * байт (address … address + 4 * ZM_LINK_DMA_WORDS − 4) должно быть одной очередью: внутри транзакции
 * ведомый LINK ведёт адрес +4 за слово. */
#define ZM_LINK_DMA_WORDS 256u
/* link_burst_dma, flags: не ждать конца последней транзакции (подробно — у поля link_burst_dma). */
#define ZM_LINK_NOWAIT 0x01u

/* module_open_ex (ABI minor 19): код модуля (.text) — во внутреннее ОЗУ, выделенное code_ram.
 * Подробно — у полей code_ram и module_open_ex в zm_core_t. */
#define ZM_MODULE_TEXT_INTERNAL 0x01u
/* code_ram: больше не даётся (внутреннего ОЗУ мало, и его же ждут Wi-Fi, обмен с Evo и DMA). */
#define ZM_CODE_RAM_MAX (48u * 1024u)
/* code_ram: столько прошивка держит под код с самого старта (0.1.158) — резерв в SRAM1, куда
 * обычные выделения идут последними. Запрос до этого размера даётся всегда, кроме случая, когда
 * внутреннее ОЗУ занято целиком (или после куска осталось бы меньше запаса ядра). Больше — только
 * если в SRAM1 к этому моменту найдётся такой кусок подряд; на это не рассчитывать. */
#define ZM_CODE_RAM_RESERVED (16u * 1024u)

/* core->temperature: датчика нет (или ещё не прочитан). */
#define ZM_TEMPERATURE_UNKNOWN (-32768)

/* Итоги вызовов. */
enum {
  ZM_OK = 0,
  ZM_ERROR = -1,
  ZM_NO_MEMORY = -2,
  ZM_NOT_FOUND = -3,   /* модуля или ресурса нет в кэше: его пришлёт плагин */
  ZM_BUSY = -4,
  ZM_TIMEOUT = -5,
};

/* Где выделить память. Всё выделенное приложением и его модулями ядро помнит и
 * освобождает при выгрузке приложения. */
#define ZM_MEM_PSRAM    0x01u   /* по умолчанию: 8 МБ, медленнее */
#define ZM_MEM_INTERNAL 0x02u   /* внутренняя: быстрая, её мало */

/* Формат звука, который приложение отдаёт в вывод. Ядро само пересчитывает его
 * в 44 100 Гц (одна и та же частота — бит в бит), применяет громкость и пишет
 * в ЦАП 24 битами. */
typedef struct {
  uint32_t rate;       /* Гц, 8000..96000 */
  uint8_t channels;    /* 1 или 2 */
} zm_pcm_format_t;

/* Экран приложения оверлеем Tang (с ABI minor 5): если на LINK Tang с ядром TS-Config 1.10+,
 * интерфейс проигрывателя рисует ядро ESP и выводит поверх картинки Evo на HDMI Tang
 * (docs/a3-fpga-framebuffer.md, «Оверлеи ESP»); окно плагина на экране Evo остаётся под ним
 * как было. Данные — снимок zm_ui_model_t: ядро берёт его у приложения (zm_app_t::ui_model)
 * 25–50 раз в секунду. Тексты — CP866 (кодировка WC), с нулём; пустая строка — нет. */
#define ZM_UI_TEXT 64
#define ZM_UI_LEVELS 64
#define ZM_UI_STATIONS 64
#define ZM_UI_STATION_TEXT 48
#define ZM_UI_COVER_MAX 256          /* обложка: квадрат до стольких точек */
#define ZM_UI_TEMPERATURE_UNKNOWN (-128)

enum { ZM_UI_PAGE_MAIN = 0, ZM_UI_PAGE_HELP = 1, ZM_UI_PAGE_INFO = 2 };
enum { ZM_UI_IDLE = 0, ZM_UI_LOADING = 1, ZM_UI_BUFFERING = 2, ZM_UI_PLAYING = 3,
       ZM_UI_PAUSED = 4, ZM_UI_FINISHING = 5, ZM_UI_ERROR = 6 };
enum { ZM_UI_VIEW_NONE = 0, ZM_UI_VIEW_SPECTRUM = 1, ZM_UI_VIEW_CHANNELS = 2,
       ZM_UI_VIEW_STATIONS = 3 };

typedef struct {
  uint16_t size;                  /* sizeof у ядра: приложение пишет только поля, что помещаются */
  uint8_t visible;                /* 1 — показать экран: окно плагина открыто и плагин жив */
  uint8_t page;                   /* ZM_UI_PAGE_*: окно поверх у плагина (H — справка, I — подробности) */
  uint8_t state;                  /* ZM_UI_* */
  uint8_t radio;                  /* 1 — интернет-радио: track/tracks — станция, длительности нет */
  uint8_t view;                   /* ZM_UI_VIEW_* */
  uint8_t count;                  /* полос спектра, каналов или станций в stations */
  char title[ZM_UI_TEXT];         /* радио: песня */
  char artist[ZM_UI_TEXT];
  char album[ZM_UI_TEXT];
  char year[8];
  char file[ZM_UI_TEXT];          /* имя файла (от плагина): нет меток — вместо названия */
  char station[ZM_UI_TEXT];       /* радио: станция */
  char format[ZM_UI_TEXT];        /* «MP3  128 kbps  44.1 kHz  stereo», «XM  8 channels  40 positions» */
  char detail[ZM_UI_TEXT];        /* «Samples: 31  Effects: 12», «Kit POWERKIT.MWK», «YMF262 (OPL3)» */
  char status[ZM_UI_TEXT];        /* строка состояния плагина или ESP: «Buffering», «ERROR: …» */
  uint16_t track;                 /* «Track 3 of 10» (радио — станция); 0 — нет */
  uint16_t tracks;
  uint32_t played_ms;             /* радио — от включения станции */
  uint32_t duration_ms;           /* 0 — неизвестна */
  uint8_t load_percent;           /* ZM_UI_LOADING: 0..100 */
  uint8_t volume;                 /* 0..100 % */
  int8_t temperature;             /* кристалл ESP, °C; ZM_UI_TEMPERATURE_UNKNOWN — нет */
  uint8_t current;                /* ZM_UI_VIEW_STATIONS: текущая станция в stations */
  /* Спектр: 0..255 = −72..0 дБ, полосы по логарифму частоты (~40 Гц … 20 кГц), снимок
   * воспроизводимого места; уровни каналов: 0..255. */
  uint8_t level[ZM_UI_LEVELS];
  uint32_t sent_kb;               /* подробности: отдано ESP, КБ (от плагина) */
  uint32_t queue_bytes;           /* в очереди потока */
  uint16_t faults_decode;         /* кадров с ошибкой */
  uint16_t faults_starve;         /* опустошений очереди */
  uint16_t faults_i2s;            /* отказов вывода в ЦАП */
  uint16_t cover_serial;          /* меняется со сменой обложки; 0 — обложки нет */
  char stations[ZM_UI_STATIONS][ZM_UI_STATION_TEXT];
  /* ABI 1.11 */
  int8_t wifi_dbm;                /* радио: уровень Wi-Fi, дБм (core->wifi_rssi); 0 — неизвестен */
} zm_ui_model_t;

/* ABI 1.7: UTF-8 имена на microSD Tang; flags bit 0 — каталог. */
typedef struct {
  char name[256];
  uint32_t size;
  uint8_t flags;
  uint8_t reserved[3];
} zm_sd_entry_t;

typedef struct zm_core zm_core_t;
typedef struct zm_app zm_app_t;

typedef void (*zm_task_fn)(void* arg);

/* task_start: stack_bytes | ZM_TASK_STACK_PSRAM — внутренней памяти на стек нет — его можно взять в
 * PSRAM (прошивка 0.1.112+; старая такого размера не даст: ZM_NO_MEMORY, как и без флага). Только
 * задаче, которая не трогает flash ESP: пока он пишется, кэш выключен и стек в PSRAM недоступен.
 * 03.11.2026 при радио задаче поиска обложки (6 КБ) внутренней памяти не хватало (свободно ~2 КБ).
 * Осторожно: с PLAYER 1.34 (поиск с этим флагом при радио) ESP упала — порча кучи; PLAYER 1.35 флаг
 * не берёт. До прошивки 0.1.152 задача со стеком в PSRAM, кончаясь, удаляла себя через задачу
 * очистки ESP-IDF во внутренней памяти: её нет — abort() (вероятная причина сбоя 1.34: свободно было
 * ~2 КБ, самый большой кусок 704 байта). С 0.1.152 (ABI minor 17) кончившуюся задачу снимает ядро 1
 * само — внутренней памяти на это не нужно. На старой прошивке флаг — только с запасом памяти. */
#define ZM_TASK_STACK_PSRAM 0x80000000u
/* stack_bytes | ZM_TASK_STACK_PSRAM_FIRST (ABI minor 18, прошивка 0.1.153): стек сразу в PSRAM, во
 * внутренней памяти — не пробовать. Задаче, которой внутренняя нужнее на другое: поиск обложки PLAYER
 * 1.48 с флешкой в ESP садил стек 6 КБ во внутреннюю, и его соединению TLS её не хватало (свободно
 * 13,9 КБ → 1,4 КБ, «closed before the header»). Старая прошивка бита не знает: не передавать. */
#define ZM_TASK_STACK_PSRAM_FIRST 0x40000000u

struct zm_core {
  uint16_t size;
  uint16_t abi_major;
  uint16_t abi_minor;
  const char* firmware;          /* версия прошивки, "vdac4-…" */

  /* --- память, журнал, время --- */
  void* (*alloc)(size_t size, uint32_t caps);
  void* (*realloc)(void* pointer, size_t size);
  void (*free)(void* pointer);
  void (*log)(const char* format, ...);        /* журнал наладки (строка до 136 знаков) */
  uint32_t (*millis)(void);
  void (*delay)(uint32_t ms);

  /* --- задачи и синхронизация (FreeRTOS под ними; ядро снимает их при выгрузке) --- */
  int (*task_start)(zm_task_fn fn, void* arg, uint32_t stack_bytes, uint8_t priority,
                    int8_t cpu);                /* cpu: 0, 1 или −1 — любое */
  void* (*mutex_create)(void);
  void (*mutex_lock)(void* mutex);
  void (*mutex_unlock)(void* mutex);
  void* (*signal_create)(void);                 /* двоичный семафор */
  void (*signal_give)(void* signal);
  int (*signal_wait)(void* signal, uint32_t timeout_ms);   /* ZM_OK или ZM_TIMEOUT */

  /* --- связь с Z80 ---
   * reply — ответ на текущую команду, только из zm_app_t::command;
   * event — сообщение без запроса (плагин его ждёт), wait_ms — сколько ждать места. */
  int (*reply)(uint8_t response, const void* data, uint16_t length);
  int (*event)(uint8_t code, const void* data, uint16_t length, uint32_t wait_ms);

  /* --- вывод звука ---
   * pcm_write: кадры float −1..1, каналы чередуются; ждёт места в выходной
   * очереди и возвращает число принятых кадров. Вызывать из своей задачи
   * звука. pcm_queued_ms — сколько звука ещё не сыграно. */
  int (*pcm_open)(const zm_pcm_format_t* format);
  int (*pcm_write)(const float* frames, uint32_t count);
  uint32_t (*pcm_queued_ms)(void);
  void (*pcm_flush)(void);                      /* выбросить несыгранное: перемотка, стоп */
  void (*pcm_close)(void);
  void (*pcm_pause)(int paused);                /* 1 — пауза вывода, 0 — дальше */
  void (*set_volume)(uint8_t volume);           /* 0..255, 255 — без ослабления */
  uint8_t (*volume)(void);
  uint16_t (*pcm_faults)(void);                 /* отказы I2S за запуск */

  /* --- модули и ресурсы из кэша ядра (копии файлов /WC/ESP/) ---
   * module_open грузит модуль (декодер) и вызывает его точку входа
   * main(3, {name, arg1, arg2}); её итог — в *entry_result. Символы модуля по
   * имени не ищутся (сборка ELF их скрывает): таблицу функций модуль отдаёт
   * через arg2, как приложение.
   * resource — файл целиком в PSRAM (банк MIDI): живёт до перезапуска ESP или
   * до resource_release (NULL — все ресурсы, прошивка 0.1.112+; старые на NULL ничего не делают).
   * ZM_NOT_FOUND — файла нет: приложение просит плагин
   * прислать его (своей командой), и ядро кладёт его в кэш.
   * Открытых модулей у приложения сразу — до 8 (прошивка 0.1.159+, раньше до 4); ZM_BUSY — все места
   * заняты (module_close освобождает). */
  int (*module_open)(const char* name, void* arg1, void* arg2, void** handle,
                     int* entry_result);
  void (*module_close)(void* handle);
  int (*resource)(const char* name, const uint8_t** data, size_t* size);
  void (*resource_release)(const char* name);

  /* --- с ABI minor 1 ---
   * Температура кристалла ESP в десятых долях °C (датчик ядра читается раз в
   * секунду); ZM_TEMPERATURE_UNKNOWN — неизвестна. Звать, только если size
   * таблицы вмещает поле. */
  int16_t (*temperature)(void);

  /* --- с ABI minor 2 ---
   * Поток HTTP или HTTPS (интернет-радио; звать, только если size таблицы
   * вмещает поля). net_open — GET по url («http://…», «https://…»;
   * переадресации — ядро) с заголовками extra (строки «Имя: значение\r\n», можно
   * NULL); ответ ждёт до timeout_ms, в *status — код ответа (0 — не
   * соединилось). Возвращает поток (ответ 2xx) или NULL. Запрос — HTTP/1.0: тело
   * без chunked; ответ «ICY 200» (Shoutcast) — как HTTP 200.
   * net_header — значение заголовка ответа (имя без учёта регистра) или NULL;
   * строка живёт до следующего вызова для этого потока. Имя «:url» (прошивка
   * 0.1.119+) — адрес, с которого пришёл ответ, после всех переадресаций; у
   * прошивки старше — NULL.
   * net_read — до count байтов тела: >0 — сколько, 0 — за timeout_ms ничего,
   * −1 — конец или обрыв.
   * net_close — закрыть. Потоков разом — до двух; звать из задачи, открывшей
   * поток; при выгрузке приложения ядро закрывает оставшиеся само. */
  void* (*net_open)(const char* url, const char* extra, uint32_t timeout_ms, int* status);
  const char* (*net_header)(void* stream, const char* name);
  int (*net_read)(void* stream, void* data, uint32_t count, uint32_t timeout_ms);
  void (*net_close)(void* stream);

  /* --- с ABI minor 3 ---
   * FT812 эмулятора Tang как видеокарта приложения: ESP — хост FT812, как Z80 на VDAC2
   * (звать, только если size таблицы вмещает поля). Картинку видно, пока Evo держит
   * экран у FT812 (M_SEL = 1: VCONFIG TS-Conf = #04); при M_SEL = 0 дольше 3 с Tang
   * возвращает ядро TS-Config, и FT812 пропадает (ft_read/ft_write — ZM_ERROR).
   * ft_open — стать хостом: при нужде перевести Tang в ядро FT812 (multiboot, до timeout_ms),
   * отключить SPI Evo к FT812 и запустить его в 1024×768@59 (64 МГц). ZM_OK, ZM_NOT_FOUND —
   * ядра FT812 нет (ядро Tang старше 1.12 или слот 1 пуст), ZM_ERROR — FT812 не ответил.
   * С прошивки 0.1.181 ft_open и core_load сразу после перезапуска ESP ждут, пока поднимется связь
   * с Tang (LINK — ~14 с от старта ESP), сверх timeout_ms; раньше — сразу ZM_NOT_FOUND/ZM_ERROR.
   * ft_write — слова подряд с address (кратен 4; RAM_G 0x000000, RAM_DL 0x300000, регистры
   * 0x302000…); ft_read — слово; ft_host_cmd — команда хоста (ACTIVE 00, CORERST 68, …);
   * ft_close — вернуть FT812 Evo (ядро само зовёт его при выгрузке приложения).
   * С прошивки 0.1.180 первая ft_write длиннее 16 слов берёт буферы DMA LINK (2 × 1 КБ внутреннего
   * ОЗУ, как link_burst_dma; только если после них останется 12 КБ) до выгрузки приложения, и блоки
   * идут транзакциями DMA — быстрее. Приложению ничего делать не нужно. */
  int (*ft_open)(uint32_t timeout_ms);
  int (*ft_write)(uint32_t address, const uint32_t* words, uint32_t count);
  int (*ft_read)(uint32_t address, uint32_t* value);
  int (*ft_host_cmd)(uint8_t command, uint8_t parameter);
  void (*ft_close)(void);

  /* --- с ABI minor 4 ---
   * Ядра ПЛИС Tang, которых нет во flash Tang (ZX Next и другие; docs/next-core.md). Звать,
   * только если size таблицы вмещает поля.
   * core_load — загрузить ядро name из кэша BL616 (есть на microSD Tang /CORES/NAME.BIN —
   * сначала свежий образ оттуда в кэш: новое или изменённое ядро — десятки секунд) и дождаться
   * его на LINK (до 15 с): ZM_OK, *version — VERSION ядра ({личность 3+, протокол LINK,
   * версия}); ZM_NOT_FOUND — нет ни в кэше, ни на SD; ZM_BUSY — загрузка уже идёт; ZM_ERROR —
   * не загрузилось (Tang снова в слоте 0, TS-Config). Грузит задача прошивки: выгрузка
   * приложения посреди загрузки её не прерывает. Загрузившее ядро приложение при выгрузке
   * возвращает Tang в слот 0 (ядро ESP само зовёт core_back). С ESP 0.1.101 ядро со своим
   * слотом во flash Tang (VIDEO — слот 3) грузится оттуда за доли секунды (прошивка BL616 35+);
   * слот пуст — как прежде, через кэш.
   * С ESP 0.1.164 ядро, присланное программой Z80 с карты Evo (MOD_QUERY с флагом 2: копия на
   * флешке USB /cores/NAME.BIN, а без флешки — в кэше ядер BL616), берётся оттуда, а не с microSD
   * Tang.
   * core_back — назад в слот 0: запись BOOT текущему ядру (FT812, ядро из кэша), ждать
   * TS-Config на LINK до timeout_ms. Tang уже в TS-Config — сразу ZM_OK. Ядро приложение
   * отпускает в любом случае: ZM_TIMEOUT — возврат не вышел, ESP повторит BOOT сама через 3 с.
   * link_read / link_write — слова регистров и окон LINK текущего ядра (адрес кратен 4, count —
   * до 16 за вызов): ZM_OK или ZM_ERROR (LINK не работает).
   * sock_open — сокет TCP (udp = 0) или UDP (udp = 1) к host:port (имя или адрес IPv4); TCP ждёт
   * соединения до timeout_ms. Номер сокета ≥ 0 или ZM_ERROR; сокетов разом — до пяти (ESP-AT).
   * sock_send — отправить count байтов (TCP — все, UDP — одной датаграммой): ZM_OK / ZM_ERROR.
   * TCP ждёт места в буфере не дольше 3 с: сервер перестал читать — ZM_ERROR.
   * sock_recv — до count байтов: > 0 — сколько, 0 — за timeout_ms ничего (или пустая датаграмма
   * UDP), −1 — закрыт или обрыв. Датаграмма UDP длиннее count обрезается: брать с запасом.
   * sock_close — закрыть; при выгрузке приложения ядро закрывает оставшиеся само.
   * net_resolve — адрес IPv4 имени («a.b.c.d»): ZM_OK или ZM_NOT_FOUND.
   * wifi_info — Wi-Fi ESP: ZM_OK — подключена (ssid, ip, mac — строки), ZM_ERROR — нет. */
  int (*core_load)(const char* name, uint32_t* version);
  int (*core_back)(uint32_t timeout_ms);
  int (*link_read)(uint32_t address, uint32_t* words, uint32_t count);
  int (*link_write)(uint32_t address, const uint32_t* words, uint32_t count);
  int (*sock_open)(int udp, const char* host, uint16_t port, uint32_t timeout_ms);
  int (*sock_send)(int sock, const void* data, uint32_t count);
  int (*sock_recv)(int sock, void* data, uint32_t count, uint32_t timeout_ms);
  void (*sock_close)(int sock);
  int (*net_resolve)(const char* host, char ip[16]);
  int (*wifi_info)(char ssid[33], char ip[16], char mac[18]);

  /* --- с ABI minor 5 ---
   * ui_available — 1, если экран приложения сейчас можно показать оверлеем Tang (Tang с ядром
   * TS-Config 1.10+ на LINK), иначе 0. По нему приложение решает, готовить ли данные только для
   * экрана (обложку в RGB565). Звать, только если size таблицы вмещает поле. */
  int (*ui_available)(void);

  /* --- с ABI minor 6 ---
   * app_done — работа кончена: программа Z80 ушла (плагин вернулся в Wild Commander). Звать из
   * command: ответив на эту команду, ядро выгружает приложение, как по APP_STOP, — stop, затем
   * вся его память, задачи, модули и ELF. Следующий APP_START запускает его заново. Вне command
   * вызов ничего не делает. Звать, только если size таблицы вмещает поле. */
  void (*app_done)(void);

  /* ABI 1.7. Только чтение microSD Tang, только из своей задачи, пока Tang в
   * TS-Config (с прошивки 0.1.96 — и в ядре NES 0.7+, у него тот же мост к карте). Операция держит Session и закрывает все файлы до возврата.
   * path — абсолютный путь внутри карты (UTF-8, до 511 байт, без ..).
   * list: каталоги и файлы с suffix (например ".nes", регистр не важен),
   * skip — число подходящих записей; capacity 1..16; more — есть следующая.
   * read: файл целиком, не длиннее max_size, память tracked PSRAM; free(data)
   * после использования. active: NULL либо флаг, снятие прерывает операцию.
   * При отказе count/size=0, data=NULL; файлов и блокировки не остаётся. */
  int (*sd_list)(const char* path, const char* suffix, uint32_t skip,
                 zm_sd_entry_t* entries, uint32_t capacity, uint32_t* count,
                 int* more, const volatile int* active);
  int (*sd_read)(const char* path, uint8_t** data, size_t* size, size_t max_size,
                 const volatile int* active);

  /* ABI 1.8: sd_write; с ABI 1.9 — произвольный файл, 1..7 MiB, без разбора формата.
   * Только TS-Config (с 0.1.96 и ядро NES 0.7+); Session удерживается до закрытия и проверки чтением обратно.
   * path.tmp/path.bak — временный файл и предыдущая копия. Приложение решает,
   * какие данные писать и как восстанавливаться из .bak после прерванной замены.
   * ABI 1.8 ограничивал запись форматом NES; новых полей в таблице нет.
   * С ABI 1.10 недостающие папки пути создаются, дата файла — по часам ESP. */
  int (*sd_write)(const char* path, const uint8_t* data, size_t size,
                  const volatile int* active);

  /* ABI 1.10: файл на microSD Tang как диск, секторы по 512 байт, длина файла не меняется.
   * Те же условия, что у sd_read; файл не копируется в память (образ HDF, дискета).
   * sd_open: *file — дескриптор, *sectors — длина в секторах. writable: 0 — только чтение.
   * ZM_NOT_FOUND — файла нет, ZM_BUSY — карта занята, попробовать позже.
   * sd_pread / sd_pwrite: count секторов с sector; ZM_BUSY — повторить, ZM_ERROR — отказ.
   * sd_close — закрыть; при выгрузке приложения ядро закрывает оставшиеся само (до четырёх). */
  int (*sd_open)(const char* path, int writable, uint32_t* sectors, void** file);
  int (*sd_pread)(void* file, uint32_t sector, uint8_t* data, uint32_t count);
  int (*sd_pwrite)(void* file, uint32_t sector, const uint8_t* data, uint32_t count);
  void (*sd_close)(void* file);

  /* ABI 1.10: новый файл длиной sectors по 512 байт, место на карте занято, содержимое не стёрто.
   * Открыть его — sd_open. ZM_NO_MEMORY — нет места на карте, ZM_BUSY — карта занята,
   * ZM_ERROR — файл уже есть или иной отказ; при отказе файла не остаётся. */
  int (*sd_create)(const char* path, uint32_t sectors);

  /* ABI 1.11: wifi_rssi — уровень сигнала точки доступа: ZM_OK, *dbm — дБм (меньше нуля);
   * ZM_ERROR — Wi-Fi не подключена. Драйвер Wi-Fi при каждом вызове — звать не чаще раза в
   * секунду. Звать, только если size таблицы вмещает поле. */
  int (*wifi_rssi)(int* dbm);

  /* ABI 1.12: sock_open_tls — сокет TCP с шифрованием TLS (HTTPS и подобное) к host:port.
   * Сертификат сервера проверяется по набору корневых сертификатов прошивки (тот же, что у
   * net_open), договор TLS — до timeout_ms. Номер сокета ≥ 0 — дальше те же sock_send,
   * sock_recv и sock_close (сокетов разом — до пяти вместе с обычными); ZM_ERROR — не
   * соединилось или сертификат не прошёл. Договор TLS расходует много стека: звать из задачи
   * со стеком не меньше 6 КБ. Звать, только если size таблицы вмещает поле. */
  int (*sock_open_tls)(const char* host, uint16_t port, uint32_t timeout_ms);

  /* ABI 1.13: link_media — команды first..last приложения (в его command_first..command_last)
   * Z80 может слать порциями DMA до 8 КБ без контрольной суммы (как звук плееру): запрос
   * [команда][длина данных LE16][до 8 своих байт], данные — одной передачей DMA. В команду
   * приходит тело: свои байты запроса, за ними данные. Суммы нет — подходит для данных, которые
   * приложение проверяет само или которые не страшно получить с ошибкой. first > last —
   * выключить; при выгрузке приложения выключается само. ZM_OK; ZM_ERROR — диапазон не
   * приложения. Z80 узнаёт, что прошивка это умеет, по версии канала SPI (3). Звать, только если
   * size таблицы вмещает поле. */
  int (*link_media)(uint8_t first, uint8_t last);

  /* ABI 1.14: файл следующему приложению. Экран ядер (COREMENU.ELF) принимает образ с карты Evo,
   * рисуя ход, и оставляет его слою ядра (MD.ELF) — тот не принимает его второй раз.
   * handoff_put: блок, выделенный этим приложением через alloc, отдаётся приложению to (имя без
   * «.ELF», как в CORE_APP: «MD»); при выгрузке этого приложения блок не освобождается, прежний
   * оставленный — освобождается. ZM_OK; ZM_ERROR — блок не из alloc или имени нет.
   * handoff_take: приложение берёт блок, оставленный ему; блок становится его памятью (free или
   * выгрузка освободят), *size — длина. NULL — ему ничего не оставляли. Запустилось другое
   * приложение или получатель выгружен, не взяв, — блок освобождается. Звать, только если size
   * таблицы вмещает поле. */
  int (*handoff_put)(const char* to, void* block, uint32_t size);
  void* (*handoff_take)(uint32_t* size);

  /* ABI 1.15 (прошивка 0.1.126): видео с SD2 WC (VDAC4 VFS) в ядро видео 1.47 — файл по первому
   * кластеру и длине из записи каталога WC (их знает плагин FTVIEW4: WC #38A8 — первый кластер).
   * sd2_open — только из command (ядро 1: состояние VDAC4 VFS живёт там). ZM_OK; ZM_NOT_FOUND — на
   * SD2 такого файла нет (SD2 не VDAC4 VFS, том собран заново); *raw = 1 — SD2 сама карта Tang (WC
   * держит её посекторно): годится sd2_stream; 0 — файл тома VFS (флешка USB, карта Tang через
   * FatFs): только sd2_read. Файлов разом — до четырёх; при выгрузке ядро закрывает их само.
   * sd2_read — байты с offset (любая задача): ZM_OK, *got меньше count только у конца файла.
   * sd2_stream — только raw и ядро видео 1.47+: count байтов с offset целыми секторами мостом
   * microSD прямо в медиа-FIFO ядра (offset и count кратны 512; начало и хвост порции не на границе
   * сектора — sd2_read и окно MF_DATA). ZM_OK; *crc_errors — порций, где CRC16 блока не сошёлся
   * (данные уже в FIFO). ZM_ERROR — поток оборвался (сколько ушло — не известно); ZM_NOT_FOUND —
   * не годится (не карта Tang, ядро без потока, выравнивание). Карту держит всё время порции:
   * порции — до 64 КБ, чтобы чтения WC с SD2 не ждали дольше kQuickMs.
   * link_burst — слова в один адрес LINK транзакциями по 16 (окно MF_DATA 0x40000 ядра видео):
   * слов — сколько угодно. Звать, только если size таблицы вмещает поле. */
  int (*sd2_open)(uint32_t cluster, uint32_t size, void** file, int* raw);
  int (*sd2_read)(void* file, uint32_t offset, uint8_t* data, uint32_t count, uint32_t* got);
  int (*sd2_stream)(void* file, uint32_t offset, uint32_t count, uint32_t* crc_errors);
  void (*sd2_close)(void* file);
  int (*link_burst)(uint32_t address, const uint32_t* words, uint32_t count);
  /* (ABI 1.16) Короткий буфер DMA I2S (~33 мс при 44,1 кГц вместо ~87) для следующих pcm_open этого
   * приложения: on — 1 включить, 0 — обычный. Возвращает глубину DMA в кадрах вывода, которая будет у
   * следующего pcm_open (её pcm_queued_ms и считает): 1440 или 3840. Для видео — звук кадра приходит
   * лишь за кадр до показа, и обычный буфер держал его позади картинки. При выгрузке приложения —
   * снова обычный. Звать, только если size таблицы вмещает поле. */
  uint32_t (*pcm_low_latency)(int on);

  /* --- с ABI minor 19 (прошивка 0.1.157): код модуля во внутреннем ОЗУ, мимо кэша команд ---
   * Зачем. Код модулей лежит в PSRAM и исполняется через кэш команд ESP32-S3 (16 КБ). Модуль, чей
   * горячий код в кэш не помещается, большую часть тактов ждёт выборки команд (Metal Slug: ~58 %).
   * Код во внутреннем ОЗУ выбирается без кэша и без ожидания PSRAM.
   *
   * Как. Сначала приложение просит место — code_ram, — потом грузит модуль с флагом
   * ZM_MODULE_TEXT_INTERNAL — module_open_ex:
   *
   *   uint32_t got = 0, placed = 0;
   *   if (core->size >= offsetof(zm_core_t, module_open_ex) + sizeof(core->module_open_ex) &&
   *       core->code_ram(16 * 1024, &got) == ZM_OK) {
   *     core->module_open_ex("MSCODE4.ELF", ZM_MODULE_TEXT_INTERNAL, a1, a2, &h, &r, &placed);
   *   } else {
   *     core->module_open("MSCODE4.ELF", a1, a2, &h, &r);     // старая прошивка: код в PSRAM
   *   }
   *
   * code_ram(bytes, granted) — выделить приложению исполняемое внутреннее ОЗУ (bytes округляется
   * вверх до 4, не больше ZM_CODE_RAM_MAX). Звать один раз, лучше всего в start. Гарантирован
   * кусок до ZM_CODE_RAM_RESERVED (16 КБ, прошивка 0.1.158+): его прошивка держит с запуска в
   * резерве (в 0.1.157 кусок искался в раздробленном ОЗУ и не находился). Пока приложение
   * загружено, прошивка разрешает исполнение во внутреннем ОЗУ данных (защита памяти PMS, область
   * IRAM0_3); при выгрузке приложения кусок возвращается в кучу и исполнение снова запрещается.
   * Запрет записи в код самой прошивки действует всегда. Итог:
   *   ZM_OK        — *granted = выделено байт (bytes, округлённое);
   *   ZM_NO_MEMORY — нет куска такого размера во внутреннем ОЗУ, либо после него осталось бы
   *                  меньше запаса ядра (12 КБ: Wi-Fi, обмен с Evo, DMA); *granted = 0;
   *   ZM_BUSY      — приложение уже получило кусок (второй раз нельзя);
   *   ZM_ERROR     — bytes = 0 или больше ZM_CODE_RAM_MAX, либо прошивка не смогла открыть
   *                  исполнение (защита заперта).
   * Что выделено и сколько осталось во внутреннем ОЗУ, ядро пишет в журнал («code RAM …»).
   *
   * module_open_ex — module_open с флагами; без флагов (0) — то же, что module_open.
   * ZM_MODULE_TEXT_INTERNAL: код модуля (секция .text) ложится в кусок code_ram, если помещается в
   * его свободный остаток; иначе (куска нет, не хватает места) — в PSRAM, как у module_open: это не
   * ошибка. *placed (может быть NULL) — ZM_MODULE_TEXT_INTERNAL, если код лёг во внутреннее ОЗУ,
   * иначе 0. Остальные секции модуля (.data, .rodata, .bss) — в PSRAM, как всегда. В кусок можно
   * положить несколько модулей подряд; место возвращается, когда закрыты все лежащие в нём.
   * Ядро пишет в журнал, куда лёг код («code at … internal RAM» / «… in PSRAM»).
   *
   * Требования к модулю с ZM_MODULE_TEXT_INTERNAL. Код во внутреннем ОЗУ читается шиной команд
   * только словами по 4 байта: в .text — лишь код и литералы (L32R); строки, таблицы, массивы —
   * в .rodata/.data (собирать с -fno-jump-tables; константы не класть в .text атрибутами). Байтовое
   * или 16-битное чтение из .text — ошибка доступа (LoadStoreError). Указатели на функции модуля
   * загрузчик сам переводит на шину команд внутреннего ОЗУ.
   *
   * Звать, только если size таблицы вмещает поле (прошивка 0.1.157+). */
  int (*code_ram)(uint32_t bytes, uint32_t* granted);
  int (*module_open_ex)(const char* name, uint32_t flags, void* arg1, void* arg2, void** handle,
                        int* entry_result, uint32_t* placed);

  /* --- с ABI minor 20 (прошивка 0.1.165): файлы данных приложения с карты Evo ---
   * Большие файлы приложения (у Quake 2 — PAK0.PAK, 50–180 МБ) лежат на карте Evo рядом с его
   * программой Z80. Общий механизм, как у ELF и ядер ПЛИС: программа Z80 шлёт файл MOD_QUERY с флагом
   * 0x04 ([флаги][длина][время FAT][имя, 0][приложение, 0]), MOD_PUT и MOD_COMMIT; ESP кладёт его на
   * флешку USB в /SYSTEM/CACHE/<ПРИЛОЖЕНИЕ>/<ИМЯ> со временем файла с карты и в следующий раз, если
   * длина та же и копия не старее, не просит (ответ 0). Нет флешки (прошивка 0.1.166+) — файл остаётся
   * на карте Evo, и data_read берёт его куски по запросу у программы Z80 (она называет в MOD_QUERY
   * номер файла за именем приложения — ответ 5); приложению разницы нет, только чтение медленнее
   * (~100 КБ/с, флешка — ~1 МБ/с). Прошивка 0.1.165 без флешки отвечала 4, и data_open такого файла —
   * ZM_NOT_FOUND.
   * <ПРИЛОЖЕНИЕ> — имя ELF приложения без «.ELF» (Q2.ELF → Q2): data_open ищет в папке того
   * приложения, которое его зовёт.
   * data_open — открыть файл name (8.3): *file — дескриптор, *size — длина. ZM_OK; ZM_NOT_FOUND —
   * файла нет (программа Z80 его не прислала и на учёт не поставила); ZM_ERROR — дескрипторы
   * кончились (до 8). data_read — до count байтов с offset в data: ZM_OK, *got — сколько (меньше count
   * только у конца файла); ZM_ERROR — отказ флешки (её вынули) или программа Z80 не ответила трижды по
   * 4 с (её сбросили). Любая задача приложения; одновременные чтения идут по очереди. data_close —
   * закрыть; при выгрузке приложения ядро закрывает оставшиеся само.
   * Звать, только если size таблицы вмещает поля. */
  int (*data_open)(const char* name, void** file, uint32_t* size);
  int (*data_read)(void* file, uint32_t offset, void* data, uint32_t count, uint32_t* got);
  void (*data_close)(void* file);

  /* --- с ABI minor 21 (прошивка 0.1.168): проверенное чтение регистров ядра по LINK ---
   * link_read не защищён ничем: у обмена нет контрольной суммы, а ядра отдают регистр из своего домена
   * тактов «как есть», без синхронизации. Поэтому изредка слово приходит неверным — испорченным на
   * проводе или «рваным» (значение сменилось посреди выдачи: часть битов от старого, часть от нового).
   * 24.11.2026 на плате Quake 2 прочитал FIFO_FREE = 0x858 при пределе 0x800.
   * link_read_checked читает те же слова два раза подряд, и между чтениями LINK никому не отдаётся.
   * Все слова совпали — их и отдаёт. Нет — читает третий раз, и каждое слово — медиана трёх (то, что
   * посередине по величине). Так одно испорченное чтение из трёх отбрасывается и у постоянного
   * регистра, и у счётчика, который меняется сам (FIFO_FREE): медиана не выходит за пределы двух
   * целых чтений. Два испорченных чтения из трёх не спасает.
   * Цена — два обмена, если слово не менялось, три — если менялось: для регистров состояния, а не для
   * потоков данных. Адрес кратен 4, count — до 16. ZM_OK или ZM_ERROR (LINK не работает).
   * Звать, только если size таблицы вмещает поле: в прошивке старше 0.1.168 его нет — тогда
   * читать дважды самому. */
  int (*link_read_checked)(uint32_t address, uint32_t* words, uint32_t count);

  /* --- с ABI minor 22 (прошивка 0.1.176): запись в окно ядра длинными транзакциями DMA ---
   * Зачем. link_burst кладёт слова в буфер контроллера SPI процессором: транзакция — не длиннее 16
   * слов, и на каждую уходит ~5 мкс сверх передачи. 27.11.2026 на плате Quake 2 так получил ~1,75
   * слова/мкс при LINK 40 МГц (8,3 мс на 14 800 слов кадра), а линия даёт ~5 слов/мкс.
   * link_burst_dma шлёт те же слова транзакциями до ZM_LINK_DMA_WORDS (256 слов, 1 КБ) через DMA:
   * ~4,7 слова/мкс. Слова копируются (с разворотом байтов) в два буфера прошивки во внутреннем ОЗУ,
   * и пока DMA шлёт один кусок, процессор готовит следующий. Буфер приложения может лежать где
   * угодно (PSRAM) и свободен сразу по возврату — и с ZM_LINK_NOWAIT.
   *
   * link_burst_dma(address, words, count, flags) — count слов (сколько угодно) в окно ядра. Каждая
   * транзакция начинается с address (как у link_burst); внутри неё ведомый ведёт адрес +4 за слово,
   * поэтому окно address … address + 4 * ZM_LINK_DMA_WORDS − 4 должно быть одной очередью (у Quake 2
   * — окно 0x40000…0x7FFFC). Адрес кратен 4. Ждать ли конца:
   *   flags = 0              — вызов возвращается, когда все слова на линии и транзакция закрыта;
   *   flags = ZM_LINK_NOWAIT — как только запущена последняя транзакция: она идёт ещё до ~52 мкс
   *                            (256 слов на 40 МГц), а приложение тем временем готовит следующую
   *                            пачку. Любой следующий обмен по LINK — link_read, link_read_checked,
   *                            link_write, link_burst, link_burst_dma из любой задачи и обмены самой
   *                            прошивки — сначала дожидается её сам; link_burst_wait — дождаться явно.
   * Итог: ZM_OK; ZM_NO_MEMORY — не нашлось буферов (2 × 1 КБ внутреннего ОЗУ, которое видно DMA, с
   * запасом ядра 12 КБ) или канала DMA: ничего не послано, остаётся link_burst; ZM_ERROR — LINK не
   * работает, неверные аргументы или транзакция не кончилась за 50 мс — эта или прошлый «хвост» без
   * ожидания (тогда ничего из этого вызова не послано); сколько слов дошло до ядра — не известно.
   * Буферы и канал прошивка берёт при первом вызове и держит до выгрузки приложения.
   *
   * link_burst_wait() — дождаться последней транзакции, запущенной с ZM_LINK_NOWAIT. ZM_OK — она
   * кончилась (или её не было); ZM_ERROR — она не кончилась за 50 мс, даже если её дождался чужой
   * обмен (ошибка не теряется, пока её не вернут link_burst_wait или следующий link_burst_dma).
   * Звать, только если size таблицы вмещает поля: в прошивке старше 0.1.176 их нет — тогда link_burst. */
  int (*link_burst_dma)(uint32_t address, const uint32_t* words, uint32_t count, uint32_t flags);
  int (*link_burst_wait)(void);

  /* --- с ABI minor 23 (прошивка 0.1.193): свой кэш приложения на флешке USB ---
   * Папка /SYSTEM/CACHE/<ПРИЛОЖЕНИЕ>/ на флешке в USB-C модуля ESP32 (та же, что у файлов данных ABI 1.20;
   * <ПРИЛОЖЕНИЕ> — имя ELF без «.ELF»: TSAFARI.ELF → /SYSTEM/CACHE/TSAFARI) — приложению для его файлов
   * между запусками (браузер: картинки и таблицы стилей страниц). Пишет и читает сам ESP — в разы
   * быстрее кэша на карте Evo через программу Z80. Флешки нет — приложение работает, как без кэша
   * (cache_ready — 0).
   * Имена — относительно папки приложения, можно с подпапками: «IMAGES/0K3F9QAB.IMG». Только латиница,
   * цифры, «_», «-», «.», «$» и «/» между частями (до 32 знаков, частей до 4, всего до 96); части «.» и
   * «..» нельзя — из своей папки не выйти.
   * cache_ready — 1, если флешка вставлена и готова (ничего не запускает и не ждёт).
   * cache_open(name, mode, &file, &size): ZM_CACHE_READ — читать, *size — длина; ZM_CACHE_WRITE —
   *   записать заново: пишется во временный «имя.$$$» (недостающие папки создаются), настоящий файл
   *   до cache_close не тронут. ZM_OK; ZM_NOT_FOUND — файла нет (чтение) или флешки нет; ZM_ERROR —
   *   плохое имя, дескрипторы кончились (до 4) или отказ флешки.
   * cache_read(file, offset, data, count, &got) — до count байтов с offset: ZM_OK, *got меньше count
   *   только у конца файла; ZM_ERROR — отказ (флешку вынули).
   * cache_write(file, data, count) — дописать в конец файла записи: ZM_OK или ZM_ERROR (место кончилось).
   * cache_close(file, keep) — закрыть; файл записи: keep = 1 — встать на место настоящего (прежний —
   *   прочь; ZM_OK или ZM_ERROR), keep = 0 — удалить. Пропало питание посреди записи — под настоящим
   *   именем прежний файл или ничего, а «имя.$$$» останется: приложение увидит его в списке и удалит.
   * cache_remove(name) — удалить файл: ZM_OK, ZM_NOT_FOUND, ZM_ERROR (открыт или отказ).
   * cache_list(dir, each, context) — файлы папки dir ("" — сама папка приложения): each(context, имя,
   *   длина, время FAT: дата << 16 | время) на каждый файл (подпапки — нет). Имя действует только во
   *   время вызова each. Из each cache_* не звать: они ждут конца cache_list. ZM_OK; ZM_NOT_FOUND — нет
   *   папки или флешки. Список читает сам FatFs за один проход папки (не stat на каждый файл).
   * Скорость. Открыть или удалить файл — FatFs ищет его запись с начала папки, читая флешку по сектору
   * (16 записей 8.3) за передачу: в папке на 5000 файлов это в среднем ~150 передач на одно открытие.
   * Тысячи файлов выгоднее раскладывать по подпапкам (например, по первой букве имени: 36 папок по
   * ~150 файлов — ~5 передач). Длина куска у cache_read и cache_write — любая: прошивка сама делит его
   * по буферу драйвера флешки.
   * Любая задача приложения (лучше своя, не главная: передача флешке — миллисекунды на 4 КБ); вызовы
   * идут по очереди. Флешку вынули и вставили — открытые дескрипторы закрыты (их файлы — на прежнем
   * томе); при выгрузке приложения ядро закрывает оставшиеся само (записи — без замены).
   * Звать, только если size таблицы вмещает поля: в прошивке старше 0.1.193 их нет. */
  int (*cache_ready)(void);
  int (*cache_open)(const char* name, int mode, void** file, uint32_t* size);
  int (*cache_read)(void* file, uint32_t offset, void* data, uint32_t count, uint32_t* got);
  int (*cache_write)(void* file, const void* data, uint32_t count);
  int (*cache_close)(void* file, int keep);
  int (*cache_remove)(const char* name);
  int (*cache_list)(const char* dir, void (*each)(void* context, const char* name, uint32_t size, uint32_t stamp),
                    void* context);
};

/* Таблица приложения: заполняет приложение в main. */
struct zm_app {
  uint16_t size;
  uint16_t abi_major;
  uint16_t abi_minor;
  const char* name;              /* "player" */
  const char* version;           /* "1.0" */
  /* Команды Z80 из этого диапазона ядро отдаёт приложению (остальные — свои). */
  uint8_t command_first;
  uint8_t command_last;

  /* После загрузки: завести задачи, память. ZM_OK — приложение работает. */
  int (*start)(const zm_core_t* core);
  /* Перед выгрузкой: остановить свои задачи и вывод. Память освободит ядро. */
  void (*stop)(void);
  /* Команда Z80 (ядро обмена, ядро 1): ответить core->reply сразу, не
   * задерживаясь дольше нескольких миллисекунд. ZM_OK — команда своя. */
  int (*command)(uint8_t command, const uint8_t* data, uint16_t length);
  /* Раз за проход сетевого цикла (ядро 0); может быть NULL. */
  void (*poll)(uint32_t now_ms);

  /* --- с ABI minor 5 (ядро зовёт, только если size таблицы вмещает поля и они не NULL) ---
   * ui_model — снимок экрана в *model (поля, что помещаются в model->size): ядро зовёт его из
   * своей задачи экрана на ядре 1, 25–50 раз в секунду, пока Tang может показать экран, —
   * отвечать сразу, без долгих замков. ZM_OK — снимок есть; иначе экрана нет.
   * ui_cover — обложка, сведённая к side×side точек RGB565 (строками сверху вниз), в pixels:
   * ZM_OK или ZM_NOT_FOUND (нет). Ядро зовёт его, когда сменился cover_serial. */
  int (*ui_model)(zm_ui_model_t* model);
  int (*ui_cover)(uint16_t* pixels, uint16_t side);
};

#ifdef __cplusplus
}
#endif

#endif /* ZM_APP_H */
