/* SPDX-License-Identifier: GPL-3.0-or-later
 * I386.ELF 0.8 (23.12.2026): слой ESP ядра «ПК 386» VDAC4 (Cores/i386, личность 08).
 *
 * СОСТОЯНИЕ: 0.7 работает на плате; 0.8 на плате ещё не запускался. Устройства ПК (pc_ide.c, pc_kbc.c, pc_cmos.c,
 * pc_net.c) и ведение машины по LINK (pc_machine.c) проверены на ПК вместе с ядром (sim/, tests/); здесь — только
 * их связь с прошивкой ESP, она на ПК не проверяется.
 *
 * ЧТО ДЕЛАЕТ. Загружает ядро, ждёт, пока оно очистит память, кладёт в неё BIOS с карты Tang, подключает образы
 * жёсткого диска и компакт-диска, отпускает процессор ПК и дальше обслуживает его порты: читает кольцо
 * событий, отвечает на «ожидания», носит секторы между образами и буфером диска в ПЛИС.
 * Файлы (карта Tang, папка PC; их делают tools/make_roms.py и tools/make_hdd.py):
 *   /PC/BIOS.ROM    — BIOS, 64 КБ, ляжет по адресу F0000h (и в конец адресов — туда смотрит сброс 386);
 *   /PC/VGABIOS.ROM — BIOS видео, до 64 КБ, по адресу C0000h (VGA BIOS Bochs с расширением автора — ровно 64 КБ);
 *   /PC/HDD.IMG     — образ жёсткого диска (первое устройство IDE), необязателен;
 *   /PC/CDROM.ISO   — образ компакт-диска (второе устройство IDE), необязателен.
 *
 * 0.2 (до первого запуска на плате, по сверке с работающими слоями C64 и Amiga):
 *   — пути к файлам с косой чертой в начале, как у всех слоёв;
 *   — VGA BIOS до 64 КБ (0.1 принимал до 32 КБ и отказал бы нашему файлу);
 *   — рабочая задача — на ядре 0 процессора ESP с приоритетом 2, как у Amiga: она подолгу опрашивает ядро
 *     без пауз (загрузка DOS), а ответы плагину Evo идут на ядре 1 — им нельзя мешать;
 *   — код POST идёт в журнал, только когда он сменился: BIOS Bochs пишет в порт 80h тысячи раз подряд;
 *   — задача засыпает не после первого пустого опроса ядра, а после двадцати подряд (диск вдвое быстрее).
 *
 * 0.3 (после первого запуска на плате: «часы RTC не показывает»): часы CMOS берут настоящее время.
 *   В 0.1–0.2 времени у часов не было, и BIOS читал из них «1 января, 00:00:00» — DOS считал время от
 *   нуля. Теперь время — часы самой ESP (прошивка ставит их при включении по часам Evo, потом по сети),
 *   с часовым поясом прошивки (TZ из zifi.ini). BIOS читает часы при загрузке DOS, дальше время ведёт
 *   таймер ПК; программы, которые спрашивают часы сами (порты 70h/71h), тоже получают настоящее.
 * Образы с карты Evo и флешки — следующий шаг.
 *
 * 0.5: ЗВУК (pc_opl.c — AdLib, pc_sound.c — динамик и шкала времени, pc_sb.c — Sound Blaster 2.0 с DMA,
 * pc_audio.h — вывод), МЫШЬ Evo как мышь PS/2 и пункт меню NEW HARD DISK: новый образ диска с копией DOS
 * (pc_fat.c). Новое ядро ПЛИС для этого не нужно: записи в порты звука оно присылало и раньше.
 *
 * КЭШ ДИСКА (pc_cache.c): DOS просит диск по одному сектору и каждый раз ждёт карту. Слой держит прочитанное
 * в своей памяти (до 2 МБ PSRAM), а при чтении подряд берёт следующий сектор заранее, пока ПК занят прошлым.
 * Запись идёт на карту сразу: выключение питания ничего не теряет.
 *
 * 0.4: МЕНЮ ПО F11 (pc_menu.c) поверх картинки ПК: выбор образа жёсткого диска (*.IMG) и компакт-диска (*.ISO)
 * из папок карты Tang, смена и выемка компакт-диска на ходу, перезапуск ПК. Пока меню открыто, клавиши идут
 * ему; саму F11 ПК не получает. Выбор запоминается в /CORES/i386.cfg (строки hdd=… и cd=…) и берётся при
 * следующем пуске; без файла — прежние /PC/HDD.IMG и /PC/CDROM.ISO.
 *
 * Команды плагина WC VDAC4 Cores — как у C64.ELF и MD.ELF: START 0x70, INPUT 0x71, STATUS 0x72, EXIT 0x73.
 * Клавиатура Evo приходит кодами PS/2 набора 2 — ровно то, что ждёт контроллер клавиатуры ПК (pc_kbc.c).
 *
 * 0.8: СЕТЬ — карта NE2000 (pc_net.c), «домашняя сеть» 10.0.2.0/24 для ПК (pc_nat.c) и выход в Wi-Fi (pc_wifi.h).
 *      Нужно ядро 0.2 (b20): в нём второй буфер для порта данных карты. Со старым ядром ПК работает без сети.
 *
 * 0.7: ГРОМКОСТЬ — штатный нормализатор прошивки (pc_level.h): Doom играл на −36 LUFS, теперь всё выводится к −12.
 *      Бесконечный писк: очередь звука забивали записи «покажи счётчик таймера», и команда «выключить динамик»
 *      терялась (pc_snd_event). RESET PC после Doom — с первого раза: сброс чистит байт CMOS 0Fh (pc_cmos_reset).
 *
 * 0.6: щелчки в звуке. Чтение памяти ПК шло с произвольного адреса, и на границе строки SDRAM (1 КБ) вместо звука
 *      приходили чужие байты (pc_machine_mem_read). Блоки Sound Blaster, идущие подряд, играют без паузы на стыке, а
 *      пока ESP занята картой памяти, звук её ждёт и догоняет (pc_sb.c). Пересчёт частоты — моно (pc_resample.h).
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <sys/time.h>
#include <time.h>

#include "zm_app.h"
#include "pc_machine.h"
#include "pc_menu.h"
#include "pc_fat.h"
#include "pc_cache.h"

#define APP_VERSION "0.16"
#define PC_PERSONALITY 0x08u
#define SILENCE_MS 1500u            /* плагин молчит дольше — Evo сбросилась: назад в слот 0 */
#define RAM_KB 7680u                /* память ПК: 7,5 МБ (ещё 0,5 МБ SDRAM — видеопамять) */
#define IDLE_POLLS 20               /* столько пустых опросов ядра подряд — и задача засыпает на 1 мс */

