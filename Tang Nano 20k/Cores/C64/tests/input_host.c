/* SPDX-License-Identifier: GPL-3.0-or-later
 * Ввод и загрузка программ C64.ELF на ПК (14.11.2026): настоящий app.c (input_step, меню c64_menu.h, загрузка
 * c64_files.h, настройки) с поддельной прошивкой. LINK — регистры ядра и мост SDRAM с ОЗУ C64 (64 КБ): пакет
 * исполняется сразу; после сброса машины в экранной памяти появляется «READY.». Карта Tang — sd_list/sd_read
 * из памяти; карта Evo — плагин 0.23–0.24 (все файлы папки, номер записи, файл — 0x77…0x79 с CRC16), его ответы
 * приходят, пока слой ждёт (delay).
 * Проверки:
 *   клавиши в LINK 54 (A, Shift+2), Page Up — RESTORE, F11 открывает меню и отпускает держимые клавиши;
 *   карта Tang: в списке папка и .d64 .prg .t64, без .txt; .d64 открывается папкой — вторая программа (две
 *   секторные цепочки) в ОЗУ с $1000, в буфере клавиатуры SYS4096 и Return; .prg с $0801 — байты, указатели
 *   $2D…$32 и $AE, RUN; .t64 с неверным концом в записи — длина до конца файла, RUN;
 *   карта Evo: из «все файлы» — только программы, READ по номеру у плагина — тот самый файл;
 *   SETTINGS: NTSC — перезапуск C64 (LINK 50: 2, затем 3), 16:9 и размеры — LINK 21; Esc — меню закрыто;
 *   Kempston: в C64 — LINK 52 в порту 2 и 1, в меню — строки и вкладки;
 *   порции DMA (C64.ELF 0.12, плагин 0.28, 24.12.2026): D64 с карты Evo — 22 порции 0x7A, испорченная идёт ещё раз,
 *   повтор принятой не портит файл; плагин 0.25 и прошивка без link_media — прежние пакеты 0x78.
 * Дисковод 1541 (C64.ELF 0.4, 15.11.2026): мост пишет образ в отдельную память «SDRAM с 100000»; программа из D64 —
 * образ там байт в байт, LINK 5B: 0, затем 1, $BA = 8; строка «вставить» — диск без сброса машины; SETTINGS
 * DRIVE 8 — Enter вынимает (5B = 0); ядро 0.1 (без дисковода) — отказ с ясной строкой.
 * Шрифт C64 (C64.ELF 0.5, ядро 0.3): PETSCII -> экранные коды (графика C2 -> 42, B0 -> 70); строки программ образа —
 * в LINK 37, их ячейки — экранные коды имени, курсор — жёлтая «>»; вне образа LINK 37 = 0.
 * Записи дисковода на карту (C64.ELF 0.9, ядро 0.5; 22.11.2026): ядро 0.4 — не пишутся; LINK 5D сдвинулся и стоит
 * 1,5 с — образ из SDRAM в тот же .d64 карты Tang байт в байт, один раз; бит 12 LINK 5C (буфер дорожки) держит запись;
 * F11 — запись до меню; сбой — строка в меню, смена диска — отказ «REPEAT TO DROP», повтор — без записи; выход — на
 * Tang. Карта Evo (C64.ELF 0.10, 26.11.2026) — плагин 0.24 с SS_GAME/PUT/COMMIT: сам game.d64 — образ байт в байт,
 * 1368 пакетов потоком, SS_COMMIT с размером; запись образа уходит в конец папки — меню со старым списком находит файл
 * по имени; F11 во время записи — меню после неё; повторное открытие — образ с записями; «игра» плагина другая и номер
 * записи сдвинулся — образ найден по имени, READ в сторону (открытый в меню образ цел); плагин 0.23 молчит на
 * SS_GAME — окно один раз, больше попыток нет, F11 — строка «UPDATE VDAC4COR.WMF».
 * Только изменённое (C64.ELF 0.11, плагин 0.25, 22.12.2026) — SS_EDIT: на карту уходят лишь отличающиеся секторы по
 * 512, дорожка 18 последней, запись в папке на своём месте; байты те же — плагин не трогается; плагин 0.24, другой
 * размер файла и сбой карты посреди правки — образ целиком прежним путём, итог на карте байт в байт.
 */
#define C64_APP_HOST_TEST
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "../esp/main/app.c"

static uint32_t regs[0x10000];
static uint8_t ram[0x10000];
static uint8_t disk[0x100000];          /* SDRAM ядра с 100000 — образ диска дисковода */
typedef struct { uint32_t a, v; } wr_t;
static wr_t wlog[8192]; static unsigned wn;
static uint32_t ms;
static uint32_t run_ms, kb_ms;          /* машина пошла (LINK 50: 0 → 1) и записан счётчик буфера клавиш $C6 */
static int fails;

/* --- файлы --- */
typedef struct { const char *name; uint8_t *data; size_t size; int dir; } ffile_t;
static ffile_t tang[8], evo[8];
static unsigned tang_n, evo_n;
static uint8_t prg[12] = {0x01, 0x08, 0x0B, 0x08, 0x0A, 0x00, 0x99, 0x22, 0x48, 0x49, 0x22, 0x00};
static uint8_t d64[174848];
static uint8_t t64[0x40 + 32 + 20];
static uint8_t second_data[300];

static void make_files(void)
{
    /* D64: каталог 18/1 — FIRST (17/0, $C000, 3 байта) и SECOND (17/1 -> 17/2, $1000, 300 байт) */
    uint8_t *dir = d64 + d64_off(18, 1);
    dir[0] = 0; dir[1] = 0xFF;
    const char *names[2] = {"FIRST", "SECOND"};
    for (int e = 0; e < 2; e++) {
        uint8_t *en = dir + 32 * e;
        en[2] = 0x82; en[3] = 17; en[4] = (uint8_t)e;
        memset(en + 5, 0xA0, 16);
        memcpy(en + 5, names[e], strlen(names[e]));
        en[30] = e ? 2 : 1;
    }
    uint8_t *s0 = d64 + d64_off(17, 0);
    s0[0] = 0; s0[1] = 6; s0[2] = 0x00; s0[3] = 0xC0; s0[4] = 0xEA; s0[5] = 0xEA; s0[6] = 0x60;   /* байты 2..6 */
    for (unsigned i = 0; i < sizeof second_data; i++) second_data[i] = (uint8_t)(i * 7 + 3);
    uint8_t *s1 = d64 + d64_off(17, 1), *s2 = d64 + d64_off(17, 2);
    s1[0] = 17; s1[1] = 2; s1[2] = 0x00; s1[3] = 0x10;
    memcpy(s1 + 4, second_data, 252);                                  /* 2 байта адреса + 252 */
    s2[0] = 0; s2[1] = (uint8_t)(1 + 300 - 252);                       /* последний байт — номер */
    memcpy(s2 + 2, second_data + 252, 300 - 252);
    /* T64: одна запись, конец записан неверно (C3C6, как у старых программ) — длина до конца файла */
    memcpy(t64, "C64 tape image file", 19);
    t64[0x22] = 1; t64[0x24] = 1;
    uint8_t *en = t64 + 0x40;
    en[0] = 1; en[1] = 0x82; en[2] = 0x01; en[3] = 0x08; en[4] = 0xC6; en[5] = 0xC3;
    en[8] = 0x60;                                                       /* данные с 0x60 */
    memset(en + 16, 0x20, 16); memcpy(en + 16, "TAPEGAME", 8);
    for (unsigned i = 0; i < 20; i++) t64[0x60 + i] = (uint8_t)(0x30 + i);
    tang[tang_n++] = (ffile_t){"GAMES", NULL, 0, 1};
    tang[tang_n++] = (ffile_t){"readme.txt", prg, sizeof prg, 0};
    tang[tang_n++] = (ffile_t){"hello.prg", prg, sizeof prg, 0};
    tang[tang_n++] = (ffile_t){"disk.d64", d64, sizeof d64, 0};
    tang[tang_n++] = (ffile_t){"tape.t64", t64, sizeof t64, 0};
    evo[evo_n++] = (ffile_t){"notes.txt", prg, sizeof prg, 0};
    evo[evo_n++] = (ffile_t){"zork.bin", prg, sizeof prg, 0};
    evo[evo_n++] = (ffile_t){"DISK2", NULL, 0, 1};
    evo[evo_n++] = (ffile_t){"jump.PRG", t64 + 0x5E, 22, 0};          /* PRG: адрес $2020 (пробелы имени T64), 20 байт */
}

