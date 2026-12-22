/* SPDX-License-Identifier: GPL-3.0-or-later
 * Меню C64 (C64.ELF 0.2, 14.11.2026) — окно nes_osd ядра поверх картинки C64 (56 × 30 знаков; знак — {цвет[1:0],
 * ASCII − 0x20}; подложки, разделители, полоса хода и значки — как у меню NES 0.10+ и MD). Вывод текста, список
 * папки, карта Evo (запросы плагину в ответе на ВВОД) — из меню MD.ELF (game_menu.h).
 *
 * Открывает его F11 (как у Amiga: у C64 свои F1–F8, игры их ждут). Пока меню открыто, клавиатура и Kempston
 * идут меню, а не C64. Машина при этом работает: в ядре нет кадрового буфера (кольцо на 64 строки), стоящий
 * VIC оставил бы на экране мусор — так же у C64Nano.
 *
 * Вкладки (Tab и ←/→ — на всех вкладках):
 *   TANG SD, EVO SD — папки и программы .prg .t64 .d64 (карта Evo — плагин VDAC4 Cores 0.23+: ядру с личностью
 *     07 он отдаёт все файлы, программы отбирает menu_fetch). Enter на .prg — загрузка и запуск (c64_files.h); на .d64 и .t64 с
 *     несколькими файлами — образ открывается папкой, его программы — строками; Backspace — назад.
 *   SETTINGS — пропорции 4:3 / 16:9, размер AUTO / 100 / 95 / 90 % (сразу в ядро), видео PAL / NTSC и модель SID
 *     (с перезапуском C64), порт джойстика (Kempston и клавиатурный), сброс C64. Менять — только Enter (стрелки —
 *     вкладки, 22.11.2026). В c64.cfg — при выходе из ядра.
 *   JOYSTICK — клавиатура как джойстик (C64.ELF 0.8, как вкладка JOY у AMIGA.ELF): строка 0 — вкл/выкл (Enter),
 *     строки UP DOWN LEFT RIGHT FIRE — Enter ждёт новую клавишу (значение мигает; Esc/F11 — отмена, занятая клавиша
 *     меняется местами), Del — клавиши по умолчанию (стрелки и левый Ctrl).
 * Разметка: 0 — шапка с вкладками; 1 — путь и страница; 3…23 — список; 25 — строка состояния (итог папки,
 * ошибка или ход загрузки с полосой); 27…29 — подсказки.
 */
enum { C_WHITE = 0, C_YELLOW = 1, C_CYAN = 2, C_GRAY = 3 };

#define R_OSD_CTRL  0xC0u         /* W {подсветка[13:8], показ[0]} */
#define R_OSD_BAND  0xD0u         /* строки на подложке [29:0] */
#define R_OSD_RULE  0xD4u         /* строки с разделителем [29:0] */
#define R_OSD_BAR   0xD8u         /* полоса хода (nes_osd.sv) */
#define R_OSD_C64   0xDCu         /* строки шрифтом C64 [29:0] — ядро 0.3+: байт {жёлтый[7], экранный код [6:0]} */
#define W_OSD       0x3000u       /* строка r — слова r·16…r·16+15 */
#define OSD_COLS    56
#define OSD_ROWS    30
#define ROW_TITLE   0
#define ROW_PATH    1
#define MENU_TOP    3
#define MENU_LINES  21
#define ROW_STATUS  25
#define ROW_HELP    27
#define MENU_MAX_ITEMS 2000u
#define BAR_COL     34
#define BAR_COLS    16
#define G_ELLIPSIS  '"'
#define G_MARK      '*'
#define G_FOLDER    '\\'
#define HID_ENTER   40
#define HID_ESC     41
#define HID_BKSP    42
#define HID_TAB     43
#define HID_F11     68
#define HID_HOME    74
#define HID_PGUP    75
#define HID_END     77
#define HID_PGDN    78
#define HID_RIGHT   79
#define HID_LEFT    80
#define HID_DOWN    81
#define HID_UP      82
#define HID_DEL     76
#define HID_F12     69
#define CARD_SET    2
#define CARD_KEYS   3
#define CARD_COUNT  4

static uint8_t osd_shadow[OSD_ROWS][64];
static uint32_t osd_band_rows, osd_rule_rows, osd_bar, osd_c64_rows;
static volatile int menu_open;
static int menu_card;                             /* 0 — Tang, 1 — Evo, 2 — настройки, 3 — клавиатурный джойстик */
static char menu_path[2][512] = {"/", "/"};
static char menu_status[OSD_COLS + 1];
static int menu_status_color;
static int menu_progress = -1;
static unsigned set_cursor;                       /* строка вкладки SETTINGS */
static unsigned keys_cursor;                      /* строка вкладки JOYSTICK (номер действия JA_*) */
static int keys_picking;                          /* ждём новую клавишу для строки keys_cursor */
#define KEYS_BLINK_MS 250u
static uint32_t keys_blink_at;
static int keys_blink_on;

static void osd_clear(void)
{
    memset(osd_shadow, 0, sizeof osd_shadow);
    osd_band_rows = osd_rule_rows = osd_bar = osd_c64_rows = 0;
}

/* Шрифт C64 в меню — с ядра 0.3 (LINK 37); у 0.2 имена — ASCII с заменами, как прежде. */
static int osd_c64_font(void) { return (core_version & 0xFFFFu) >= 3u; }

/* Строка программы образа шрифтом C64: имя PETSCII — как в каталоге на экране C64 (у «картинок» каталогов —
   графика), отметка курсора — жёлтая «>», размер справа. Пустые ячейки — пробел C64 (код 20; 0 — это «@»). */