static const zm_core_t *core;
static volatile int state, running, exit_req;      /* state: 0 — ждём START, 1 — пуск, 2 — работает, 3 — вышли, 255 — ошибка */
static volatile int worker_done = 1;
static char core_name[16] = "I386";
static char error_text[64];
static uint32_t core_version;
static void *lock, *wake;

/* очередь от плагина (под lock): байты PS/2 клавиатуры Evo */
static uint8_t ps2_ring[256];
static uint8_t ps2_head, ps2_tail;
static uint32_t alive_ms;
/* мышь Evo (под lock): накопленный сдвиг и кнопки. Плагин шлёт счётчики Kempston — их разность и есть сдвиг */
static int32_t mouse_x, mouse_y;
static uint8_t mouse_buttons, mouse_last_x, mouse_last_y, mouse_base = 1;

static pc_machine_t machine;
static void *hdd_file, *cd_file;
static uint32_t hdd_sectors, cd_sectors;             /* длина файлов образов, секторов по 512 байт */
static pc_cache_t hdd_cache;                         /* кэш жёсткого диска и его память (PSRAM) */
static uint8_t *cache_mem;
static uint32_t cache_bytes;
static pc_menu_t menu;
static uint8_t menu_enter;
static int screen_scale;
#define CFG_PATH "/CORES/i386.cfg"
static char hdd_path[PC_MENU_PATH] = "/PC/HDD.IMG";       /* что подключать; меняются из меню и из i386.cfg */
static char cd_path[PC_MENU_PATH] = "/PC/CDROM.ISO";

static void fail(const char *text)
{
    strncpy(error_text, text, sizeof error_text - 1);
    error_text[sizeof error_text - 1] = 0;
    core->log("i386: %s", text);
    state = 255;
}

#include "pc_audio.h"
#include "pc_wifi.h"

/* --- LINK: прошивка даёт за вызов не больше 16 слов --- */
static int io_read(void *ctx, uint32_t addr, uint32_t *words, uint32_t count)
{
    (void)ctx;
    for (uint32_t i = 0; i < count; ) {
        const uint32_t n = count - i < 16 ? count - i : 16;
        if (core->link_read(addr + i * 4, words + i, n) != ZM_OK) return -1;
        i += n;
    }
    return 0;
}
static int io_write(void *ctx, uint32_t addr, const uint32_t *words, uint32_t count)
{
    (void)ctx;
    for (uint32_t i = 0; i < count; ) {
        const uint32_t n = count - i < 16 ? count - i : 16;
        if (core->link_write(addr + i * 4, words + i, n) != ZM_OK) return -1;
        i += n;
    }
    return 0;
}

/* --- образы дисков на карте Tang: секторы по 512 байт; карта занята — повторить --- */
static int img_tries = 200;                          /* чтение впрок занятую карту не ждёт: ставит здесь 1 */
static int img_read(void *file, uint32_t sector, uint32_t count, uint8_t *data)
{
    for (int tries = 1; ; tries++) {
        const int r = core->sd_pread(file, sector, data, count);
        if (r == ZM_OK) return 0;
        if (r != ZM_BUSY || tries >= img_tries) return -1;
        core->delay(5);
    }
}
static int hdd_read(void *ctx, uint32_t lba, uint32_t count, uint8_t *data) { return img_read(ctx, lba, count, data); }
static int hdd_write(void *ctx, uint32_t lba, uint32_t count, const uint8_t *data)
{
    for (int tries = 0; tries < 200; tries++) {
        const int r = core->sd_pwrite(ctx, lba, data, count);
        if (r == ZM_OK) return 0;
        if (r != ZM_BUSY) return -1;
        core->delay(5);
    }
    return -1;
}
/* сектор компакт-диска — 2048 байт, то есть четыре сектора файла */
static int cd_read(void *ctx, uint32_t lba, uint32_t count, uint8_t *data) { return img_read(ctx, lba * 4, count * 4, data); }