static int h_sd_list(const char *path, const char *suffix, uint32_t skip, zm_sd_entry_t *e, uint32_t cap,
                     uint32_t *count, int *more, const volatile int *active)
{
    (void)suffix; (void)active;
    *count = 0; *more = 0;
    if (strcmp(path, "/")) return ZM_OK;
    for (uint32_t i = skip; i < tang_n && *count < cap; i++) {
        memset(&e[*count], 0, sizeof e[0]);
        strcpy(e[*count].name, tang[i].name);
        e[*count].size = (uint32_t)tang[i].size;
        e[*count].flags = (uint8_t)tang[i].dir;
        (*count)++;
    }
    *more = skip + *count < tang_n;
    return ZM_OK;
}
/* /CORES/c64.cfg: что лежит на карте (пусто — файла нет) и что записал cfg_save */
static char fake_cfg[2049], saved_cfg[2049];
static unsigned tang_writes;            /* записи образов на карту Tang (0.9) */
static int tang_write_fail;
static int h_sd_write(const char *path, const uint8_t *data, size_t size, const volatile int *active)
{
    (void)active;
    for (unsigned i = 0; i < tang_n; i++)                  /* образ диска: новый файл вместо прежнего */
        if (!tang[i].dir && !strcmp(path + 1, tang[i].name)) {
            if (tang_write_fail) return ZM_ERROR;
            uint8_t *copy = malloc(size);
            memcpy(copy, data, size);
            tang[i].data = copy;
            tang[i].size = size;
            tang_writes++;
            return ZM_OK;
        }
    if (strcmp(path, "/CORES/c64.cfg") || size >= sizeof saved_cfg) return ZM_ERROR;
    memcpy(saved_cfg, data, size);
    saved_cfg[size] = 0;
    return ZM_OK;
}
static int h_sd_read(const char *path, uint8_t **data, size_t *size, size_t max, const volatile int *active)
{
    (void)active;
    if (!strncmp(path, "/CORES/", 7)) {
        if (strcmp(path, "/CORES/c64.cfg") || !fake_cfg[0]) return ZM_NOT_FOUND;
        *size = strlen(fake_cfg);
        *data = malloc(*size);
        memcpy(*data, fake_cfg, *size);
        return ZM_OK;
    }
    for (unsigned i = 0; i < tang_n; i++)
        if (!tang[i].dir && !strcmp(path + 1, tang[i].name) && tang[i].size <= max) {
            *data = malloc(tang[i].size);
            memcpy(*data, tang[i].data, tang[i].size);
            *size = tang[i].size;
            return ZM_OK;
        }
    return ZM_NOT_FOUND;
}

/* --- LINK: регистры, мост, ОЗУ --- */
static void bridge(uint32_t cmd)
{
    const uint32_t addr = regs[0x58] & 0x7FFFFF, n = cmd & 0x7F;
    for (uint32_t i = 0; i < n; i++)
        for (unsigned k = 0; k < 4; k++) {
            const uint32_t full = (addr + 4 * i + k) & 0x7FFFFF;
            uint8_t *m = full >= 0x100000 && full < 0x200000 ? &disk[full - 0x100000] : &ram[full & 0xFFFF];
            if ((cmd & 0x8000) && full == 0xC6) kb_ms = ms;
            if (cmd & 0x8000) *m = (uint8_t)(regs[0x1400 + i] >> (8 * k));
            else regs[0x1400 + i] = (regs[0x1400 + i] & ~(0xFFu << (8 * k))) | (uint32_t)*m << (8 * k);
        }
    regs[0x59] = cmd >> 16;
    regs[0x5A] = 0;
}
/* пределы прошивки ESP (module_app.cpp coreLinkRead/coreLinkWrite): адрес кратен 4, слов 1…16 — иначе ZM_ERROR */
static unsigned link_refused;
static int link_bad(uint32_t a, uint32_t n)
{
    if ((a & 3) == 0 && n > 0 && n <= 16) return 0;
    link_refused++;
    return 1;
}
static int h_read(uint32_t a, uint32_t *w, uint32_t n)
{
    if (link_bad(a, n)) return ZM_ERROR;
    for (uint32_t i = 0; i < n; i++) w[i] = a / 4 + i < 0x10000 ? regs[a / 4 + i] : 0;
    return ZM_OK;
}
static int h_write(uint32_t a, const uint32_t *w, uint32_t n)
{
    if (link_bad(a, n)) return ZM_ERROR;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t r = a / 4 + i, old = r < 0x10000 ? regs[r] : 0;
        if (r < 0x10000 && r != 0x59) regs[r] = w[i];
        if (r == 0x54) regs[r] = 0;                          /* очередь клавиш ядра: пусто */
        if (r == 0x59) bridge(w[i]);
        if (r == 0x50 && !(old & 1) && (w[i] & 1)) {        /* машина пошла: KERNAL напечатал READY. */
            static const uint8_t ready[6] = {0x12, 0x05, 0x01, 0x04, 0x19, 0x2E};
            run_ms = ms;
            memcpy(ram + 0x0400 + 40 * 5, ready, 6);
        }
        if (a < 0x3000 && wn < 8192) { wlog[wn].a = a + 4 * i; wlog[wn].v = w[i]; wn++; }
    }
    return ZM_OK;
}

/* --- плагин: ответы на запросы карты Evo, пока слой ждёт --- */
/* «Игра» плагина (последний удачный READ). Плагин 0.24: SS_GAME — временный .sts, SS_COMMIT [размер] — .sts урезан до
   размера и заменяет игру; запись игры встаёт на место временной — в конец папки, номера за прежней сдвигаются.
   Плагин 0.25: SS_EDIT [размер] — сама игра, SS_PUT в неё с любого сектора, файл не растёт.
   plug_ver — версия плагина: у 0.23 нет операции 9, у 0.24 — операции 10, на них нет и ответа. */