static void osd_c64_row(unsigned row, const uint8_t *pet, unsigned n, int cursor, const char *size)
{
    if (row >= OSD_ROWS) return;
    memset(osd_shadow[row], 0x20, sizeof osd_shadow[row]);
    osd_c64_rows |= 1u << row;
    if (cursor) osd_shadow[row][1] = 0x3E | 0x80;
    for (unsigned i = 0; i < n && 5 + i < OSD_COLS - 1; i++) osd_shadow[row][5 + i] = pet_screen(pet[i]);
    const unsigned k = (unsigned)strlen(size);
    for (unsigned i = 0; i < k && k < OSD_COLS - 6; i++) {
        unsigned c = (unsigned char)size[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        osd_shadow[row][OSD_COLS - 1 - k + i] = pet_screen((uint8_t)c);
    }
}

static void osd_glyph(unsigned row, unsigned col, char ch, int color)
{
    if (row < OSD_ROWS && col < OSD_COLS) osd_shadow[row][col] = (uint8_t)(color << 6 | ((unsigned)ch - 0x20));
}

/* Текст в строку окна с колонки col, не дальше width знаков; длиннее — последний знак — многоточие.
   Строчные — заглавными; знаков, которых нет в шрифте, — замена. Вернёт число знаков. */
static unsigned osd_put(unsigned row, unsigned col, const char *text, int color, unsigned width)
{
    if (row >= OSD_ROWS || col >= OSD_COLS) return 0;
    if (col + width > OSD_COLS) width = OSD_COLS - col;
    unsigned n = 0;
    const uint8_t *p = (const uint8_t *)text;
    while (*p && n < width) {
        unsigned ch = *p++;
        if (ch >= 0x80) {
            while ((*p & 0xc0) == 0x80) ++p;
            ch = '?';
        }
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        else if (ch == '`') ch = '\'';
        else if (ch == '{') ch = '(';
        else if (ch == '}') ch = ')';
        else if (ch == '|') ch = '!';
        else if (ch == '~') ch = '-';
        else if (ch == '"' || ch == '*' || ch == '\\') ch = '\'';   /* их места — значки шрифта */
        else if (ch < 0x20 || ch > 0x5f) ch = '?';
        if (n + 1 == width && *p) ch = G_ELLIPSIS;
        osd_shadow[row][col + n++] = (uint8_t)(color << 6 | (ch - 0x20));
    }
    return n;
}

/* Строка подсказки: '~' переключает цвет — клавиша голубым, действие серым */
static void osd_help(unsigned row, const char *text)
{
    char part[OSD_COLS + 1];
    unsigned col = 1, k = 0;
    int key = 0;
    for (const char *p = text;; p++) {
        if (*p == '~' || !*p) {
            part[k] = 0;
            if (col < OSD_COLS - 1) col += osd_put(row, col, part, key ? C_CYAN : C_GRAY, OSD_COLS - 1 - col);
            k = 0;
            if (!*p) break;
            key = !key;
        } else if (k + 1 < sizeof part) part[k++] = *p;
    }
}

static void osd_put_right(unsigned row, const char *text, int color)
{
    const unsigned n = (unsigned)strlen(text);
    osd_put(row, OSD_COLS - 1 - (n < OSD_COLS - 2 ? n : OSD_COLS - 2), text, color, OSD_COLS - 2);
}

static int osd_row_write(unsigned row)
{
    uint32_t words[16];
    for (unsigned w = 0; w < 16; w++) {
        const uint8_t *b = osd_shadow[row] + 4 * w;
        words[w] = b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    }
    return core->link_write(W_OSD + row * 64u, words, 16) == ZM_OK;
}

static int osd_flush(void)
{
    for (unsigned r = 0; r < OSD_ROWS; r++)
        if (!osd_row_write(r)) return 0;
    link_wr(R_OSD_BAND, osd_band_rows);
    link_wr(R_OSD_RULE, osd_rule_rows);
    link_wr(R_OSD_BAR, osd_bar);
    if (osd_c64_font()) link_wr(R_OSD_C64, osd_c64_rows);
    return 1;
}

static void menu_set_status(const char *text, int color)
{
    strncpy(menu_status, text, OSD_COLS);
    menu_status[OSD_COLS] = 0;
    menu_status_color = color;
    menu_progress = -1;
}

/* ---- карта Evo: запросы плагину WC VDAC4 Cores ----
 * Запрос уходит в ответе на очередной ВВОД (0x71 -> 0xF1 [ok][операция]…), плагин отвечает командами 0x6E
 * (каталог) / 0x6F (отказ), файл — прежними 0x77…0x79. Имена и путь — байты WC (CP866) как есть; файл ESP
 * просит по номеру записи в каталоге, не по имени.
 *   1 LIST [пропуск LE16][до EVO_BATCH][путь, 0] -> 0x6E [итог][ещё][число][флаги, имя, 0]…
 *   2 READ [номер LE16][путь, 0] -> 0x77…0x79 или 0x6F [код]
 * Записи дисковода (0.10, c64_save.h) — в сам образ: в «игру» плагина (файл последнего удачного READ), плагин 0.24+:
 *   9 SS_GAME [длина LE32, кратна 512] — плагин открывает временный <игра>.sts;
 *   4 SS_PUT [смещение LE32][128][данные][CRC16] — по порядку; плагин пишет целыми секторами и читает обратно;
 *   5 SS_COMMIT [размер образа LE32] — .sts урезается до размера образа и заменяет игру (прежняя цела до замены).
 * Только изменённое (0.11, плагин 0.25+): 10 SS_EDIT [размер образа LE32] — плагин открывает саму игру, SS_PUT пишут
 *   прямо в неё целыми секторами по 512, с любого сектора; SS_COMMIT закрывает. Каталог карты при этом не меняется.
 *   Итог — 0x6F [код]: 0 — исполнено. Плагин старше 0.24 на SS_GAME молчит.
 * Временный файл и замена меняют каталог: запись образа встаёт на место временной, номера записей за ними у плагина
 * сдвигаются. Поэтому после каждой записи (evo_moves) меню ищет файл по имени, а не по номеру из своего списка. */
#define EVO_LIST      1
#define EVO_READ      2
#define EVO_SS_PUT    4
#define EVO_SS_COMMIT 5
#define EVO_SS_GAME   9
#define EVO_SS_EDIT   10
#define SS_CHUNK      128u          /* байтов в SS_PUT: кадр ESP -> Z80 не длиннее 256 */
#define EVO_BATCH   8
#define EVO_WAIT_MS 3000u
static uint8_t evo_req[1 + 3 + 512];
static uint16_t evo_req_n;
static volatile int evo_req_pending, evo_done, evo_status, evo_more, evo_code;   /* evo_code — 0x6F как есть */
static volatile unsigned evo_got;
static zm_sd_entry_t *evo_out;
static unsigned evo_cap;
static void (*evo_wait_tick)(void);
/* «Игра» плагина — файл последнего удачного READ: его плагин и переписывает (SS_GAME). Папка и имя — однозначно: номер
   записи после записи образа меняется, а имя — нет. */
static char evo_game_dir[512], evo_game_file[256];
static int evo_game_known;
static uint32_t evo_moves;          /* записей образа на карту Evo: номера записей у плагина могли сдвинуться */
static void evo_game_set(const char *dir, const char *file)
{
    snprintf(evo_game_dir, sizeof evo_game_dir, "%s", dir);
    snprintf(evo_game_file, sizeof evo_game_file, "%s", file);
    evo_game_known = 1;
}
/* Потоковая запись SS_PUT (0.9): следующий пакет встаёт в очередь прямо по ответу 0x6F на прошлый. Плагин после PUT
   шлёт следующий ВВОД сразу, без кадра, — запрос должен уже ждать, иначе каждый пакет стоит кадра (20 мс), а образ
   D64 — 1368 пакетов (27 с вместо нескольких). */
static const uint8_t *evo_ss_buf;
static uint32_t evo_ss_size;                 /* байтов в потоке */
static volatile uint32_t evo_ss_at;          /* передано байтов потока */
static const uint16_t *evo_ss_list;          /* правка на месте: номера секторов по порядку передачи; NULL — образ целиком */
static void evo_ss_build(void)               /* под lock: пакет evo_ss_at — в очередь */
{
    uint8_t *r = evo_req;
    /* место пакета в образе: сектор берётся из списка, внутри сектора — подряд */
    const uint32_t pos = evo_ss_list ? evo_ss_list[evo_ss_at / 512u] * 512u + evo_ss_at % 512u : evo_ss_at;
    r[0] = EVO_SS_PUT;
    wr32(r + 1, pos);
    r[5] = SS_CHUNK;
    memcpy(r + 6, evo_ss_buf + pos, SS_CHUNK);
    const uint16_t crc = rom_crc16(r + 1, 5 + SS_CHUNK);
    r[6 + SS_CHUNK] = (uint8_t)crc;
    r[7 + SS_CHUNK] = (uint8_t)(crc >> 8);
    evo_req_n = 8 + SS_CHUNK;
    evo_req_pending = 1;
}

/* Ответ на ВВОД: запрос карты Evo, если ждёт (команда — задача обмена) */
static void evo_reply_input(uint8_t ok)
{
    uint8_t reply[1 + sizeof evo_req];
    uint16_t n = 1;
    reply[0] = ok;
    core->mutex_lock(lock);
    if (ok && evo_req_pending) {
        memcpy(reply + 1, evo_req, evo_req_n);
        n = (uint16_t)(1 + evo_req_n);
        evo_req_pending = 0;
    }
    core->mutex_unlock(lock);
    core->reply(0xF1, reply, n);
}

/* 0x6E / 0x6F от плагина (задача обмена) */
static int evo_command(uint8_t cmd, const uint8_t *p, uint16_t n)
{
    const uint8_t ok = 1;
    core->mutex_lock(lock);
    alive_ms = core->millis();
    if (cmd == 0x6E && n >= 3) {
        evo_status = p[0];
        evo_more = p[1];
        unsigned at = 3, got = 0;
        for (unsigned i = 0; i < p[2] && got < evo_cap && at < n; i++) {
            zm_sd_entry_t *e = &evo_out[got];
            memset(e, 0, sizeof *e);
            e->flags = p[at++] & 1;
            unsigned k = 0;
            while (at < n && p[at] && k + 1 < sizeof e->name) e->name[k++] = (char)p[at++];
            while (at < n && p[at]) at++;
            at++;
            got++;
        }
        evo_got = got;
        evo_done = 1;
    } else if (cmd == 0x6F && n >= 1) {
        evo_code = p[0];
        if (evo_ss_buf && !p[0] && evo_ss_at + SS_CHUNK < evo_ss_size) {
            evo_ss_at += SS_CHUNK;                    /* поток SS_PUT: следующий пакет — к этому же ВВОДУ */
            evo_ss_build();
        } else {
            evo_status = p[0] ? p[0] : 255;
            evo_done = 1;
        }
    }
    core->mutex_unlock(lock);
    core->reply(cmd | 0x80, &ok, 1);
    core->signal_give(wake);
    return ZM_OK;
}

/* Запрос плагину и ожидание итога: 1 — пришёл; 0 — плагин молчит */
static int evo_request(const uint8_t *req, uint16_t n, uint32_t wait_ms)
{
    core->mutex_lock(lock);
    memcpy(evo_req, req, n);
    evo_req_n = n;
    evo_done = 0;
    evo_got = 0;
    evo_status = 0;
    evo_code = 255;
    evo_req_pending = 1;
    core->mutex_unlock(lock);
    uint32_t start = core->millis(), seen = 0;
    while (running && !evo_done) {
        if (evo_rom_wait && rom_received != seen) { seen = (uint32_t)rom_received; start = core->millis(); }
        if (evo_rom_wait && rom_ready) return 1;
        if (core->millis() - start > wait_ms) break;
        if (evo_wait_tick) evo_wait_tick();     /* полоса хода меню или (фоновая запись диска) ввод в C64 */
        core->delay(5);
    }
    core->mutex_lock(lock);
    evo_req_pending = 0;
    core->mutex_unlock(lock);
    return evo_done;
}

static size_t evo_put_path(uint8_t *at, const char *path)
{
    const size_t n = strlen(path) + 1;
    memcpy(at, path, n);
    return n;
}

/* одна порция каталога папки dir у плагина: 1 — пришла */
static int evo_list_at(const char *dir, uint32_t skip, zm_sd_entry_t *out, unsigned want, unsigned *got, int *more)
{
    uint8_t req[sizeof evo_req];
    req[0] = EVO_LIST;
    req[1] = (uint8_t)skip;
    req[2] = (uint8_t)(skip >> 8);
    req[3] = (uint8_t)want;
    const size_t n = 4 + evo_put_path(req + 4, dir);
    evo_out = out;
    evo_cap = want;
    if (!evo_request(req, (uint16_t)n, EVO_WAIT_MS) || evo_status) return 0;
    *got = evo_got;
    *more = evo_more;
    return 1;
}

/* Номер записи файла name (не папки) в папке dir у плагина: сначала прежний номер hint, затем по порядку.
   1 — найден (*index); 0 — такого файла нет; -1 — плагин молчит. */
static int evo_find(const char *dir, const char *name, uint32_t hint, uint16_t *index)
{
    static zm_sd_entry_t list[EVO_BATCH];
    unsigned got = 0;
    int more = 0;
    if (evo_list_at(dir, hint, list, 1, &got, &more) && got == 1 && !(list[0].flags & 1) && !strcmp(list[0].name, name)) {
        *index = (uint16_t)hint;
        return 1;
    }
    for (uint32_t skip = 0;;) {
        if (!evo_list_at(dir, skip, list, EVO_BATCH, &got, &more)) return -1;
        for (unsigned i = 0; i < got; i++)
            if (!(list[i].flags & 1) && !strcmp(list[i].name, name)) {
                if (skip + i > 0xFFFF) return 0;
                *index = (uint16_t)(skip + i);
                return 1;
            }
        if (!more || !got) return 0;
        skip += got;
    }
}

/* ---- список папки: «..» (не в корне), затем папки и программы; в образе — его программы ---- */
#define MI_DIR    1u
#define MI_PARENT 2u
#define MI_SIZE   4u
#define MI_IMG    8u              /* программа в открытом образе: index — её номер в img_list */
#define MI_INSERT 16u             /* строка образа D64 «вставить в дисковод без сброса» — смена диска в игре */
typedef struct {
    char name[256];
    uint32_t size;
    uint16_t index;
    uint8_t flags;
} menu_item_t;
static menu_item_t *menu_items;
static unsigned menu_item_n, menu_item_cap, menu_cursor, menu_progs, menu_dirs;
static int menu_truncated;
static int menu_img;                              /* открыт образ (D64, T64): программы — из img_list */
static char menu_img_name[256];
static int menu_img_card;                         /* откуда образ: 0 — Tang (menu_img_path — файл), 1 — Evo (папка) */
static char menu_img_path[512];
static uint16_t menu_img_index;                   /* Evo: номер записи у плагина */

static int menu_fetch(uint32_t skip, zm_sd_entry_t *out, unsigned want, unsigned *count, int *more)
{
    *count = 0;
    *more = 0;
    if (menu_card == 0) {
        /* все файлы (суффикс ""), из них — папки и программы C64; skip у прошивки — по всем записям папки */
        static uint32_t raw_next;
        static zm_sd_entry_t raw[16];
        if (skip == 0) raw_next = 0;
        uint32_t got = 0;
        while (got < want) {
            uint32_t n = 0;
            int m = 0;
            const unsigned ask = want - got > 16 ? 16 : want - got;
            const int r = core->sd_list(menu_path[0], "", raw_next, raw, ask, &n, &m, &running);
            if (r != ZM_OK) {
                menu_set_status(r == ZM_BUSY ? "TANG SD IS BUSY, TRY AGAIN" :
                                r == ZM_NOT_FOUND ? "FOLDER NOT FOUND" : "CANNOT READ TANG SD", C_YELLOW);
                return 0;
            }
            raw_next += n;
            for (uint32_t i = 0; i < n; i++)
                if ((raw[i].flags & 1) || c64_ext(raw[i].name) != F_NONE) out[got++] = raw[i];
            *more = m;
            if (!m || !n) break;
        }
        *count = got;
        return 1;
    }
    /* Карта Evo: плагин 0.23 отдаёт ядру C64 все файлы папки (его страница кода полна — проверка расширений там не
       поместилась), программы отбираются здесь. Номер записи для READ — номер у плагина, он кладётся в size:
       размеров плагин не шлёт. Просится не больше, чем осталось места, — лишнее не теряется. */
    static uint32_t evo_next;
    static zm_sd_entry_t raw[EVO_BATCH];
    if (skip == 0) evo_next = 0;
    uint32_t got = 0;
    while (got < want) {
        uint8_t req[sizeof evo_req];
        const unsigned ask = want - got > EVO_BATCH ? EVO_BATCH : want - got;
        req[0] = EVO_LIST;
        req[1] = (uint8_t)evo_next;
        req[2] = (uint8_t)(evo_next >> 8);
        req[3] = (uint8_t)ask;
        const size_t n = 4 + evo_put_path(req + 4, menu_path[1]);
        evo_out = raw;
        evo_cap = ask;
        if (!evo_request(req, (uint16_t)n, EVO_WAIT_MS)) {
            menu_set_status("EVO SD: NO ANSWER (UPDATE WC/VDAC4COR.WMF)", C_YELLOW);
            return 0;
        }
        if (evo_status) { menu_set_status("FOLDER NOT FOUND ON EVO SD", C_YELLOW); return 0; }
        for (unsigned i = 0; i < evo_got; i++)
            if ((raw[i].flags & 1) || c64_ext(raw[i].name) != F_NONE) {
                out[got] = raw[i];
                out[got].size = evo_next + i;
                got++;
            }
        evo_next += evo_got;
        *more = evo_more;
        if (!evo_more || !evo_got) break;
    }
    *count = got;
    return 1;
}

static int menu_reserve(unsigned want)
{
    if (want <= menu_item_cap) return 1;
    unsigned cap = menu_item_cap ? menu_item_cap * 2 : 64;
    while (cap < want) cap *= 2;
    if (cap > MENU_MAX_ITEMS + 1) cap = MENU_MAX_ITEMS + 1;
    if (cap < want) return 0;
    menu_item_t *v = core->alloc(cap * sizeof *v, ZM_MEM_PSRAM);
    if (!v) return 0;
    if (menu_items) {
        memcpy(v, menu_items, menu_item_n * sizeof *v);
        core->free(menu_items);
    }
    menu_items = v;
    menu_item_cap = cap;
    return 1;
}

static void menu_items_free(void)
{
    if (menu_items) core->free(menu_items);
    menu_items = NULL;
    menu_item_n = menu_item_cap = menu_cursor = menu_progs = menu_dirs = 0;
}

static unsigned menu_fold(unsigned char c) { return c >= 'a' && c <= 'z' ? c - 32u : c; }

static int menu_item_less(const menu_item_t *a, const menu_item_t *b)
{
    if ((a->flags & MI_DIR) != (b->flags & MI_DIR)) return (a->flags & MI_DIR) != 0;
    const unsigned char *x = (const unsigned char *)a->name, *y = (const unsigned char *)b->name;
    for (;; x++, y++) {
        const unsigned p = menu_fold(*x), q = menu_fold(*y);
        if (p != q) return p < q;
        if (!p) return a->index < b->index;
    }
}

static void menu_sort(menu_item_t *v, unsigned n)
{
    static const unsigned gaps[] = {701, 301, 132, 57, 23, 10, 4, 1};
    static menu_item_t t;
    for (unsigned g = 0; g < sizeof gaps / sizeof gaps[0]; g++) {
        const unsigned gap = gaps[g];
        for (unsigned i = gap; i < n; i++) {
            t = v[i];
            unsigned j = i;
            while (j >= gap && menu_item_less(&t, &v[j - gap])) { v[j] = v[j - gap]; j -= gap; }
            v[j] = t;
        }
    }
}

static int menu_root(void) { return !strcmp(menu_path[menu_card], "/"); }
static void menu_draw_status_row(void);

static uint32_t menu_list_moves;    /* evo_moves, когда читался список папки карты Evo */

/* Папка целиком, сортировка; 1 — прочитана */
static int menu_read_dir(void)
{
    static zm_sd_entry_t batch[16];
    if (menu_card == 1) menu_list_moves = evo_moves;
    menu_item_n = menu_cursor = menu_progs = menu_dirs = 0;
    menu_truncated = 0;
    if (!menu_root() && menu_reserve(1)) {
        memset(&menu_items[0], 0, sizeof menu_items[0]);
        strcpy(menu_items[0].name, "..");
        menu_items[0].flags = MI_DIR | MI_PARENT;
        menu_item_n = 1;
    }
    if (menu_card == 0 && !sd_available()) {
        menu_set_status("THE ESP FIRMWARE HAS NO TANG SD ACCESS", C_YELLOW);
        return 0;
    }
    const unsigned first = menu_item_n;
    uint32_t skip = 0, shown = core->millis();
    int ok = 1;
    for (;;) {
        unsigned count = 0;
        int more = 0;
        if (!menu_fetch(skip, batch, menu_card ? EVO_BATCH : 16, &count, &more)) { ok = 0; break; }
        for (unsigned i = 0; i < count; i++) {
            if (menu_item_n - first >= MENU_MAX_ITEMS || !menu_reserve(menu_item_n + 1)) { menu_truncated = 1; break; }
            menu_item_t *it = &menu_items[menu_item_n++];
            memcpy(it->name, batch[i].name, sizeof it->name);
            it->name[sizeof it->name - 1] = 0;
            it->size = menu_card == 0 ? batch[i].size : 0;
            it->index = (uint16_t)(menu_card == 0 ? skip + i : batch[i].size);   /* Evo: номер записи у плагина */
            it->flags = (uint8_t)((batch[i].flags & 1 ? MI_DIR : 0) | (menu_card == 0 ? MI_SIZE : 0));
            if (it->flags & MI_DIR) menu_dirs++; else menu_progs++;
        }
        skip += count;
        if (menu_truncated || !more || !count) break;
        if (core->millis() - shown > 150) {
            char text[OSD_COLS + 1];
            snprintf(text, sizeof text, "READING FOLDER... %u", menu_progs + menu_dirs);
            menu_set_status(text, C_WHITE);
            menu_draw_status_row();
            shown = core->millis();
        }
    }
    menu_sort(menu_items + first, menu_item_n - first);
    if (ok) menu_status[0] = 0;
    return ok;
}

/* программы открытого образа — строками (порядок каталога); у D64 перед ними — «вставить в дисковод» */
static void menu_img_items(void)
{
    menu_item_n = menu_cursor = menu_progs = menu_dirs = 0;
    menu_truncated = 0;
    if (!menu_reserve(img_n + 2)) return;
    memset(&menu_items[0], 0, sizeof menu_items[0]);
    strcpy(menu_items[0].name, "..");
    menu_items[0].flags = MI_DIR | MI_PARENT;
    menu_item_n = 1;
    if (c64_kind(rom_data, rom_size) == F_D64) {
        menu_item_t *it = &menu_items[menu_item_n++];
        memset(it, 0, sizeof *it);
        strcpy(it->name, "INSERT IN DRIVE 8 WITHOUT RESET (DISK SWAP)");
        it->flags = MI_INSERT;
    }
    const unsigned first = menu_item_n;
    for (unsigned i = 0; i < img_n; i++) {
        menu_item_t *it = &menu_items[menu_item_n++];
        memset(it, 0, sizeof *it);
        strcpy(it->name, img_list[i].name);
        it->size = img_list[i].size;
        it->index = (uint16_t)i;
        it->flags = MI_IMG | (it->size ? MI_SIZE : 0);
        menu_progs++;
    }
    menu_cursor = menu_item_n > first ? first : 0;      /* на первой программе */
}

static void menu_select(const char *name)
{
    menu_cursor = menu_item_n > 1 && (menu_items[0].flags & MI_PARENT) ? 1 : 0;
    if (!name) return;
    for (unsigned i = 0; i < menu_item_n; i++)
        if (!strcmp(menu_items[i].name, name)) { menu_cursor = i; return; }
}

/* ---- отрисовка ---- */
static void menu_size_human(uint32_t size, char *out, size_t cap)
{
    if (size < 1024) snprintf(out, cap, "%uB", (unsigned)size);
    else if (size < 1024u * 1024u) snprintf(out, cap, "%uK", (unsigned)((size + 1023) / 1024));
    else snprintf(out, cap, "%u.%uM", (unsigned)(size >> 20), (unsigned)((size & 0xFFFFF) * 10 >> 20));
}

static void menu_put_status(void)
{
    const unsigned r = ROW_STATUS;
    memset(osd_shadow[r], 0, sizeof osd_shadow[r]);
    osd_bar = 0;
    if (menu_progress >= 0) {
        osd_put(r, 1, menu_status, menu_status_color, BAR_COL - 2);
        char pct[16];
        snprintf(pct, sizeof pct, "%d%%", menu_progress);
        osd_put_right(r, pct, C_WHITE);
        const unsigned inner = BAR_COLS * 16 - 6 - 8;
        const unsigned fill = inner * (unsigned)menu_progress / 100u;
        osd_bar = 1u << 31 | (uint32_t)r << 26 | (uint32_t)BAR_COL << 20 | (uint32_t)BAR_COLS << 14 | fill;
    } else if (menu_status[0]) {
        osd_put(r, 1, menu_status, menu_status_color, OSD_COLS - 2);
    } else if (menu_card == CARD_SET) {
        osd_put(r, 1, "SETTINGS ARE SAVED TO /CORES/C64.CFG ON EXIT", C_GRAY, OSD_COLS - 2);
    } else if (menu_card == CARD_KEYS) {
        char text[OSD_COLS + 1];
        snprintf(text, sizeof text, "KEYS GO TO JOYSTICK PORT %u (SETTINGS), SAVED ON EXIT", joy_port ? 1u : 2u);
        osd_put(r, 1, text, C_GRAY, OSD_COLS - 2);
    } else {
        char text[OSD_COLS + 1];
        if (menu_img) snprintf(text, sizeof text, "%u PROGRAM%s IN THE IMAGE", menu_progs, menu_progs == 1 ? "" : "S");
        else if (!menu_progs && !menu_dirs) snprintf(text, sizeof text, "NO C64 PROGRAMS (PRG T64 D64) IN THIS FOLDER");
        else snprintf(text, sizeof text, "%u PROGRAM%s  %u FOLDER%s%s", menu_progs, menu_progs == 1 ? "" : "S",
                      menu_dirs, menu_dirs == 1 ? "" : "S", menu_truncated ? "  (FIRST 2000 SHOWN)" : "");
        osd_put(r, 1, text, C_GRAY, OSD_COLS - 2);
    }
}

static void menu_draw_status_row(void)
{
    if (!menu_open) return;
    menu_put_status();
    osd_row_write(ROW_STATUS);
    link_wr(R_OSD_BAR, osd_bar);
}

/* --- вкладка SETTINGS --- */
enum { MI_ASPECT, MI_SIZE_SET, MI_VIDEO, MI_SID, MI_JOY, MI_DRIVE, MI_RESET, MI_COUNT };
static const char *const set_names[MI_COUNT] = {
    "PICTURE ASPECT", "PICTURE SIZE", "VIDEO", "SID CHIP", "JOYSTICK PORT (KEMPSTON, KEYS)", "DRIVE 8 (ENTER EJECTS)",
    "RESET C64"};

static void c64_restart(void);           /* app.c: сброс машины и звука */

static void set_value(unsigned item, char *out, size_t cap)
{
    switch (item) {
    case MI_ASPECT: snprintf(out, cap, "%s", aspect_wide ? "16:9" : "4:3"); break;
    case MI_SIZE_SET:
        if (size_cfg) snprintf(out, cap, "%u%%", size_percent(size_cfg - 1));
        else snprintf(out, cap, "AUTO (%u%%)", size_percent(slot0_size));
        break;
    case MI_VIDEO: snprintf(out, cap, "%s", video_ntsc ? "NTSC 60 HZ" : "PAL 50 HZ"); break;
    case MI_SID: snprintf(out, cap, "%s", sid_8580 ? "8580" : "6581"); break;
    case MI_JOY: snprintf(out, cap, "PORT %u", joy_port ? 1u : 2u); break;
    case MI_DRIVE: snprintf(out, cap, "%.23s", drive_name[0] ? drive_name : "EMPTY"); break;
    default: snprintf(out, cap, "ENTER"); break;
    }
}

static void set_change(unsigned item, int dir)
{
    switch (item) {
    case MI_ASPECT:
        aspect_wide ^= 1u;
        if (!picture_apply()) menu_set_status("PICTURE ASPECT WAS NOT APPLIED", C_YELLOW);
        break;
    case MI_SIZE_SET:
        size_cfg = (size_cfg + (dir > 0 ? 1u : 3u)) & 3u;
        if (!picture_apply()) menu_set_status("PICTURE SIZE WAS NOT APPLIED", C_YELLOW);
        break;
    case MI_VIDEO:
        video_ntsc ^= 1u;
        c64_restart();
        menu_set_status(video_ntsc ? "NTSC: C64 RESTARTED, HDMI 720P60" : "PAL: C64 RESTARTED, HDMI 720P50", C_WHITE);
        break;
    case MI_SID:
        sid_8580 ^= 1u;
        c64_restart();
        menu_set_status(sid_8580 ? "SID 8580: C64 RESTARTED" : "SID 6581: C64 RESTARTED", C_WHITE);
        break;
    case MI_JOY: joy_port ^= 1u; break;
    case MI_DRIVE:
        if (dir > 0 && drive_name[0]) {
            if (drive_release()) { drive_eject(); menu_set_status("DRIVE 8 IS EMPTY", C_WHITE); }
            else { menu_set_status(error_text, C_YELLOW); error_text[0] = 0; }
        }
        break;
    case MI_RESET:
        if (dir > 0) { c64_restart(); menu_set_status("C64 RESTARTED", C_WHITE); }
        break;
    default: break;
    }
}

/* --- вкладка JOYSTICK: имена клавиш и назначение (как у AMIGA.ELF disk_menu.h) --- */
/* Отдельная функция: иначе компилятор сложит low[code-40] в литерал «адрес минус смещение» (check_elf_pointers). */
#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline, noclone))
#endif
static const char *name_at(const char *table, unsigned width, unsigned index) { return table + width * index; }
static void key_name(unsigned code, char *out, size_t cap)
{
    /* массивы знаков, не указателей: у загрузчика ELF .rodata отдельно, лишние перемещения модулю ни к чему */
    static const char low[][10] = {"ENTER", "ESC", "BKSP", "TAB", "SPACE", "-", "=", "[", "]", "BACKSLASH", "#", ";", "'",
                                   "BACKQUOTE", ",", ".", "/", "CAPS"};
    static const char nav[][10] = {"PRTSC", "SCROLL", "PAUSE", "INS", "HOME", "PGUP", "DEL", "END", "PGDN", "RIGHT", "LEFT",
                                   "DOWN", "UP", "NUM", "PAD /", "PAD *", "PAD -", "PAD +", "PAD ENTER"};
    static const char mod[][8] = {"L CTRL", "L SHIFT", "L ALT", "L WIN", "R CTRL", "R SHIFT", "R ALT", "R WIN"};
    if (code >= 4 && code <= 29) snprintf(out, cap, "%c", 'A' + code - 4);
    else if (code >= 30 && code <= 38) snprintf(out, cap, "%c", '1' + code - 30);
    else if (code == 39) snprintf(out, cap, "0");
    else if (code >= 40 && code <= 57) snprintf(out, cap, "%s", name_at(low[0], sizeof low[0], code - 40));
    else if (code >= 58 && code <= 69) snprintf(out, cap, "F%u", code - 57);
    else if (code >= 70 && code <= 88) snprintf(out, cap, "%s", name_at(nav[0], sizeof nav[0], code - 70));
    else if (code >= 89 && code <= 97) snprintf(out, cap, "PAD %u", code - 88);
    else if (code == 98) snprintf(out, cap, "PAD 0");
    else if (code == 99) snprintf(out, cap, "PAD .");
    else if (code >= 104 && code <= 111) snprintf(out, cap, "%s", name_at(mod[0], sizeof mod[0], code - 104));
    else snprintf(out, cap, "KEY %u", code);
}
/* строка line вкладки: имя действия, справа — клавиша или ON/OFF; назначаемая — жёлтая, значение мигает */
static void keys_row_put(unsigned line)
{
    const unsigned row = MENU_TOP + 2 * line;
    const int picking = keys_picking && line == keys_cursor;
    char key[24];
    if (line) key_name(ja_key[line], key, sizeof key);
    else snprintf(key, sizeof key, "%s", ja_on ? "ON" : "OFF");
    if (line == keys_cursor) osd_glyph(row, 1, G_MARK, C_YELLOW);
    osd_put(row, 3, ja_name[line], line == keys_cursor ? C_YELLOW : C_WHITE, 30);
    if (!picking || keys_blink_on) osd_put_right(row, key, picking ? C_YELLOW : line ? C_CYAN : ja_on ? C_YELLOW : C_GRAY);
}
/* новая клавиша для keys_cursor: занятая другим действием меняется с ним местами (одна клавиша — одно действие) */
static void keys_assign(unsigned code)
{
    char text[OSD_COLS + 1] = "";
    for (unsigned a = JA_UP; a < JA_COUNT; a++)
        if (ja_key[a] == code && a != keys_cursor) {
            ja_key[a] = ja_key[keys_cursor];
            snprintf(text, sizeof text, "SWAPPED WITH %s", ja_name[a]);
        }
    ja_key[keys_cursor] = (uint8_t)code;
    ja_release_all();
    if (text[0]) menu_set_status(text, C_WHITE);
    else menu_status[0] = 0;
}

static void menu_draw(void)
{
    osd_clear();
    osd_band_rows = 1u << ROW_TITLE | 1u << ROW_STATUS;
    osd_rule_rows = 1u << 2 | 1u << (MENU_TOP + MENU_LINES) | 1u << (ROW_STATUS + 1);
    static const unsigned tab_col[CARD_COUNT] = {17, 26, 34, 44};
    static const char tab_name[CARD_COUNT][9] = {"TANG SD", "EVO SD", "SETTINGS", "JOYSTICK"};
    osd_put(ROW_TITLE, 1, "C64", C_YELLOW, 4);
    osd_put(ROW_TITLE, 5, menu_card == CARD_SET ? "SETTINGS" : menu_card == CARD_KEYS ? "KEYS" : "PROGRAMS", C_WHITE, 10);
    for (unsigned t = 0; t < CARD_COUNT; t++)
        osd_put(ROW_TITLE, tab_col[t], tab_name[t], menu_card == (int)t ? C_YELLOW : C_GRAY, 8);
    osd_glyph(ROW_TITLE, tab_col[menu_card] - 1, G_MARK, C_YELLOW);
    if (menu_card == CARD_KEYS) {
        osd_put(ROW_PATH, 1, "KEYBOARD AS C64 JOYSTICK", C_GRAY, OSD_COLS - 2);
        for (unsigned i = 0; i < JA_COUNT; i++) keys_row_put(i);
        menu_put_status();
        if (keys_picking) {
            osd_help(ROW_HELP, "~PRESS THE KEY~ FOR THE LINE   ~ESC/F11~ CANCEL");
            osd_help(ROW_HELP + 1, "A KEY TAKEN BY ANOTHER LINE SWAPS WITH IT");
        } else {
            osd_help(ROW_HELP, keys_cursor ? "~UP/DOWN~ LINE  ~ENTER~ NEW KEY  ~DEL~ DEFAULT KEYS" :
                                             "~UP/DOWN~ LINE  ~ENTER~ ON/OFF  ~DEL~ DEFAULT KEYS");
            osd_help(ROW_HELP + 1, "~LEFT/RIGHT/TAB~ OTHER TABS  ~ESC/F11~ CLOSE");
        }
        osd_help(ROW_HELP + 2, "WHEN ON, THESE KEYS GO TO THE JOYSTICK, NOT TO C64");
        osd_flush();
        link_wr(R_OSD_CTRL, (MENU_TOP + 2 * keys_cursor) << 8 | 1u);
        return;
    }
    if (menu_card == CARD_SET) {
        osd_put(ROW_PATH, 1, "PICTURE, VIDEO, SOUND AND JOYSTICK", C_GRAY, OSD_COLS - 2);
        for (unsigned i = 0; i < MI_COUNT; i++) {
            const unsigned row = MENU_TOP + 2 * i;
            char value[24];
            if (i == set_cursor) osd_glyph(row, 1, G_MARK, C_YELLOW);
            osd_put(row, 3, set_names[i], i == set_cursor ? C_YELLOW : C_WHITE, 30);
            set_value(i, value, sizeof value);
            osd_put_right(row, value, i == MI_RESET ? C_GRAY : C_CYAN);
        }
        menu_put_status();
        osd_help(ROW_HELP, "~UP/DOWN~ LINE  ~ENTER~ CHANGE  ~LEFT/RIGHT/TAB~ OTHER TABS");
        osd_help(ROW_HELP + 1, "~ESC/F11~ CLOSE   IN C64  ~F11~ MENU  ~PGUP~ RESTORE  ~F12~ WC");
        osd_help(ROW_HELP + 2, "KEMPSTON = C64 JOYSTICK  ~ESC~ RUN/STOP  ~TAB~ C=");
        osd_flush();
        link_wr(R_OSD_CTRL, (MENU_TOP + 2 * set_cursor) << 8 | 1u);
        return;
    }
    /* путь (длинный — хвост; в образе — его имя) и страница */
    const unsigned pages = menu_item_n ? (menu_item_n + MENU_LINES - 1) / MENU_LINES : 1;
    const unsigned page = menu_cursor / MENU_LINES;
    char where[32], path[600];
    snprintf(where, sizeof where, "PAGE %u/%u", page + 1, pages);
    if (menu_img) snprintf(path, sizeof path, "%s%s%s", menu_path[menu_card], menu_root() ? "" : "/", menu_img_name);
    else snprintf(path, sizeof path, "%s", menu_path[menu_card]);
    const size_t n = strlen(path), room = OSD_COLS - 4 - strlen(where);
    if (n > room) {
        osd_glyph(ROW_PATH, 1, G_ELLIPSIS, C_GRAY);
        osd_put(ROW_PATH, 2, path + n - (room - 1), C_GRAY, (unsigned)room);
    } else osd_put(ROW_PATH, 1, path, C_GRAY, (unsigned)room);
    osd_put_right(ROW_PATH, where, C_GRAY);
    const unsigned first = page * MENU_LINES;
    for (unsigned i = 0; i < MENU_LINES && first + i < menu_item_n; i++) {
        const menu_item_t *it = &menu_items[first + i];
        const unsigned row = MENU_TOP + i;
        if (first + i == menu_cursor) osd_glyph(row, 1, G_MARK, C_YELLOW);
        if (it->flags & MI_DIR) {
            osd_glyph(row, 3, G_FOLDER, C_CYAN);
            osd_put(row, 5, it->name, C_CYAN, OSD_COLS - 6);
        } else if (it->flags & MI_INSERT) {
            osd_put(row, 5, it->name, C_YELLOW, OSD_COLS - 6);
        } else if ((it->flags & MI_IMG) && osd_c64_font() && it->index < img_n) {
            char size[12] = "";
            if (it->flags & MI_SIZE) menu_size_human(it->size, size, sizeof size);
            osd_c64_row(row, img_list[it->index].pet, img_list[it->index].pet_n, first + i == menu_cursor, size);
        } else {
            char size[12] = "";
            if (it->flags & MI_SIZE) menu_size_human(it->size, size, sizeof size);
            const int img = !(it->flags & MI_IMG) && (c64_ext(it->name) == F_D64 || c64_ext(it->name) == F_T64);
            osd_put(row, 5, it->name, img ? C_CYAN : C_WHITE, OSD_COLS - 6 - (size[0] ? 7 : 0));
            if (size[0]) osd_put_right(row, size, C_GRAY);
        }
    }
    menu_put_status();
    osd_help(ROW_HELP, "~ENTER~ RUN / OPEN  ~BKSP~ BACK  ~PGUP/PGDN~ PAGE  ~TAB~ NEXT TAB");
    osd_help(ROW_HELP + 1, "~ESC/F11~ CLOSE   IN C64  ~F11~ MENU  ~PGUP~ RESTORE  ~F12~ WC");
    osd_help(ROW_HELP + 2, menu_img && c64_kind(rom_data, rom_size) == F_D64 ? "A PROGRAM RUNS WITH THIS DISK IN DRIVE 8" :
                           "PRG RUNS AT ONCE; D64 AND T64 OPEN AS A FOLDER");
    osd_flush();
    const unsigned sel = menu_item_n ? MENU_TOP + menu_cursor % MENU_LINES : 63;
    link_wr(R_OSD_CTRL, sel << 8 | 1u);
}

/* ход загрузки: этап [lo, hi] по доле done/total; строка — не чаще раза в 100 мс */
static uint32_t menu_progress_ms;
static unsigned menu_progress_lo, menu_progress_hi;
static void menu_progress_set(unsigned percent, int force)
{
    if (percent > 100) percent = 100;
    const uint32_t now = core->millis();
    if (!force && (int)percent == menu_progress) return;
    if (!force && now - menu_progress_ms < 100) return;
    menu_progress = (int)percent;
    menu_progress_ms = now;
    menu_draw_status_row();
}
static void menu_progress_part(size_t done, size_t total)
{
    if (!total) return;
    menu_progress_set(menu_progress_lo + (unsigned)((menu_progress_hi - menu_progress_lo) * (uint64_t)done / total), 0);
}
static void menu_evo_tick(void) { menu_progress_part(rom_received, rom_size); }

static void menu_leave_img(void)
{
    char back[256];
    strcpy(back, menu_img_name);
    menu_img = 0;
    rom_discard();
    menu_set_status("READING FOLDER...", C_WHITE);
    menu_draw_status_row();
    menu_read_dir();
    menu_select(back);
}

static void menu_enter_dir(const char *name)
{
    char *path = menu_path[menu_card];
    char back[256] = "";
    if (!strcmp(name, "..")) {
        if (menu_img) { menu_leave_img(); return; }
        char *slash = strrchr(path, '/');
        if (slash) { strncpy(back, slash + 1, sizeof back - 1); back[sizeof back - 1] = 0; }
        if (slash == path) path[1] = 0; else if (slash) *slash = 0;
    } else {
        const size_t a = strlen(path), b = strlen(name);
        if (a + b + 2 >= sizeof menu_path[0]) { menu_set_status("PATH IS TOO LONG", C_YELLOW); return; }
        if (a > 1) path[a] = '/';
        memcpy(path + (a > 1 ? a + 1 : a), name, b + 1);
    }
    menu_set_status("READING FOLDER...", C_WHITE);
    menu_draw_status_row();
    menu_read_dir();
    menu_select(back[0] ? back : NULL);
}

static void menu_close(void)
{
    link_wr(R_OSD_CTRL, 63u << 8);
    menu_open = 0;
    keys_picking = 0;
}

/* мигание назначаемой клавиши: зовётся из input_step (поток меню); перерисовывается одна строка */
static void menu_tick(void)
{
    if (!menu_open || !keys_picking || menu_card != CARD_KEYS) return;
    const uint32_t now = core->millis();
    if (now - keys_blink_at < KEYS_BLINK_MS) return;
    keys_blink_at = now;
    keys_blink_on = !keys_blink_on;
    const unsigned row = MENU_TOP + 2 * keys_cursor;
    memset(osd_shadow[row], 0, sizeof osd_shadow[row]);
    keys_row_put(keys_cursor);
    osd_row_write(row);
}

static void menu_fail(const char *fallback)
{
    char text[OSD_COLS + 1];
    snprintf(text, sizeof text, "%.*s", OSD_COLS, error_text[0] ? error_text : fallback);
    error_text[0] = 0;
    menu_set_status(text, C_YELLOW);
    menu_draw();
}

/* Файл с карты Evo: плагин шлёт файл номер index каталога прежними 0x77…0x79. Список папки старше последней записи
   образа на Evo (номера у плагина сдвинулись) — номер берётся заново по имени. *index — номер, по которому прочитан. */
static int menu_read_evo(const menu_item_t *it, uint16_t *index_out)
{
    uint8_t req[sizeof evo_req];
    uint16_t index = it->index;
    error_text[0] = 0;
    if (menu_list_moves != evo_moves) {
        const int found = evo_find(menu_path[1], it->name, it->index, &index);
        if (found <= 0) {
            strcpy(error_text, found < 0 ? "EVO SD: NO ANSWER" : "FILE NOT FOUND ON EVO SD");
            return 0;
        }
    }
    *index_out = index;
    req[0] = EVO_READ;
    req[1] = (uint8_t)index;
    req[2] = (uint8_t)(index >> 8);
    const size_t n = 3 + evo_put_path(req + 3, menu_path[1]);
    rom_discard();
    error_text[0] = 0;
    evo_rom_wait = 1;
    evo_wait_tick = menu_evo_tick;
    const int answered = evo_request(req, (uint16_t)n, EVO_WAIT_MS);
    evo_wait_tick = NULL;
    evo_rom_wait = 0;
    if (!rom_ready || !rom_data) {
        evo_game_known = 0;                       /* чем кончился READ у плагина — неизвестно */
        if (!error_text[0])
            strcpy(error_text, !answered ? "EVO SD: NO ANSWER (UPDATE WC/VDAC4COR.WMF)" :
                               evo_status == 1 ? "FILE NOT FOUND ON EVO SD" : "CANNOT READ THE FILE FROM EVO SD");
        return 0;
    }
    evo_game_set(menu_path[1], it->name);
    return 1;
}

/* программа idx образа (или PRG целиком) — в C64 и запуск; меню закрывается */
static void menu_run(unsigned idx, const char *name)
{
    uint8_t *prg = NULL;
    size_t len = 0;
    uint16_t load = 0;
    if (!img_extract(rom_data, rom_size, idx, &prg, &len, &load)) { menu_fail("CANNOT EXTRACT THE PROGRAM"); return; }
    char text[OSD_COLS + 1], how[16];
    const unsigned at = menu_progress < 0 ? 0 : (unsigned)menu_progress;
    /* программа из D64 — с её диском в дисководе: остальное игра дочитает сама */
    if (menu_img && c64_kind(rom_data, rom_size) == F_D64) {
        snprintf(text, sizeof text, "DISK %.40s TO DRIVE 8", menu_img_name);
        menu_set_status(text, C_WHITE);
        menu_progress_lo = at;
        menu_progress_hi = at + (100 - at) / 2;
        menu_progress_set(at, 1);
        if (!drive_insert(rom_data, rom_size, menu_img_name, menu_progress_part, menu_img_card, menu_img_path, menu_img_index)) {
            core->free(prg);
            menu_fail("DISK WAS NOT INSERTED");
            return;
        }
    }
    const unsigned at2 = menu_progress < 0 ? at : (unsigned)menu_progress;
    snprintf(text, sizeof text, "RESET, LOADING %s", name);
    menu_set_status(text, C_WHITE);
    menu_progress_lo = menu_progress_hi = at2;
    menu_progress_set(at2, 1);
    menu_progress_hi = 100;
    const int ok = c64_run(prg, len, load, menu_progress_part, how, sizeof how);
    core->free(prg);
    if (!ok) { menu_fail("LOAD FAILED"); return; }
    core->log("c64: %s: %u bytes at $%04X, %s", name, (unsigned)len, (unsigned)load, how);
    menu_progress = -1;
    menu_status[0] = 0;
    menu_close();
}

/* строка «вставить в дисковод»: открытый D64 — в дисковод без сброса (смена диска, когда игра просит другой) */
static void menu_insert(void)
{
    char text[OSD_COLS + 1];
    snprintf(text, sizeof text, "DISK %.40s TO DRIVE 8", menu_img_name);
    menu_set_status(text, C_WHITE);
    menu_progress_lo = 0;
    menu_progress_hi = 100;
    menu_progress_set(0, 1);
    if (!drive_insert(rom_data, rom_size, menu_img_name, menu_progress_part, menu_img_card, menu_img_path, menu_img_index)) {
        menu_fail("DISK WAS NOT INSERTED");
        return;
    }
    menu_progress = -1;
    menu_status[0] = 0;
    menu_close();
}

/* Enter на файле: прочитать; PRG — запуск, образ — папкой (T64 с одной программой — сразу запуск) */
static void menu_open_file(const menu_item_t *it)
{
    char path[512], text[OSD_COLS + 1];
    const char *dir = menu_path[menu_card];
    const size_t a = strlen(dir), b = strlen(it->name);
    if (a + b + 2 >= sizeof path) { menu_set_status("PATH IS TOO LONG", C_YELLOW); menu_draw(); return; }
    memcpy(path, dir, a);
    if (a > 1) path[a] = '/';
    memcpy(path + (a > 1 ? a + 1 : a), it->name, b + 1);
    snprintf(text, sizeof text, "READING %s", it->name);
    menu_set_status(text, C_WHITE);
    menu_progress = 0;
    menu_draw();
    menu_progress_lo = 0;
    menu_progress_hi = 40;
    uint16_t index = it->index;
    const int got = menu_card == 1 ? menu_read_evo(it, &index) : rom_read_sd(path);
    if (!got) { menu_fail("CANNOT READ THIS FILE"); return; }
    menu_progress_set(40, 1);
    const int kind = c64_kind(rom_data, rom_size);
    if (kind == F_PRG) { menu_run(0, it->name); rom_discard(); return; }
    if (!img_scan(rom_data, rom_size) || !img_n) { rom_discard(); menu_fail("NO PROGRAMS IN THIS IMAGE"); return; }
    if (kind == F_T64 && img_n == 1) { menu_run(0, img_list[0].name); rom_discard(); return; }
    strncpy(menu_img_name, it->name, sizeof menu_img_name - 1);
    menu_img_name[sizeof menu_img_name - 1] = 0;
    menu_img_card = menu_card;
    snprintf(menu_img_path, sizeof menu_img_path, "%s", menu_card == 1 ? menu_path[1] : path);
    menu_img_index = index;
    menu_img = 1;
    menu_progress = -1;
    menu_status[0] = 0;
    menu_img_items();
    menu_draw();
}

static const char *menu_save_disk(void);          /* c64_save.h */

static void menu_show(void)
{
    menu_open = 1;
    menu_status[0] = 0;
    menu_progress = -1;
    /* Записи дисковода — на карту сразу: в меню можно снова открыть этот же образ, и он должен прийти с ними */
    const char *unsaved = menu_save_disk();
    if (menu_card >= CARD_SET || menu_img) {
        if (unsaved) menu_set_status(unsaved, C_YELLOW);
        menu_draw();
        return;
    }
    char keep[256] = "";
    if (menu_item_n && menu_cursor < menu_item_n) strcpy(keep, menu_items[menu_cursor].name);
    menu_set_status("READING FOLDER...", C_WHITE);
    menu_item_n = 0;
    menu_draw();
    menu_read_dir();
    menu_select(keep[0] ? keep : NULL);
    if (unsaved && !menu_status[0]) menu_set_status(unsaved, C_YELLOW);
    menu_draw();
}

static void menu_switch_card(int dir)
{
    if (menu_img) { menu_img = 0; rom_discard(); }
    menu_card = (menu_card + (dir > 0 ? 1 : CARD_COUNT - 1)) % CARD_COUNT;
    menu_status[0] = 0;
    if (menu_card >= CARD_SET) { menu_draw(); return; }
    menu_set_status("READING FOLDER...", C_WHITE);
    menu_item_n = 0;
    menu_draw();
    menu_read_dir();
    menu_select(NULL);
    menu_draw();
}

/* Событие клавиши (HID: код [6:0], отпускание — бит 7). 1 — съедено меню, C64 не идёт. */
static int menu_key(uint16_t ev)
{
    const unsigned code = ev & 0x7f, up = (ev & 0x80) != 0;
    if (!menu_open) {
        if (code == HID_F11) { if (!up) menu_show(); return 1; }
        return 0;
    }
    if (up) return 1;
    if (keys_picking) {                               /* ждём новую клавишу для строки keys_cursor */
        if (code == HID_F11 || code == HID_ESC) { keys_picking = 0; menu_status[0] = 0; menu_draw(); return 1; }
        if (!ja_key_allowed(code)) {
            menu_set_status(code == HID_F12 ? "F12 EXITS TO WC, PRESS ANOTHER KEY" : "PRESS ANOTHER KEY", C_YELLOW);
            menu_draw_status_row();
            return 1;
        }
        keys_picking = 0;
        keys_assign(code);
        menu_draw();
        return 1;
    }
    if (code == HID_F11 || code == HID_ESC) { menu_close(); return 1; }
    if (code == HID_TAB) { menu_switch_card(1); return 1; }
    if (menu_card == CARD_KEYS) {
        char text[OSD_COLS + 1];
        switch (code) {
        case HID_UP: if (keys_cursor) keys_cursor--; break;
        case HID_DOWN: if (keys_cursor + 1 < JA_COUNT) keys_cursor++; break;
        case HID_HOME: keys_cursor = 0; break;
        case HID_END: keys_cursor = JA_COUNT - 1; break;
        case HID_LEFT: menu_switch_card(-1); return 1;
        case HID_RIGHT: menu_switch_card(1); return 1;
        case HID_DEL:
            memcpy(ja_key, ja_default, sizeof ja_key);
            ja_release_all();
            menu_set_status("DEFAULT KEYS: ARROWS AND L CTRL", C_WHITE);
            break;
        case HID_ENTER:
            if (!keys_cursor) {
                ja_on = !ja_on;
                ja_release_all();
                menu_status[0] = 0;
            } else {
                keys_picking = 1;
                keys_blink_on = 1;
                keys_blink_at = core->millis();
                snprintf(text, sizeof text, "PRESS THE KEY FOR %s", ja_name[keys_cursor]);
                menu_set_status(text, C_YELLOW);
            }
            break;
        default: return 1;
        }
        menu_draw();
        return 1;
    }
    if (menu_card == CARD_SET) {
        switch (code) {
        case HID_UP: if (set_cursor) set_cursor--; break;
        case HID_DOWN: if (set_cursor + 1 < MI_COUNT) set_cursor++; break;
        case HID_HOME: set_cursor = 0; break;
        case HID_END: set_cursor = MI_COUNT - 1; break;
        /* стрелки — вкладки, как на вкладках программ и в меню других ядер; значение — только Enter (22.11.2026) */
        case HID_LEFT: menu_switch_card(-1); return 1;
        case HID_RIGHT: menu_switch_card(1); return 1;
        case HID_ENTER: set_change(set_cursor, 1); break;
        default: return 1;
        }
        menu_draw();
        return 1;
    }
    switch (code) {
    case HID_UP: if (menu_cursor) menu_cursor--; break;
    case HID_DOWN: if (menu_cursor + 1 < menu_item_n) menu_cursor++; break;
    case HID_PGUP: menu_cursor = menu_cursor >= MENU_LINES ? menu_cursor - MENU_LINES : 0; break;
    case HID_PGDN:
        if (menu_item_n) menu_cursor = menu_cursor + MENU_LINES < menu_item_n ? menu_cursor + MENU_LINES : menu_item_n - 1;
        break;
    case HID_HOME: menu_cursor = 0; break;
    case HID_END: if (menu_item_n) menu_cursor = menu_item_n - 1; break;
    case HID_LEFT: menu_switch_card(-1); return 1;
    case HID_RIGHT: menu_switch_card(1); return 1;
    case HID_BKSP:
        if (menu_img) menu_leave_img();
        else if (!menu_root()) menu_enter_dir("..");
        break;
    case HID_ENTER:
        if (menu_cursor < menu_item_n) {
            const menu_item_t *it = &menu_items[menu_cursor];
            if (it->flags & MI_DIR) { char name[256]; strcpy(name, it->name); menu_enter_dir(name); }
            else if (it->flags & MI_IMG) { char name[24]; strcpy(name, it->name); menu_run(it->index, name); return 1; }
            else if (it->flags & MI_INSERT) { menu_insert(); return 1; }
            else { menu_item_t copy = *it; menu_open_file(&copy); return 1; }
        }
        break;
    default: return 1;
    }
    menu_draw();
    return 1;
}