/* Файл с карты — в память ПК по адресу addr; max — наибольший размер, байт. Возвращает байт или −1. */
static int32_t load_rom(const char *path, uint32_t addr, uint32_t max, int align_end)
{
    static uint8_t sector[512];
    uint32_t sectors = 0;
    void *f = NULL;
    if (core->sd_open(path, 0, &sectors, &f) != ZM_OK) return -1;
    uint32_t bytes = sectors * 512;
    if (bytes == 0 || bytes > max) { core->sd_close(f); return -1; }
    if (align_end) addr += max - bytes;             /* BIOS короче 64 КБ прижимается к концу сегмента */
    for (uint32_t s = 0; s < sectors; s++) {
        if (img_read(f, s, 1, sector) != 0 || pc_machine_mem_write(&machine, addr + s * 512, sector, 512) != 0) {
            core->sd_close(f);
            return -1;
        }
    }
    core->sd_close(f);
    return (int32_t)bytes;
}

/* Время для часов CMOS — часы ESP в местном времени. Если прошивка время дать не смогла, поля остаются
 * какими пришли (pc_cmos.c ставит туда 1 января 2026). День недели у часов ПК: 1 — воскресенье. */
static void pc_now(void *ctx, pc_time_t *t)
{
    struct timeval tv;
    struct tm local;
    (void)ctx;
    if (gettimeofday(&tv, NULL) != 0) return;
    const time_t seconds = tv.tv_sec;
    if (!localtime_r(&seconds, &local)) return;
    t->year = local.tm_year + 1900;
    t->month = local.tm_mon + 1;
    t->day = local.tm_mday;
    t->hour = local.tm_hour;
    t->minute = local.tm_min;
    t->second = local.tm_sec;
    t->weekday = local.tm_wday + 1;
}

static void on_post(void *ctx, uint8_t code)
{
    static int last = -1;
    (void)ctx;
    if (code == last) return;                       /* BIOS повторяет один код тысячи раз — в журнал только смену */
    last = code;
    core->log("i386: POST %02X", code);
}

static void close_images(void)
{
    if (hdd_file) { core->sd_close(hdd_file); hdd_file = NULL; }
    if (cd_file) { core->sd_close(cd_file); cd_file = NULL; }
}

/* Кэш: память берём один раз на всё время работы; мало свободной — кэш поменьше, нет совсем — работаем без него. */
static void cache_alloc(void)
{
    if (cache_mem) return;
    for (cache_bytes = PC_CACHE_LINES * PC_CACHE_LINE * 512; cache_bytes >= 256u * 1024; cache_bytes /= 2) {
        cache_mem = core->alloc(cache_bytes, ZM_MEM_PSRAM);
        if (cache_mem) break;
    }
    if (!cache_mem) cache_bytes = 0;
    core->log("i386: disk cache %u KB", (unsigned)(cache_bytes / 1024));
}
static void cache_free(void)
{
    if (hdd_cache.hits || hdd_cache.misses)
        core->log("i386: disk cache: %u sectors from memory, %u waited for the card, %u read ahead",
                  (unsigned)hdd_cache.hits, (unsigned)hdd_cache.misses, (unsigned)hdd_cache.prefetched);
    memset(&hdd_cache, 0, sizeof hdd_cache);
    if (cache_mem) core->free(cache_mem);
    cache_mem = NULL;
}
/* Прочитать впрок один сектор. 1 — читали. Занятую карту не ждём: это чтение никому не срочно. */
static int cache_ahead(void)
{
    img_tries = 1;
    const int did = pc_cache_idle(&hdd_cache);
    img_tries = 200;
    return did;
}

/* --- образы: подключить к контроллеру IDE --- */
/* Жёсткий диск. Звать, когда процессор ПК остановлен или ещё не пущен. 0 — подключён. */
static int attach_hdd(const char *path)
{
    uint32_t sectors = 0;
    void *file = NULL;
    if (core->sd_open(path, 1, &sectors, &file) != ZM_OK || !sectors) return -1;
    if (hdd_file) core->sd_close(hdd_file);
    hdd_file = file;
    hdd_sectors = sectors;
    const pc_blk_t raw = {hdd_file, sectors, hdd_read, hdd_write};
    pc_cache_init(&hdd_cache, &raw, cache_mem, cache_bytes);          /* другой образ — кэш пуст */
    const pc_blk_t blk = {&hdd_cache, sectors, pc_cache_read, pc_cache_write};
    pc_ide_attach(&machine.ide, 0, PC_IDE_DISK, &blk);
    machine.cmos.ram[0x12] = 0xF0;                  /* CMOS: первый жёсткий диск есть */
    machine.cmos.ram[0x19] = 47;
    snprintf(hdd_path, sizeof hdd_path, "%s", path);
    core->log("i386: hard disk %s, %u MB", path, (unsigned)(sectors / 2048));
    return 0;
}
/* Компакт-диск: вставить образ (path) или вынуть диск (NULL). Можно на ходу: привод сообщит ПК о смене. */
static int insert_cd(const char *path)
{
    if (!path) {
        pc_ide_insert(&machine.ide, 1, NULL);
        if (cd_file) { core->sd_close(cd_file); cd_file = NULL; }
        cd_path[0] = 0;
        core->log("i386: CD ejected");
        return 0;
    }
    uint32_t sectors = 0;
    void *file = NULL;
    if (core->sd_open(path, 0, &sectors, &file) != ZM_OK || sectors < 4) return -1;
    void *old = cd_file;
    cd_file = file;
    cd_sectors = sectors;
    const pc_blk_t blk = {cd_file, sectors / 4, cd_read, NULL};
    pc_ide_insert(&machine.ide, 1, &blk);
    if (old) core->sd_close(old);
    snprintf(cd_path, sizeof cd_path, "%s", path);
    core->log("i386: CD %s, %u MB", path, (unsigned)(sectors / 2048));
    return 0;
}