static char plug_game[64];
static int plug_ver = 25;
static int plug_edit = -1;                                /* правится файл evo[plug_edit]; -1 — нет */
static uint32_t plug_pos;
static uint8_t plug_sector[512];
static unsigned plug_edits, plug_seq[64], plug_seq_n;     /* записанные правкой секторы по порядку */
static int plug_fail_after = -1;                          /* столько секторов правки пройдёт, следующий — отказ карты */
static uint8_t *sts;
static size_t sts_size, sts_at;
static uint32_t plug_commit_size;
static unsigned plug_lists, plug_reads, plug_opens, plug_puts, plug_commits, plug_unknown;
static int evo_at(const char *name) { for (unsigned i = 0; i < evo_n; i++) if (!strcmp(evo[i].name, name)) return (int)i; return -1; }
static uint8_t ans[16]; static unsigned ans_n;            /* последний ответ слоя */
static unsigned plug_packets, plug_parts, plug_refused;
static int plug_hurt = -1, plug_lose = -1;                /* испортить порцию с этим номером; потерять ответ на неё */
static void plug_send(const uint8_t *data, size_t size)   /* файл: пакеты 0x78 или (плагин 0.28) порции 0x7A */
{
    uint8_t p[600];
    wr32(p, (uint32_t)size);
    command(0x77, p, 4);
    if (plug_ver >= 28 && ans_n >= 6 && ans[5] == 1) {
        static uint8_t b[5 + 8192];
        for (size_t at = 0; at < size;) {
            const size_t c = size - at < 8192 ? size - at : 8192;
            wr32(b, (uint32_t)at);
            b[4] = 0;
            for (size_t i = 0; i < c; i++) b[4] ^= b[5 + i] = data[at + i];
            if ((int)plug_parts == plug_hurt) { b[5 + c / 2] ^= 1; plug_hurt = -1; }
            command(0x7A, b, (uint16_t)(5 + c));
            if (!ans[0]) { if (++plug_refused > 9) return; continue; }
            if ((int)plug_parts == plug_lose) { plug_lose = -1; continue; }
            plug_parts++;
            at += c;
        }
        command(0x79, p, 0);
        return;
    }
    for (size_t at = 0; at < size; at += 256) {
        const size_t c = size - at < 256 ? size - at : 256;
        wr32(p, (uint32_t)at);
        memcpy(p + 4, data + at, c);
        const uint16_t crc = rom_crc16(p, 4 + c);
        p[4 + c] = (uint8_t)crc; p[5 + c] = (uint8_t)(crc >> 8);
        command(0x78, p, (uint16_t)(6 + c));
        plug_packets++;
    }
    command(0x79, p, 0);
}
static void plug_code(uint8_t code) { evo_command(0x6F, &code, 1); }
static void plugin_serve(void)
{
    if (!evo_req_pending) return;
    uint8_t req[sizeof evo_req];
    const unsigned rn = evo_req_n;
    memcpy(req, evo_req, rn);
    evo_req_pending = 0;
    if (req[0] == EVO_SS_EDIT) {
        plug_edits++;
        if (plug_ver < 25) return;                            /* Ev_Service уходит в Am_Burst — молчит */
        plug_edit = -1;
        const int g = evo_at(plug_game);
        if (rn != 5 || g < 0) { plug_code(1); return; }
        if (evo[g].size != rom_u32(req + 1)) { plug_code(5); return; }
        plug_edit = g;
        plug_pos = 0;
        plug_seq_n = 0;
        plug_code(0);
        return;
    }
    if (req[0] == EVO_SS_PUT && plug_edit >= 0) {
        plug_puts++;
        ffile_t *f = &evo[plug_edit];
        const uint32_t off = rom_u32(req + 1);
        if (rn != 8 + SS_CHUNK || req[5] != SS_CHUNK || (req[6 + SS_CHUNK] | req[7 + SS_CHUNK] << 8) != rom_crc16(req + 1, 5 + SS_CHUNK)) { plug_code(4); return; }
        if (!(plug_pos % 512) && !(off % 512)) plug_pos = off;
        if (off != plug_pos) { plug_code(4); return; }
        memcpy(plug_sector + off % 512, req + 6, SS_CHUNK);
        plug_pos += SS_CHUNK;
        if (!(plug_pos % 512)) {
            const uint32_t s = plug_pos - 512;
            if (s >= f->size || plug_fail_after == 0) { plug_edit = -1; plug_code(2); return; }
            if (plug_fail_after > 0) plug_fail_after--;
            memcpy(f->data + s, plug_sector, f->size - s < 512 ? f->size - s : 512);
            if (plug_seq_n < 64) plug_seq[plug_seq_n++] = s / 512;
        }
        plug_code(0);
        return;
    }
    if (req[0] == EVO_SS_COMMIT && plug_edit >= 0) { plug_commits++; plug_edit = -1; plug_code(0); return; }
    if (req[0] == EVO_SS_GAME) {
        plug_opens++;
        plug_edit = -1;
        if (plug_ver < 24) return;                            /* 0.23: Ev_Service уходит в Am_Burst — молчит */
        if (!plug_game[0] || rn != 5 || rom_u32(req + 1) % 512) { plug_code(1); return; }
        free(sts);
        sts_size = rom_u32(req + 1);
        sts = calloc(1, sts_size);
        sts_at = 0;
        plug_code(0);
        return;
    }
    if (req[0] == EVO_SS_PUT) {
        plug_puts++;
        const uint16_t crc = rom_crc16(req + 1, 5 + SS_CHUNK);
        if (rn != 8 + SS_CHUNK || req[5] != SS_CHUNK || rom_u32(req + 1) != sts_at || sts_at + SS_CHUNK > sts_size ||
            (req[6 + SS_CHUNK] | req[7 + SS_CHUNK] << 8) != crc) { plug_code(4); return; }
        memcpy(sts + sts_at, req + 6, SS_CHUNK);
        sts_at += SS_CHUNK;
        plug_code(0);
        return;
    }
    if (req[0] == EVO_SS_COMMIT) {
        plug_commits++;
        const int g = evo_at(plug_game);
        if (!sts || sts_at != sts_size || rn != 5 || rom_u32(req + 1) > sts_size || g < 0) { plug_code(2); return; }
        plug_commit_size = rom_u32(req + 1);
        const char *name = evo[g].name;
        memmove(&evo[g], &evo[g + 1], sizeof evo[0] * (evo_n - (unsigned)g - 1));
        evo[evo_n - 1] = (ffile_t){name, sts, plug_commit_size, 0};
        sts = NULL;
        plug_code(0);
        return;
    }
    if (req[0] == EVO_LIST) plug_lists++;
    if (req[0] == EVO_LIST) {
        const unsigned skip = req[1] | req[2] << 8, want = req[3];
        uint8_t out[600];
        unsigned at = 3, k = 0;
        for (unsigned i = skip; i < evo_n && k < want; i++, k++) {
            out[at++] = (uint8_t)evo[i].dir;
            strcpy((char *)out + at, evo[i].name);
            at += (unsigned)strlen(evo[i].name) + 1;
        }
        out[0] = 0; out[1] = skip + k < evo_n; out[2] = (uint8_t)k;
        evo_command(0x6E, out, (uint16_t)at);
    } else if (req[0] == EVO_READ) {
        plug_reads++;
        const unsigned idx = req[1] | req[2] << 8;
        if (idx >= evo_n || evo[idx].dir) { const uint8_t e = 1; evo_command(0x6F, &e, 1); return; }
        plug_send(evo[idx].data, evo[idx].size);
        if (rom_ready) strcpy(plug_game, evo[idx].name);   /* как Ev_Read: «игра» — после удачной передачи */
    } else plug_unknown++;
}