/* --- настройки: /CORES/i386.cfg, строки «hdd=путь» и «cd=путь» (пустой путь — ничего не подключать) --- */
static void cfg_load(void)
{
    // Для 0.13.3 и новее (ветка 0.13) без настройки стартуем в 95%, как в проверенной 0.13.2.
    const int two_sizes = pc_menu_scale_count(core_version) == 2;
    screen_scale = two_sizes ? 1 : 0;
    uint8_t *data = NULL;
    size_t size = 0;
    if (core->sd_read(CFG_PATH, &data, &size, 1024, NULL) != ZM_OK || !data) return;
    for (size_t at = 0; at < size; ) {
        size_t end = at;
        while (end < size && data[end] != '\n' && data[end] != '\r') end++;
        const size_t len = end - at;
        if (len >= 4 && !memcmp(data + at, "hdd=", 4) && len - 4 < sizeof hdd_path) { memcpy(hdd_path, data + at + 4, len - 4); hdd_path[len - 4] = 0; }
        if (len >= 3 && !memcmp(data + at, "cd=", 3) && len - 3 < sizeof cd_path) { memcpy(cd_path, data + at + 3, len - 3); cd_path[len - 3] = 0; }
        if (len == 7 && !memcmp(data + at, "size=95", 7)) screen_scale = 1;
        if (len == 7 && !memcmp(data + at, "size=90", 7)) screen_scale = two_sizes ? 1 : 2;
        if (len == 8 && !memcmp(data + at, "size=100", 8)) screen_scale = 0;
        at = end + 1;
    }
    core->free(data);
}
static int cfg_save(void)
{
    static char text[2 * PC_MENU_PATH + 32];
    const int len = snprintf(text, sizeof text, "hdd=%s\ncd=%s\nsize=%d\n", hdd_path, cd_path, 100 - 5 * screen_scale);
    if (len <= 0 || (size_t)len >= sizeof text || core->sd_write(CFG_PATH, (const uint8_t *)text, (size_t)len, NULL) != ZM_OK) {
        core->log("i386: settings were not saved to %s", CFG_PATH);
        return 1;
    }
    return 0;
}

static int apply_scale(int scale)
{
    const uint32_t v = 0x535A0000u | (uint32_t)scale;
    uint32_t check = 0;
    if (scale < 0 || scale >= pc_menu_scale_count(core_version)) return -1;
    if (core->link_write(0x21u * 4u, &v, 1) != ZM_OK ||
        core->link_read(0x21u * 4u, &check, 1) != ZM_OK || check != v) return -1;
    return 0;
}

static int menu_scale(void *ctx, int scale)
{
    (void)ctx;
    if (apply_scale(scale) != 0) return -1;
    screen_scale = scale;
    return cfg_save();
}

/* Перезапуск ПК: процессор в сброс, устройства в начальное состояние, пуск. BIOS остаётся в памяти. */
static void restart_pc(void)
{
    pc_machine_run(&machine, 0);
    pc_machine_poll(&machine);      /* остаток кольца — сейчас: иначе старая запись оживит карту или ноту после сброса */
    pc_ide_reset(&machine.ide);
    pc_kbc_reset(&machine.kbc);
    pc_sb_reset(&machine.sb);
    pc_cmos_reset(&machine.cmos);
    net_reset();
    snd.ctl_in = 0;
    snd_restart = 1;
    core->delay(2);
    pc_machine_run(&machine, 1);
    core->log("i386: PC restarted");
}

/* --- меню F11: окно рисует ПЛИС (pc_osd.sv), текст и состояние идут по LINK --- */
#define L_OSD_CTRL 0x30u            /* [0] показать, [13:8] подсвеченная строка (63 — нет) */
#define L_OSD_BAND 0x34u            /* строки на подложке */
#define L_OSD_RULE 0x35u            /* строки с разделителем */
#define W_OSD      0x0C00u          /* окно текста: 16 слов на строку, по 4 знака в слове */
static void osd_row(void *ctx, int row, const char *text, int color)
{
    uint32_t words[16];
    (void)ctx;
    memset(words, 0, sizeof words);
    for (int i = 0; text[i] && i < 56; i++) {
        unsigned c = (unsigned char)text[i];
        if (c >= 'a' && c <= 'z') c -= 32;          /* в шрифте окна только заглавные */
        if (c < 0x20 || c > 0x5f) c = '?';
        words[i / 4] |= ((uint32_t)color << 6 | (c - 0x20)) << (8 * (i % 4));
    }
    core->link_write((W_OSD + (uint32_t)row * 16u) * 4u, words, 16);
}
static void osd_show(void *ctx, int visible, int selected, uint32_t band_rows, uint32_t rule_rows)
{
    uint32_t v;
    (void)ctx;
    v = band_rows; core->link_write(L_OSD_BAND * 4u, &v, 1);
    v = rule_rows; core->link_write(L_OSD_RULE * 4u, &v, 1);
    v = (uint32_t)(selected < 0 ? 63 : selected) << 8 | (visible ? 1u : 0u);
    core->link_write(L_OSD_CTRL * 4u, &v, 1);
}
static int menu_list(void *ctx, const char *path, const char *suffix, uint32_t skip, pc_menu_entry_t *out, int cap, int *more)
{
    static zm_sd_entry_t raw[16];
    uint32_t count = 0;
    int next = 0, r = ZM_BUSY;
    (void)ctx;
    if (cap > 16) cap = 16;
    for (int tries = 0; tries < 100 && r == ZM_BUSY; tries++) {
        r = core->sd_list(path, suffix, skip, raw, (uint32_t)cap, &count, &next, NULL);
        if (r == ZM_BUSY) core->delay(5);
    }
    if (r != ZM_OK) return -1;
    for (uint32_t i = 0; i < count; i++) {
        snprintf(out[i].name, sizeof out[i].name, "%.*s", (int)sizeof out[i].name - 1, raw[i].name);   /* длинное имя обрезается */
        out[i].size = raw[i].size;
        out[i].dir = raw[i].flags & 1;
    }
    *more = next;
    return (int)count;
}
static int menu_set_hdd(void *ctx, const char *path)
{
    (void)ctx;
    if (strcmp(path, hdd_path) || !hdd_file) {
        /* сначала убедиться, что образ открывается: ПК останавливаем, только когда есть чем его заменить */
        uint32_t sectors = 0;
        void *probe = NULL;
        if (core->sd_open(path, 1, &sectors, &probe) != ZM_OK || !sectors) return -1;
        core->sd_close(probe);
        pc_machine_run(&machine, 0);
        if (attach_hdd(path) != 0) { restart_pc(); return -1; }
        cfg_save();
    }
    restart_pc();
    return 0;
}
static int menu_set_cd(void *ctx, const char *path)
{
    (void)ctx;
    if (insert_cd(path) != 0) return -1;
    cfg_save();
    return 0;
}
static int menu_cad(void *ctx) { (void)ctx; return pc_kbc_ctrl_alt_del(&machine.kbc); }
static void menu_reset(void *ctx) { (void)ctx; restart_pc(); }

/* Перед каждым файлом: показать имя, дать подышать остальным задачам, проверить, не пора ли выходить. */
static int create_progress(void *ctx, const char *name)
{
    char line[40];
    snprintf(line, sizeof line, " COPYING DOS: %.13s", name);
    osd_row(ctx, 27, line, 1);
    core->delay(1);
    return exit_req || !running;
}
/* Сравнение путей без учёта регистра: имена на карте FAT пишут и так, и так. */
static int same_path(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        const int x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a, y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;
        if (x != y) return 0;
    }
    return *a == *b;
}
/* Новый образ жёсткого диска: файл /PC/DISKn.IMG нужной длины, разметка и копия DOS и DOS Navigator.
 * ОТКУДА СИСТЕМА. С установочного компакт-диска ядра /PC/I386.ISO: на нём DOS и DOS Navigator есть всегда, и
 * испортить его программы ПК не могут — образ компакт-диска только читается. (До слоя 0.11 система бралась с
 * текущего диска C:, и с диска, созданного раньше, DOS Navigator на новый диск не попадал — на том его не было.)
 * Нет такого файла или он не тот — берём DOS с текущего диска C:.
 * Пока идёт копирование, ПК стоит на ближайшем обращении к устройствам и потом продолжает с того же места. */
#define BASE_IMAGE "/PC/I386.ISO"
static int menu_create(void *ctx, int size, int lang, char *path, int cap)
{
    static const uint16_t cylinders[4] = {136, 508, 1015, 2048};     /* 70, 250, 500 МБ и 1 ГБ (1008 МБ) */
    const uint32_t sectors = (uint32_t)cylinders[size] * 1008u;
    uint32_t got = 0;
    void *file = NULL;
    int n, r = ZM_BUSY;
    if (core->size < offsetof(zm_core_t, sd_create) + sizeof core->sd_create || !core->sd_create) return -2;
    for (n = 1; n < 100; n++) {                                      /* первое свободное имя */
        snprintf(path, (size_t)cap, "/PC/DISK%d.IMG", n);
        r = ZM_BUSY;
        for (int tries = 0; tries < 100 && r == ZM_BUSY; tries++) { r = core->sd_open(path, 0, &got, &file); if (r == ZM_BUSY) core->delay(5); }
        if (r == ZM_NOT_FOUND) break;
        if (r != ZM_OK) return -2;
        core->sd_close(file);
    }
    if (n == 100) return -2;
    core->log("i386: creating %s, %u MB", path, (unsigned)(sectors / 2048));
    const uint32_t t0 = core->millis();
    r = ZM_BUSY;
    for (int tries = 0; tries < 100 && r == ZM_BUSY; tries++) { r = core->sd_create(path, sectors); if (r == ZM_BUSY) core->delay(5); }
    if (r != ZM_OK) { core->log("i386: sd_create %d", r); return r == ZM_NO_MEMORY ? -1 : -2; }
    if (core->sd_open(path, 1, &got, &file) != ZM_OK || got < sectors) { if (file) core->sd_close(file); return -2; }
    const int language = lang ? PC_FAT_LANG_RU : PC_FAT_LANG_EN;
    const pc_blk_t dst = {file, sectors, hdd_read, hdd_write}, now = {hdd_file, hdd_sectors, hdd_read, NULL};
    void *base = NULL;
    uint32_t base_sectors = 0;
    if (cd_file && same_path(cd_path, BASE_IMAGE)) { base = cd_file; base_sectors = cd_sectors; }   /* он уже открыт: вставлен в привод */
    else {
        r = ZM_BUSY;
        for (int tries = 0; tries < 100 && r == ZM_BUSY; tries++) { r = core->sd_open(BASE_IMAGE, 0, &base_sectors, &base); if (r == ZM_BUSY) core->delay(5); }
        if (r != ZM_OK) base = NULL;
    }
    const pc_blk_t from = {base, base_sectors, hdd_read, NULL};
    r = base ? pc_fat_create(&dst, &from, language, create_progress, ctx) : 0;
    core->log("i386: %s: DOS from %s", path, r > 0 ? BASE_IMAGE : hdd_file ? hdd_path : "nowhere");
    if (r == 0) r = pc_fat_create(&dst, hdd_file ? &now : NULL, language, create_progress, ctx);   /* запасной источник — диск C: */
    if (base && base != cd_file) core->sd_close(base);
    core->sd_close(file);
    core->log("i386: %s: result %d, %u ms", path, r, (unsigned)(core->millis() - t0));
    return r > 0 ? 0 : r == 0 ? 1 : r == PC_FAT_STOPPED ? -3 : -2;
}