static uint32_t h_millis(void) { return ms; }
static void h_delay(uint32_t d) { ms += d ? d : 1; plugin_serve(); }
static void h_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); printf("\n"); }
static void h_lock(void *m) { (void)m; }
static void h_give(void *s) { (void)s; }
static int h_reply(uint8_t r, const void *d, uint16_t n) { (void)r; ans_n = n; memcpy(ans, d, n < sizeof ans ? n : sizeof ans); return ZM_OK; }
static unsigned media_calls, media_range;
static int h_media(uint8_t a, uint8_t b) { media_calls++; media_range = a << 8 | b; return ZM_OK; }
static void *h_alloc(size_t n, uint32_t caps) { (void)caps; return calloc(1, n); }
static void h_free(void *p) { free(p); }

static ps2_hid_t kb;
static uint32_t joy_sent;
static uint8_t joy_prev;
static void feed(uint8_t joyb, const uint8_t *ps2, unsigned n)
{
    uint8_t p[64] = {joyb, 0, 0, 0};
    if (n) memcpy(p + 4, ps2, n);
    command(0x71, p, (uint16_t)(4 + n));
    wn = 0;
    input_step(&kb, &joy_sent, &joy_prev);
}
static void key(uint8_t code, int ext)
{
    uint8_t s[5]; unsigned n = 0;
    if (ext) s[n++] = 0xE0;
    s[n++] = code;
    if (ext) s[n++] = 0xE0;
    s[n++] = 0xF0; s[n++] = code;
    feed(0, s, n);
}
#define K_DOWN() key(0x72, 1)
#define K_UP() key(0x75, 1)
#define K_RIGHT() key(0x74, 1)
#define K_LEFT() key(0x6B, 1)
#define K_DEL() key(0x71, 1)
#define K_SPACE() key(0x29, 0)
#define K_ENTER() key(0x5A, 0)
#define K_ESC() key(0x76, 0)
#define K_F11() key(0x78, 0)
#define K_TAB() key(0x0D, 0)
#define K_BKSP() key(0x66, 0)
static int has(uint32_t a, uint32_t v) { for (unsigned i = 0; i < wn; i++) if (wlog[i].a == a && wlog[i].v == v) return 1; return 0; }
#define EXPECT(cond, what) do { if (!(cond)) { printf("ОШИБКА: %s (статус меню: %s)\n", what, menu_status); fails++; } else printf("верно: %s\n", what); } while (0)
static int keys_are(const char *text)
{
    const size_t n = strlen(text);
    return ram[0xC6] == n + 1 && !memcmp(ram + 0x0277, text, n) && ram[0x0277 + n] == 13;
}
static int item_is(unsigned i, const char *name) { return i < menu_item_n && !strcmp(menu_items[i].name, name); }
/* поток слоя при закрытом меню: круги drive_tick через 250 мс */
static void tick_ms(unsigned total) { for (unsigned t = 0; t < total; t += 250) { ms += 250; drive_tick(); } }