/* --- ядро и пуск ПК --- */
static int load_core(void)
{
    if (!running || exit_req) return 0;
    core->log("i386: loading core %s", core_name);
    const int r = core->core_load(core_name, &core_version);
    if (r == ZM_NOT_FOUND) { fail("core not found in the BL616 cache nor on the Tang SD (\\CORES)"); return 0; }
    if (r != ZM_OK) { fail("core did not start (Tang is back in TS-Config)"); return 0; }
    if ((core_version >> 24) != PC_PERSONALITY) {
        fail("loaded core is not PC 386 (VERSION personality)");
        core->core_back(10000);
        return 0;
    }
    const pc_link_io_t io = {NULL, io_read, io_write};
    if (pc_machine_init(&machine, &io, RAM_KB, pc_now, NULL) != 0) { fail("LINK exchange with the core failed"); core->core_back(10000); return 0; }
    machine.on_post = on_post;
    pc_snd_init(&snd);
    pc_machine_sound(&machine, &snd);
    snd.pos = pc_snd_sample(machine.now8);
    snd_set_now(snd.pos);
    /* память после включения ядро очищает около 0,2 с */
    int ready = 0;
    for (int i = 0; i < 200 && !ready; i++) { ready = pc_machine_ram_ready(&machine); if (!ready) core->delay(10); }
    if (!ready) { fail("core did not clear the memory"); core->core_back(10000); return 0; }

    const int32_t bios = load_rom("/PC/BIOS.ROM", 0xF0000, 0x10000, 1);
    if (bios < 0) { fail("no /PC/BIOS.ROM on the Tang SD (64 KB)"); core->core_back(10000); return 0; }
    const int32_t vga = load_rom("/PC/VGABIOS.ROM", 0xC0000, 0x10000, 0);
    if (vga < 0) { fail("no /PC/VGABIOS.ROM on the Tang SD (up to 64 KB)"); core->core_back(10000); return 0; }

    /* образы: что выбрано в меню в прошлый раз (i386.cfg), иначе — /PC/HDD.IMG и /PC/CDROM.ISO */
    hdd_file = cd_file = NULL;
    cache_alloc();
    cfg_load();
    if (!hdd_path[0] || attach_hdd(hdd_path) != 0) { core->log("i386: no hard disk image (%s)", hdd_path); hdd_path[0] = 0; }
    pc_ide_attach(&machine.ide, 1, PC_IDE_CDROM, NULL);          /* привод есть всегда, диск — если есть образ */
    if (cd_path[0]) {
        char path[PC_MENU_PATH];
        snprintf(path, sizeof path, "%s", cd_path);
        if (insert_cd(path) != 0) cd_path[0] = 0;
    }
    pc_ide_reset(&machine.ide);
    net_start();
    {
        const pc_menu_host_t host = {NULL, osd_row, osd_show, menu_list, menu_set_hdd, menu_set_cd, menu_reset, menu_create,
                                     menu_scale, menu_cad};
        pc_menu_init(&menu, &host, core_version);
        if (menu.scale_count) {
            if (apply_scale(screen_scale) == 0) menu.scale = screen_scale;
            else core->log("i386: SIZE startup LINK error");
        }
        osd_show(NULL, 0, -1, 0, 0);
    }

    core->mutex_lock(lock);
    ps2_head = ps2_tail = menu_enter = 0;
    mouse_x = mouse_y = 0; mouse_base = 1; mouse_buttons = 0;
    alive_ms = core->millis();
    core->mutex_unlock(lock);
    pc_machine_run(&machine, 1);
    state = 2;
    core->log("i386: PC runs, core VERSION %08X, BIOS %d bytes, VGA BIOS %d bytes", (unsigned)core_version, (int)bios, (int)vga);
    {
        pc_time_t now = {0, 0, 0, 0, 0, 0, 0};
        pc_now(NULL, &now);
        core->log("i386: clock for the PC %04d-%02d-%02d %02d:%02d:%02d", now.year, now.month, now.day, now.hour, now.minute, now.second);
    }
    return 1;
}

static void leave_core(void)
{
    pc_machine_run(&machine, 0);
    net_leave();
    close_images();
    cache_free();
    if (core->core_back(10000) != ZM_OK) { fail("could not return the Tang to TS-Config (slot 0)"); return; }
    state = 3;
}

/* Один байт клавиатуры Evo (коды PS/2 набора 2). Код клавиши идёт с приставками: E0 — «расширенная»,
 * F0 — «отпущена». Собираем клавишу целиком и решаем, чья она: F11 открывает и закрывает меню и до ПК
 * не доходит; пока меню открыто, нажатия идут ему, отпускания пропадают; иначе байты идут ПК как пришли. */
static void key_byte(uint8_t b)
{
    static uint8_t seq[6];
    static int len, extended, released;
    if (len < (int)sizeof seq) seq[len++] = b;
    if (b == 0xE0 || b == 0xE1) { extended = 1; return; }
    if (b == 0xF0) { released = 1; return; }
    const int ext = extended, up = released, n = len;
    extended = released = len = 0;
    // После закрытия окна не передавать в гостевую ОС автоповтор
    // и отпускание того Enter, которым вызвана команда меню.
    if (b == 0x5A) {
        const int bit = 1 << !!ext;
        if (menu_enter & bit) {
            if (up) menu_enter &= ~bit;
            return;
        }
        if (menu.open && !up) menu_enter |= bit;
    }
    if (b == 0x78 && !ext) {                         /* F11 */
        if (up) return;
        if (menu.open) pc_menu_key(&menu, PC_KEY_MENU);
        else { pc_menu_set_images(&menu, hdd_path, cd_path); pc_menu_open(&menu); }
        return;
    }
    if (menu.open) {
        int key = 0;
        if (up) return;
        if (b == 0x75) key = PC_KEY_UP;
        else if (b == 0x72) key = PC_KEY_DOWN;
        else if (b == 0x6B) key = PC_KEY_LEFT;
        else if (b == 0x74) key = PC_KEY_RIGHT;
        else if (b == 0x7D) key = PC_KEY_PGUP;
        else if (b == 0x7A) key = PC_KEY_PGDN;
        else if (b == 0x5A) key = PC_KEY_ENTER;
        else if (b == 0x76 && !ext) key = PC_KEY_ESC;
        else if (b == 0x66 && !ext) key = PC_KEY_BACK;
        if (key) pc_menu_key(&menu, key);
        return;
    }
    pc_kbc_key(&machine.kbc, seq, n);
}

/* Клавиши из очереди плагина — меню или контроллеру клавиатуры ПК. */
static void input_poll(void)
{
    uint8_t codes[32];
    int n = 0;
    core->mutex_lock(lock);
    while (ps2_tail != ps2_head && n < (int)sizeof codes) codes[n++] = ps2_ring[ps2_tail++];
    core->mutex_unlock(lock);
    for (int i = 0; i < n; i++) key_byte(codes[i]);
}
/* Мышь: пакет PS/2 — только когда ПК забрал прошлый; до тех пор сдвиг копится. */
static void mouse_poll(void)
{
    static uint8_t sent;                             /* кнопки в прошлом пакете */
    core->mutex_lock(lock);
    int dx = mouse_x, dy = mouse_y;
    const uint8_t buttons = mouse_buttons;
    if (menu.open) { mouse_x = mouse_y = dx = dy = 0; }
    core->mutex_unlock(lock);
    if (menu.open || (!dx && !dy && buttons == sent) || !pc_kbc_mouse_ready(&machine.kbc)) return;
    if (dx > 127) dx = 127;
    if (dx < -127) dx = -127;
    if (dy > 127) dy = 127;
    if (dy < -127) dy = -127;
    pc_kbc_mouse(&machine.kbc, dx, dy, buttons);     /* у Kempston и PS/2 вверх — плюс, кнопки в том же порядке */
    sent = buttons;
    core->mutex_lock(lock);
    mouse_x -= dx; mouse_y -= dy;
    core->mutex_unlock(lock);
}

static void worker(void *arg)
{
    (void)arg;
    while (running) {
        if (state != 1) { core->signal_wait(wake, 50); continue; }
        if (!load_core()) continue;
        uint32_t busy_since = core->millis();
        int idle_polls = 0;
        uint32_t sound_ms = 0, lock_check_ms = busy_since;
        int video_lost = 0, sys_lost = 0;
        while (running && state == 2) {
            input_poll();
            mouse_poll();
            /* Пока процессор ПК обращается к устройствам, опрашиваем без пауз: от задержки ответа зависит
             * скорость диска. Затишье — спим миллисекунду. Раз в 50 мс работы без пауз уступаем такт остальным
             * задачам прошивки. */
            const int did = pc_machine_poll(&machine) | net_to_pc();
            const uint32_t now = core->millis();
            /* Раз в миллисекунду — время машины звуковой задаче и ход Sound Blaster: забрать байты, дать прерывание */
            if (now != sound_ms) {
                sound_ms = now;
                const uint64_t t8 = pc_machine_time(&machine);
                pc_sb_run(&machine.sb, t8);
                snd_set_now(pc_sb_ready(&machine.sb, t8));
            }
            if (machine.error) { fail("LINK exchange with the core failed"); leave_core(); break; }
            /* Раз в секунду: не пропадал ли захват ФАПЧ (слово 50h; ядро это запоминает). Бит 28 — ФАПЧ HDMI,
             * бит 27 — ФАПЧ процессора и памяти (ядро 0.5 и новее). Ни развёртка, ни ПК от провала не сбрасываются,
             * но в журнале он должен быть виден. О каждой ФАПЧ сообщаем один раз. */
            if ((!video_lost || !sys_lost) && (int32_t)(now - lock_check_ms) >= 1000) {
                uint32_t ctl = 0;
                lock_check_ms = now;
                if (core->link_read(0x50u * 4u, &ctl, 1) == 0 && core_version >= 0x08030000u) {
                    if (!video_lost && (ctl >> 28 & 1)) { video_lost = 1; core->log("i386: HDMI PLL lost lock for a moment"); }
                    if (!sys_lost && core_version >= 0x08050000u && (ctl >> 27 & 1)) {
                        sys_lost = 1;
                        core->log("i386: system PLL lost lock for a moment");
                    }
                }
            }
            core->mutex_lock(lock);
            const int32_t quiet = (int32_t)(now - alive_ms);
            core->mutex_unlock(lock);
            if (exit_req || quiet > (int32_t)SILENCE_MS) {
                core->log(exit_req ? "i386: exit - back to slot 0" : "i386: the plugin is silent (Evo reset?) - back to slot 0");
                leave_core();
                break;
            }
            /* Спать — только после IDLE_POLLS пустых опросов подряд (около 3 мс): пока ПК читает сектор из буфера
             * диска, опрос пуст, но следующая команда придёт через доли миллисекунды — сон в 1 мс между
             * секторами замедлял бы диск вдвое. */
            if (did || cache_ahead()) idle_polls = 0;             /* ПК ничего не просит — читаем диск впрок */
            else idle_polls++;
            if (idle_polls >= IDLE_POLLS) { core->signal_wait(wake, 1); busy_since = core->millis(); }
            else if ((int32_t)(now - busy_since) > 50) { core->delay(1); busy_since = core->millis(); }
        }
    }
    close_images();
    if (cache_mem) cache_free();
    worker_done = 1;
}