int main(void)
{
    static zm_core_t c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.link_read = h_read; c.link_write = h_write; c.millis = h_millis; c.delay = h_delay; c.log = h_log;
    c.mutex_lock = h_lock; c.mutex_unlock = h_lock; c.signal_give = h_give; c.reply = h_reply;
    c.alloc = h_alloc; c.free = h_free; c.sd_list = h_sd_list; c.sd_read = h_sd_read; c.sd_write = h_sd_write;
    c.abi_major = 1; c.abi_minor = 19;
    core = &c;
    make_files();
    ps2_hid_init(&kb);
    state = 2; session_live = 1; running = 1;
    core_version = 0x07010004u;                      /* ядро 0.4 — дисковод и шрифт C64 в меню */
    regs[0x50] = 1;

    { const uint8_t s[] = {0x1C, 0xF0, 0x1C}; feed(0, s, 3); }
    EXPECT(has(0x150, 0x04) && has(0x150, 0x84), "A: HID 04 нажата, 84 отпущена");
    { const uint8_t s[] = {0x12, 0x1E, 0xF0, 0x1E, 0xF0, 0x12}; feed(0, s, 6); }
    EXPECT(has(0x150, 0x69) && has(0x150, 0x1F) && has(0x150, 0x9F) && has(0x150, 0xE9), "Shift+2: 69, 1F, 9F, E9");
    { const uint8_t s[] = {0xE0, 0x7D, 0xE0, 0xF0, 0x7D}; feed(0, s, 5); }
    EXPECT(has(0x150, 0x44) && has(0x150, 0xC4), "Page Up: RESTORE (44 / C4)");
    { const uint8_t s[] = {0x1C}; feed(0, s, 1); }          /* A держим — меню её отпустит */
    K_F11();
    EXPECT(menu_open && menu_card == 0 && (regs[0x30] & 1), "F11: меню открыто на карте Tang");
    EXPECT(menu_item_n == 4 && item_is(0, "GAMES") && item_is(1, "disk.d64") && item_is(2, "hello.prg") && item_is(3, "tape.t64"),
           "карта Tang: папка, затем .d64 .prg .t64 по имени, без .txt");
    /* D64: папкой, вторая программа */
    K_DOWN(); K_ENTER();
    EXPECT(menu_img && menu_item_n == 4 && (menu_items[1].flags & MI_INSERT) && item_is(2, "FIRST") && item_is(3, "SECOND")
           && menu_cursor == 2, ".d64 открыт папкой: .., «вставить в дисковод», FIRST, SECOND; курсор на FIRST");
    EXPECT(pet_screen(0xC2) == 0x42 && pet_screen(0xB0) == 0x70 && pet_screen(0xCD) == 0x4D && pet_screen(0x41) == 0x01
           && pet_screen(0x20) == 0x20 && pet_screen(0x31) == 0x31 && pet_screen(0xFF) == 0x5E && pet_screen(0x05) == 0x3F,
           "PETSCII -> экранный код: C2 42, B0 70, CD 4D, A 01, пробел, 1, FF π, управляющий — ?");
    {
        const unsigned r = MENU_TOP + 2;
        static const uint8_t first[5] = {0x06, 0x09, 0x12, 0x13, 0x14};
        EXPECT(regs[0x37] == (1u << r | 1u << (r + 1)) && !memcmp(&osd_shadow[r][5], first, 5) && osd_shadow[r][1] == 0xBE
               && osd_shadow[r][10] == 0x20 && osd_shadow[r][30] == 0x20,
               "строки FIRST и SECOND — шрифтом C64 (LINK 37), FIRST — экранные коды 06 09 12 13 14, курсор — жёлтая >");
    }
    wn = 0;
    K_DOWN(); K_ENTER();
    EXPECT(!memcmp(disk, d64, sizeof d64) && has(0x16C, 0) && has(0x16C, 1) && regs[0x5B] == 1 && ram[0xBA] == 8
           && !strcmp(drive_name, "disk.d64"), "SECOND из D64: образ в SDRAM с 100000 байт в байт, 5B: 0, затем 1; $BA = 8");
    EXPECT(drive_card < 0, "ядро 0.4: записи дисковода на карту не идут (нет LINK 5D)");
    EXPECT(!menu_open && !memcmp(ram + 0x1000, second_data, sizeof second_data) && keys_are("SYS4096"),
           "SECOND: 300 байт двух секторов с $1000, набрано SYS4096 и Return, меню закрыто");
    EXPECT(ram[0xAE] == 0x2C && ram[0xAF] == 0x11, "конец загрузки $AE/$AF = $112C");
    EXPECT(kb_ms - run_ms >= 1600, "SYS набран не раньше 1,6 с после снятия сброса: дисковод прошёл самотест");
    printf("  (сброс снят на %u мс, буфер клавиш — на %u мс)\n", (unsigned)run_ms, (unsigned)kb_ms);
    /* PRG с $0801 */
    K_F11();
    EXPECT(menu_open && menu_img, "F11: снова образ");
    /* смена диска в игре: строка «вставить» — без сброса */
    memset(disk, 0, sizeof disk); wn = 0;
    K_UP(); K_UP(); K_ENTER();
    EXPECT(!menu_open && !memcmp(disk, d64, sizeof d64) && regs[0x5B] == 1 && !has(0x140, 0) && !has(0x140, 2),
           "«вставить в дисковод»: образ снова в SDRAM, 5B = 1, машина не сброшена, меню закрыто");
    K_F11();
    K_BKSP();
    EXPECT(!menu_img && item_is(menu_cursor, "disk.d64"), "Backspace: из образа в папку, курсор на нём");
    EXPECT(regs[0x37] == 0, "вне образа строк шрифтом C64 нет (LINK 37 = 0)");
    K_DOWN(); K_ENTER();
    EXPECT(!menu_open && !memcmp(ram + 0x0801, prg + 2, 10) && keys_are("RUN"), "hello.prg: байты с $0801, набрано RUN");
    EXPECT(kb_ms - run_ms >= 1600, "hello.prg: RUN не раньше 1,6 с после снятия сброса");
    EXPECT(ram[0x2D] == 0x0B && ram[0x2E] == 0x08 && ram[0x2F] == 0x0B && ram[0x31] == 0x0B && ram[0x32] == 0x08,
           "указатели VARTAB/ARYTAB/STREND = $080B");
    /* T64 с одной программой — сразу */
    K_F11(); K_DOWN(); K_ENTER();
    EXPECT(!menu_open && ram[0x0801] == 0x30 && ram[0x0801 + 19] == 0x30 + 19 && keys_are("RUN"),
           "tape.t64: 20 байт до конца файла с $0801, RUN");
    /* карта Evo: все файлы у плагина — только программы, READ по его номеру */
    K_F11(); K_TAB();
    EXPECT(menu_card == 1 && menu_item_n == 2 && item_is(0, "DISK2") && item_is(1, "jump.PRG") && menu_items[1].index == 3,
           "карта Evo: папка и jump.PRG (номер у плагина 3), без .txt и .bin");
    K_DOWN(); K_ENTER();
    EXPECT(!menu_open && ram[0x2020] == 0x30 && ram[0x2020 + 19] == 0x30 + 19 && keys_are("SYS8224"),
           "jump.PRG с карты Evo: $2020, SYS8224");
    /* SETTINGS */
    K_F11(); K_TAB();
    EXPECT(menu_card == CARD_SET, "Tab: вкладка SETTINGS");
    K_DOWN(); K_DOWN(); wn = 0; K_ENTER();
    EXPECT(set_cursor == MI_VIDEO && video_ntsc && has(0x140, 0x2) && has(0x140, 0x3),
           "VIDEO Enter: NTSC, C64 перезапущен (50: 2, затем 3)");
    K_UP(); K_UP(); K_ENTER();
    EXPECT(set_cursor == MI_ASPECT && aspect_wide && regs[0x21] == 0x535A0004u, "PICTURE ASPECT Enter: 16:9 (21 = 535A0004)");
    K_DOWN(); K_ENTER();
    EXPECT(size_cfg == 1 && regs[0x21] == 0x535A0004u, "PICTURE SIZE Enter: 100 % (21 = 535A0004)");
    K_ENTER();
    EXPECT(size_cfg == 2 && regs[0x21] == 0x535A0005u, "PICTURE SIZE Enter: 95 % (21 = 535A0005)");
    {
        const unsigned vid = video_ntsc, asp = aspect_wide, sz = size_cfg;
        K_RIGHT();
        EXPECT(menu_card == CARD_KEYS && video_ntsc == vid && aspect_wide == asp && size_cfg == sz,
               "SETTINGS →: вкладка JOYSTICK, настройки не меняются");
        K_LEFT();
        EXPECT(menu_card == CARD_SET && set_cursor == MI_SIZE_SET, "JOYSTICK ←: снова SETTINGS, строка та же");
    }
    for (int k = 0; k < 3; k++) { feed(0x04, NULL, 0); feed(0, NULL, 0); }   /* Kempston вниз ×3 */
    feed(0x10, NULL, 0); feed(0, NULL, 0);                                   /* огонь — Enter */
    EXPECT(set_cursor == MI_JOY && joy_port == 1 && regs[0x52] == 0, "Kempston в меню: вниз ×3, огонь — порт 1; в C64 ничего");
    K_DOWN();
    EXPECT(set_cursor == MI_DRIVE && regs[0x5B] == 1 && drive_name[0], "DRIVE 8: диск в дисководе");
    K_ENTER();
    EXPECT(regs[0x5B] == 0 && !drive_name[0] && !strcmp(menu_status, "DRIVE 8 IS EMPTY"), "DRIVE 8 Enter: диск вынут (5B = 0)");
    K_ESC();
    EXPECT(!menu_open && (regs[0x30] & 1) == 0, "Esc: меню закрыто");
    feed(0x10, NULL, 0);
    EXPECT(regs[0x52] == 0x1000u, "Kempston огонь: порт 1 (52 = 1000)");
    joy_port = 0; feed(0x11, NULL, 0);
    EXPECT(regs[0x52] == 0x18u, "Kempston огонь + вправо: порт 2 (52 = 18)");
    /* клавиатура как джойстик: вкладка JOYSTICK (как у AMIGA.ELF) */
    joy_port = 0;
    K_F11();
    for (int t = 0; t < 4 && menu_card != CARD_KEYS; t++) K_TAB();
    EXPECT(menu_card == CARD_KEYS && keys_cursor == 0 && !ja_on && !keys_picking, "вкладка JOYSTICK: режим выключен");
    K_ENTER();
    EXPECT(ja_on, "Enter на KEYBOARD AS JOYSTICK: включено");
    K_ESC();
    wn = 0;
    { const uint8_t s[] = {0xE0, 0x75}; feed(0, s, 2); }                    /* стрелка вверх нажата */
    EXPECT(regs[0x52] == 0x01u && !has(0x150, 82), "↑: джойстик порта 2 вверх (52 = 1), клавишей в C64 не идёт");
    { const uint8_t s[] = {0x14}; feed(0, s, 1); }                          /* левый Ctrl */
    EXPECT(regs[0x52] == 0x11u && !has(0x150, 104), "левый Ctrl: огонь (52 = 11)");
    { const uint8_t s[] = {0xE0, 0xF0, 0x75, 0xF0, 0x14}; feed(0, s, 5); }
    EXPECT(regs[0x52] == 0, "отпущены: 52 = 0");
    { const uint8_t s[] = {0x1C, 0xF0, 0x1C}; feed(0, s, 3); }               /* A */
    EXPECT(has(0x150, 0x04) && has(0x150, 0x84), "A — по-прежнему клавиша C64");
    feed(0x10, NULL, 0);
    { const uint8_t s[] = {0xE0, 0x6B}; feed(0x10, s, 2); }                 /* Kempston огонь + ← клавишей */
    EXPECT(regs[0x52] == 0x14u, "Kempston огонь и ← с клавиатуры — в один порт (52 = 14)");
    { const uint8_t s[] = {0xE0, 0xF0, 0x6B}; feed(0, s, 3); }
    /* новая клавиша огня: пробел; занятая клавиша меняется местами */
    K_F11();
    EXPECT(menu_open && menu_card == CARD_KEYS, "F11: снова вкладка JOYSTICK");
    for (int d = 0; d < 5; d++) K_DOWN();
    K_ENTER();
    EXPECT(keys_cursor == JA_FIRE && keys_picking && !strcmp(menu_status, "PRESS THE KEY FOR FIRE"), "FIRE Enter: ждём клавишу");
    { const uint8_t s[] = {0x07, 0xF0, 0x07}; feed(0, s, 3); }              /* F12 — нельзя */
    EXPECT(keys_picking && ja_key[JA_FIRE] == 104, "F12 не назначается: ждём дальше");
    K_SPACE();
    EXPECT(!keys_picking && ja_key[JA_FIRE] == 44, "пробел — огонь (HID 44)");
    K_UP(); K_ENTER(); K_SPACE();
    EXPECT(ja_key[JA_RIGHT] == 44 && ja_key[JA_FIRE] == 79 && !strcmp(menu_status, "SWAPPED WITH FIRE"),
           "пробел на RIGHT: занятая клавиша меняется местами (FIRE — стрелка вправо)");
    K_ENTER(); K_ESC();
    EXPECT(menu_open && !keys_picking && ja_key[JA_RIGHT] == 44, "Esc при ожидании — отмена, меню открыто");
    K_DEL();
    EXPECT(ja_key[JA_UP] == 82 && ja_key[JA_RIGHT] == 79 && ja_key[JA_FIRE] == 104, "Del: клавиши по умолчанию");
    K_LEFT();
    EXPECT(menu_card == CARD_SET, "←: вкладка SETTINGS");
    K_ESC();
    joy_port = 1;
    { const uint8_t s[] = {0xE0, 0x72}; feed(0, s, 2); }                    /* стрелка вниз */
    EXPECT(regs[0x52] == 0x200u, "порт 1: ↓ — 52 = 200");
    { const uint8_t s[] = {0xE0, 0xF0, 0x72}; feed(0, s, 3); }
    joy_port = 0;
    K_F11();
    for (int t = 0; t < 4 && menu_card != CARD_KEYS; t++) K_TAB();
    while (keys_cursor) K_UP();
    K_ENTER(); K_ESC();
    wn = 0;
    { const uint8_t s[] = {0xE0, 0x75, 0xE0, 0xF0, 0x75}; feed(0, s, 5); }
    EXPECT(!ja_on && has(0x150, 82) && regs[0x52] == 0, "режим выключен: ↑ — снова клавиша C64");
    core_version = 0x07010001u;
    EXPECT(!drive_insert(d64, sizeof d64, "x", NULL, -1, NULL, 0) && strstr(error_text, "CORE 0.1"), "ядро 0.1: дисковода нет — отказ");
    EXPECT(link_refused == 0, "LINK: ни одного вызова сверх пределов прошивки (1…16 слов, адрес кратен 4)");
    /* c64.cfg: клавиатурный джойстик читается при входе в ядро и пишется при выходе (последним — меняет настройки) */
    strcpy(fake_cfg, "version=1\njoy_keys=1\njoy_up=26\njoy_down=22\njoy_left=4\njoy_right=7\njoy_fire=44\n");
    EXPECT(cfg_prepare() && ja_on && ja_key[JA_UP] == 26 && ja_key[JA_DOWN] == 22 && ja_key[JA_LEFT] == 4
           && ja_key[JA_RIGHT] == 7 && ja_key[JA_FIRE] == 44, "c64.cfg: режим включён, клавиши W S A D и пробел");
    strcpy(fake_cfg, "version=1\njoy_keys=1\njoy_up=26\njoy_down=26\njoy_left=4\njoy_right=7\njoy_fire=44\n");
    EXPECT(cfg_prepare() && ja_on && ja_key[JA_UP] == 82 && ja_key[JA_DOWN] == 81 && ja_key[JA_FIRE] == 104,
           "c64.cfg: одна клавиша на два действия — клавиши по умолчанию");
    strcpy(fake_cfg, "version=1\njoy_keys=1\njoy_up=69\njoy_down=22\njoy_left=4\njoy_right=7\njoy_fire=44\n");
    EXPECT(cfg_prepare() && ja_key[JA_UP] == 82 && ja_key[JA_FIRE] == 104, "c64.cfg: F12 в клавишах — клавиши по умолчанию");
    ja_key[JA_FIRE] = 44;
    cfg_save();
    EXPECT(strstr(saved_cfg, "joy_keys=1\n") && strstr(saved_cfg, "joy_up=82\n") && strstr(saved_cfg, "joy_fire=44\n")
           && strstr(saved_cfg, "version=1\n"), "выход: в c64.cfg joy_keys=1, joy_up=82, joy_fire=44");

    /* --- записи дисковода на карту (C64.ELF 0.9, ядро 0.5): Tang — тот же .d64, Evo — <имя>.sst у плагина --- */
    static uint8_t want[174848], evo_d64[174848];
    core_version = 0x07010005u;
    ja_on = 0; joy_port = 0;
    regs[0x5C] = 0; regs[0x5D] = 7;                          /* счётчик записей ядра — с прошлых дисков */
    menu_card = 0; menu_img = 0; rom_discard(); strcpy(menu_path[0], "/");
    K_F11();
    while (menu_cursor) K_UP();
    K_DOWN(); K_ENTER(); K_UP(); K_ENTER();                   /* disk.d64 — «вставить в дисковод» */
    EXPECT(!menu_open && drive_card == 0 && !strcmp(drive_path, "/disk.d64") && drive_wsaved == 7,
           "ядро 0.5, образ с карты Tang: записи — в /disk.d64; 7 записей прошлых дисков — не наши");
    memset(disk + d64_off(20, 0), 0x5A, 256); regs[0x5D] = 9; /* игра записала сектор 20/0 */
    tick_ms(1000);
    EXPECT(tang_writes == 0, "счётчик сдвинулся 1 с назад — ещё не пишется");
    tick_ms(1000);
    EXPECT(tang_writes == 1 && tang[3].size == sizeof d64 && !memcmp(tang[3].data, disk, sizeof d64) && drive_wsaved == 9,
           "счётчик стоит 1,5 с: образ из SDRAM — в /disk.d64 байт в байт, один раз");
    EXPECT(menu_img && !memcmp(rom_data, disk, sizeof d64), "открытый в меню тот же образ — с записями (строка «вставить»)");
    tick_ms(3000);
    EXPECT(tang_writes == 1, "новых записей нет — карта не трогается");
    memset(disk + d64_off(20, 1), 0x33, 256); regs[0x5D] = 11; regs[0x5C] = DSTAT_DIRTY;
    tick_ms(3000);
    EXPECT(tang_writes == 1, "буфер дорожки ещё не в образе (5C бит 12) — не пишется");
    regs[0x5C] = 0;
    tick_ms(2000);
    EXPECT(tang_writes == 2 && !memcmp(tang[3].data, disk, sizeof d64), "буфер дорожки записан — образ на карте");
    disk[d64_off(20, 2)] = 1; regs[0x5D] = 12;
    K_F11();
    EXPECT(menu_open && tang_writes == 3 && !memcmp(tang[3].data, disk, sizeof d64), "F11 сразу после записи: образ на карте до меню");
    K_ESC();
    tang_write_fail = 1;
    disk[d64_off(20, 3)] = 2; regs[0x5D] = 13;
    K_F11();
    EXPECT(menu_open && !strcmp(menu_status, "DISK NOT SAVED: TANG SD WRITE FAILED"), "запись не вышла — строка в меню");
    while (menu_cursor > 1) K_UP();
    while (menu_cursor < 1) K_DOWN();
    K_ENTER();
    EXPECT(menu_open && strstr(menu_status, "REPEAT TO DROP") && drive_card == 0 && regs[0x5B] == 1,
           "«вставить» при незаписанном диске — отказ, «REPEAT TO DROP», диск на месте");
    K_ENTER();
    EXPECT(!menu_open && drive_card == 0 && drive_wsaved == 13 && tang_writes == 3 && !memcmp(disk, tang[3].data, sizeof d64),
           "повтор: записи брошены, вставлен образ как на карте");
    tang_write_fail = 0;
    disk[d64_off(21, 0)] = 3; regs[0x5D] = 14;
    drive_leave();
    EXPECT(tang_writes == 4 && !memcmp(tang[3].data, disk, sizeof d64) && drive_card < 0, "выход в WC: записи — на карту Tang");
    drive_name[0] = 0;
    /* карта Evo (0.10, плагин 0.24): записи — в сам game.d64; за ним в папке — zzz.prg */
    memcpy(evo_d64, d64, sizeof d64);
    evo_d64[d64_off(18, 0) + 0x90] = 'G';
    evo[evo_n++] = (ffile_t){"game.d64", evo_d64, sizeof evo_d64, 0};   /* номер у плагина 4 */
    static uint8_t zzz[sizeof prg];
    memcpy(zzz, prg, sizeof zzz);
    zzz[8] = zzz[9] = 'Z';                                               /* 10 PRINT"ZZ" */
    evo[evo_n++] = (ffile_t){"zzz.prg", zzz, sizeof zzz, 0};            /* номер 5 */
    menu_card = 1; menu_img = 0; rom_discard(); strcpy(menu_path[1], "/");
    K_F11();
    EXPECT(menu_card == 1 && item_is(1, "game.d64") && item_is(3, "zzz.prg"), "карта Evo: game.d64 и zzz.prg в списке");
    while (menu_cursor < 1) K_DOWN();
    while (menu_cursor > 1) K_UP();
    K_ENTER();
    EXPECT(menu_img && !strcmp(plug_game, "game.d64") && !menu_status[0] && !memcmp(rom_data, evo_d64, sizeof d64),
           "game.d64: READ — образ открыт папкой как есть");
    K_UP(); K_ENTER();
    EXPECT(!menu_open && drive_card == 1 && !strcmp(drive_path, "/") && !strcmp(drive_file, "game.d64") && drive_evo_index == 4,
           "образ с карты Evo: записи — в сам game.d64 (папка /, номер 4)");
    memset(disk + d64_off(22, 0), 0x77, 256); regs[0x5D] = 20;
    tick_ms(500);
    { const uint8_t f11[] = {0, 0, 0, 0, 0x78, 0xF0, 0x78}; command(0x71, f11, sizeof f11); }   /* F11 во время записи */
    plug_puts = 0;
    tick_ms(1500);
    int gi = evo_at("game.d64");
    EXPECT(gi == 4 && evo_at("zzz.prg") == 5 && evo[gi].size == sizeof d64 && !memcmp(evo[gi].data, disk, sizeof d64)
           && plug_edits == 1 && plug_puts <= 8 && plug_commits == 1 && !plug_opens && drive_wsaved == 20,
           "счётчик стоит 1,5 с: в game.d64 — только изменённые секторы (до 2 из 342), байт в байт как в SDRAM, запись папки на месте");
    EXPECT(menu_open, "F11, нажатая во время записи на Evo, — меню после неё");
    K_ESC();
    /* порядок передачи: изменены 18/0, 18/1 (каталог диска), 1/0 и 35/16 — последние 256 байт образа, половина сектора 341 */
    disk[d64_off(18, 0) + 4] ^= 0x55; disk[d64_off(18, 1) + 200] ^= 0x55; disk[0] ^= 0x55; disk[d64_off(35, 16) + 255] ^= 0x55;
    regs[0x5D] = 21;
    tick_ms(2500);
    EXPECT(!memcmp(evo[gi].data, disk, sizeof d64) && evo[gi].size == sizeof d64 && plug_seq_n == 4 && plug_seq[0] == 0
           && plug_seq[1] == 341 && plug_seq[2] == 178 && plug_seq[3] == 179,
           "порядок секторов: 0, 341 (половинный, файл не растёт), затем дорожка 18 — 178 и 179");
    {   const unsigned e = plug_edits, p = plug_puts;
        regs[0x5D] = 22;
        tick_ms(2500);
        EXPECT(plug_edits == e && plug_puts == p && drive_wsaved == 22, "игра записала те же байты — на карту ничего не идёт");
    }
    /* плагин 0.24: на SS_EDIT молчит — образ целиком прежним путём, дальше SS_EDIT не пробуется */
    plug_ver = 24;
    plug_puts = plug_commits = 0;
    { const unsigned e = plug_edits;
      memset(disk + d64_off(22, 5), 0x78, 256); regs[0x5D] = 23;
      tick_ms(2500);
      gi = evo_at("game.d64");
      EXPECT(evo_no_edit && plug_edits == e + 1 && gi == 5 && evo_at("zzz.prg") == 4 && evo[gi].size == sizeof d64
             && !memcmp(evo[gi].data, disk, sizeof d64) && plug_puts == 1368 && plug_commits == 1 && plug_commit_size == sizeof d64,
             "плагин 0.24: образ целиком байт в байт (1368 SS_PUT, SS_COMMIT [174848]), запись — в конце папки");
      memset(disk + d64_off(22, 6), 0x79, 256); regs[0x5D] = 24;
      tick_ms(2500);
      gi = evo_at("game.d64");
      EXPECT(plug_edits == e + 1 && plug_commits == 2 && !memcmp(evo[gi].data, disk, sizeof d64), "и дальше — целиком, без нового SS_EDIT"); }
    K_F11();
    EXPECT(menu_open, "F11 — меню");
    {   /* список папки меню — до записи: в нём zzz.prg под номером 5, а у плагина теперь 5 — game.d64 */
        const menu_item_t stale = {"zzz.prg", 0, 5, 0};
        menu_list_moves = evo_moves - 1;                         /* список прочитан до последней записи образа */
        const unsigned lists = plug_lists, reads = plug_reads;
        uint16_t idx = 0;
        EXPECT(menu_list_moves != evo_moves && menu_read_evo(&stale, &idx) && idx == 4 && rom_size == sizeof zzz
               && !memcmp(rom_data, zzz, sizeof zzz) && plug_lists > lists && plug_reads == reads + 1,
               "список меню старше записи образа: zzz.prg (в списке 5) найден по имени, READ 4 — тот самый файл");
    }
    memcpy(want, disk, sizeof want);
    K_BKSP(); K_ENTER();
    EXPECT(menu_img && !memcmp(rom_data, want, sizeof want) && !menu_status[0], "game.d64 снова: с карты Evo — уже с записями");
    K_UP(); K_ENTER();                                           /* вставлен заново: копия для сравнения — с карты */
    evo_no_edit = 0;
    plug_ver = 25;
    drive_shadow_set(rom_data, rom_size);
    /* сбой карты посреди правки: два сектора легли, третий — нет: образ целиком, и до выхода — только целиком */
    {
        const unsigned c = plug_commits;
        memset(disk + d64_off(1, 2), 0x61, 256); memset(disk + d64_off(5, 2), 0x62, 256); memset(disk + d64_off(9, 2), 0x63, 256);
        regs[0x5D] = 30;
        plug_fail_after = 2;
        tick_ms(2500);
        plug_fail_after = -1;
        gi = evo_at("game.d64");
        EXPECT(evo_no_edit && !drive_shadow && plug_seq_n == 2 && plug_commits == c + 1 && evo[gi].size == sizeof d64
               && !memcmp(evo[gi].data, disk, sizeof d64) && drive_wsaved == 30, "сбой карты посреди правки: образ целиком, байт в байт");
        evo_no_edit = 0;
        drive_shadow_set(disk, sizeof d64);
        /* на карте файл другой длины — правка отклонена (5), образ целиком */
        const size_t was = evo[gi].size;
        evo[gi].size = was - 256;
        memset(disk + d64_off(1, 3), 0x64, 256); regs[0x5D] = 31;
        tick_ms(2500);
        gi = evo_at("game.d64");
        EXPECT(!evo_no_edit && drive_shadow && plug_commits == c + 2 && evo[gi].size == was && !memcmp(evo[gi].data, disk, sizeof d64),
               "файл на карте другой длины: правка отклонена, образ целиком");
    }
    /* перед образом появился файл — номер game.d64 сдвинулся (5 -> 6); «игра» плагина — другой файл */
    memmove(&evo[1], &evo[0], sizeof evo[0] * evo_n);
    evo[0] = (ffile_t){"aaa.prg", prg, sizeof prg, 0};
    evo_n++;
    strcpy(plug_game, "jump.PRG");
    evo_game_set("/", "jump.PRG");
    const uint8_t *menu_rom = rom_data;
    memset(disk + d64_off(22, 1), 0x44, 256); regs[0x5D] = 32;
    plug_reads = plug_lists = 0;
    tick_ms(2000);
    gi = evo_at("game.d64");
    EXPECT(gi == 6 && !memcmp(evo[gi].data, disk, sizeof d64) && !strcmp(plug_game, "game.d64") && drive_evo_index == 6
           && plug_reads == 1 && plug_lists == 2, "«игра» плагина другая, номер сдвинулся: образ найден по имени (6), READ, записан сам образ");
    EXPECT(rom_data == menu_rom && menu_img && !memcmp(rom_data, disk, sizeof d64),
           "образ, открытый в меню, не тронут чтением в сторону и получил записи");
    /* плагин 0.23: на SS_GAME молчит — окно один раз, дальше фоновых попыток нет, F11 — строка в меню */
    plug_ver = 23;
    const unsigned opens0 = plug_opens, puts0 = plug_puts;
    memset(disk + d64_off(22, 3), 0x22, 256); regs[0x5D] = 33;
    tick_ms(2000);
    EXPECT(evo_plugin_old && drive_msg_on && !strcmp(drive_why, EVO_OLD_PLUGIN) && plug_opens == opens0 + 1 && plug_puts == puts0,
           "плагин 0.23 молчит на SS_GAME: окно «DISK 8 NOT SAVED: UPDATE VDAC4COR.WMF», образ не передаётся");
    memset(disk + d64_off(22, 4), 0x23, 256); regs[0x5D] = 34;
    tick_ms(20000);
    EXPECT(!drive_msg_on && plug_opens == opens0 + 1, "через 20 с — окна нет, новых попыток записи на Evo нет");
    K_F11();
    EXPECT(menu_open && !strcmp(menu_status, "DISK NOT SAVED: " EVO_OLD_PLUGIN) && plug_opens == opens0 + 1,
           "F11: строка «DISK NOT SAVED: UPDATE VDAC4COR.WMF» без нового запроса плагину");
    K_ESC();
    const unsigned opens = plug_opens;
    drive_leave();
    EXPECT(plug_opens == opens && drive_card < 0, "выход в WC с диском Evo: плагин уже не пишет — запросов нет");
    EXPECT(plug_unknown == 0, "плагину — только LIST, READ, SS_EDIT, SS_GAME, SS_PUT и SS_COMMIT (.sst и SS_READ больше нет)");
    /* порции DMA: до сих пор прошивка была без link_media — только пакеты */
    EXPECT(plug_packets && !plug_parts && !media_calls, "прошивка без link_media: файлы с карты Evo — пакетами");
    c.link_media = h_media;
    evo_rom_wait = 1;
    plug_ver = 25; plug_packets = 0;
    plug_send(d64, sizeof d64);
    EXPECT(rom_ready && plug_packets == 683 && !plug_parts && !memcmp(rom_data, d64, sizeof d64), "плагин 0.25: прежние пакеты");
    plug_ver = 28; plug_packets = 0;
    plug_hurt = 2; plug_lose = 5;
    plug_send(d64, sizeof d64);
    EXPECT(rom_ready && !plug_packets && plug_parts == 22 && plug_refused == 1 && rom_size == sizeof d64 && !memcmp(rom_data, d64, sizeof d64),
           "плагин 0.28: D64 — 22 порции, испорченная послана ещё раз, повтор принятой файл не портит");
    EXPECT(media_calls == 1 && media_range == 0x7A7A, "link_media(7A, 7A) — один раз");
    evo_rom_wait = 0;
    { uint8_t b[16] = {0}; command(0x7A, b, 16); EXPECT(!ans[0], "порция без запроса меню — отказ"); }
    { const uint8_t one = 1; command(0x7A, &one, 1); EXPECT(ans_n == 3 && ans[0] == 1 && !ans[1], "короткая 7A — прежний вопрос экрана ядер"); }
    rom_discard();
    plug_parts = 0;
    K_F11();
    if (menu_img) K_BKSP();                          /* меню помнит открытый раньше образ — назад в папку */
    if (menu_card != 1) K_TAB();
    { unsigned i = 0; while (i < menu_item_n && !item_is(i, "game.d64")) i++; menu_cursor = i; }
    K_ENTER();
    EXPECT(menu_img && plug_parts == 22 && !memcmp(rom_data, evo[evo_at("game.d64")].data, sizeof d64), "меню F11, карта Evo: образ открыт порциями");
    EXPECT(link_refused == 0, "LINK: и в записях дисковода ни одного вызова сверх пределов прошивки");
    printf(fails ? "ОШИБОК: %d\n" : "ВСЁ ВЕРНО\n", fails);
    return fails ? 1 : 0;
}