static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static int command(uint8_t cmd, const uint8_t *p, uint16_t n)
{
    uint8_t ok = 0;
    core->mutex_lock(lock);
    alive_ms = core->millis();                       /* любая команда — плагин жив */
    core->mutex_unlock(lock);
    if (cmd == 0x70) {
        const int idle = state == 0 || state == 3 || state == 255;
        if (idle && n <= 16 && (n == 0 || p[n - 1] == 0)) {
            if (n > 1) memcpy(core_name, p, n);
            error_text[0] = 0;
            exit_req = 0;
            ok = 1;
            state = 1;
        }
        core->reply(0xF0, &ok, 1);
        if (ok) core->signal_give(wake);
    } else if (cmd == 0x71) {
        /* [Kempston #1F, кнопки мыши, X, Y, байты PS/2…] — джойстик не подключён */
        if (n >= 4) {
            core->mutex_lock(lock);
            if (!mouse_base) {
                mouse_x += (int8_t)(uint8_t)(p[2] - mouse_last_x);
                mouse_y += (int8_t)(uint8_t)(p[3] - mouse_last_y);
            }
            mouse_base = 0; mouse_last_x = p[2]; mouse_last_y = p[3];
            mouse_buttons = (uint8_t)(~p[1] & 7);
            for (unsigned i = 4; i < n; i++) {
                if ((uint8_t)(ps2_head + 1) == ps2_tail) break;          /* очередь полна: остаток теряется */
                ps2_ring[ps2_head++] = p[i];
            }
            core->mutex_unlock(lock);
            ok = 1;
        }
        core->reply(0xF1, &ok, 1);
        if (ok) core->signal_give(wake);
    } else if (cmd == 0x72) {
        uint8_t st[5 + sizeof error_text + 1];
        st[0] = (uint8_t)state;
        wr32(st + 1, core_version);
        const size_t len = strlen(error_text);
        memcpy(st + 5, error_text, len + 1);
        core->reply(0xF2, st, (uint16_t)(5 + len + 1));
    } else if (cmd == 0x73) {
        exit_req = 1;
        if (state == 0 || state == 3 || state == 255) state = 3;
        ok = 1;
        core->reply(0xF3, &ok, 1);
        core->signal_give(wake);
    } else {
        return ZM_ERROR;
    }
    return ZM_OK;
}

static int start(const zm_core_t *c)
{
    core = c;
    if (c->abi_major != 1 || c->abi_minor < 9 ||
        c->size < offsetof(zm_core_t, sd_close) + sizeof c->sd_close || !c->core_load || !c->sd_open)
        return ZM_ERROR;
    lock = c->mutex_create();
    wake = c->signal_create();
    if (!lock || !wake) return ZM_NO_MEMORY;
    state = 0;
    exit_req = 0;
    error_text[0] = 0;
    running = 1;
    worker_done = 0;
    /* Ядро 0, приоритет 2 (как рабочая задача Amiga): ответы плагину Evo идут в задаче прошивки на ядре 1,
     * приоритет 1; задача, которая подолгу не спит, рядом с ней оставила бы Evo без ответов. */
    const int r = c->task_start(worker, NULL, 8192, 2, 0);
    if (r != ZM_OK) { worker_done = 1; running = 0; return r; }
    /* Звук — на том же ядре, но выше: кусок в 5 мс он считает быстро, а опоздавший кусок слышно. Нет памяти на
     * задачу — ПК работает без звука. */
    audio_done = 0;
    if (c->task_start(audio_task, NULL, 6144, 4, 0) != ZM_OK) { audio_done = 1; c->log("i386: no memory for the sound task"); }
    c->log("i386: I386.ELF " APP_VERSION " ready");
    return ZM_OK;
}

static void stop(void)
{
    running = 0;
    if (wake) core->signal_give(wake);
    for (unsigned i = 0; i < 2000 && (!worker_done || !audio_done || !net_finished()); i++) core->delay(10);
}

int main(int argc, char **argv)
{
    static const zm_app_t app = {sizeof(zm_app_t), ZM_APP_ABI_MAJOR, ZM_APP_ABI_MINOR, "i386", APP_VERSION,
                                 0x70, 0x73, start, stop, command, NULL, NULL, NULL};
    if (argc != 3) return 0;
    *(const zm_app_t **)argv[2] = &app;
    return ZM_APP_ABI_MAJOR;
}
