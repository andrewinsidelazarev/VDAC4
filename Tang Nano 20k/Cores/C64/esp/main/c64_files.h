/* SPDX-License-Identifier: GPL-3.0-or-later
 * Программы C64 (C64.ELF 0.2, 14.11.2026): файлы .prg, .t64 и .d64 с карты Tang (файловый API прошивки) и с карты
 * Evo (плагин VDAC4 Cores шлёт файл прежними командами 0x77…0x79, как образы MD и NES) — в память C64 мостом SDRAM
 * ядра (LINK 58/59/5A, буфер 0x5000) и запуск.
 *
 * Запуск — как «автостарт» эмуляторов: машина сбрасывается, ESP ждёт приглашения BASIC (READY. в экранной памяти),
 * кладёт программу по её адресу загрузки (первые два байта PRG), ставит указатели конца программы, как LOAD
 * (VARTAB/ARYTAB/STREND $2D…$32 — у программы BASIC с $0801, конец загрузки $AE/$AF), и пишет в буфер клавиатуры
 * KERNAL ($0277, счётчик $C6) RUN и Return — у программы с $0801, иначе SYS <адрес загрузки>.
 *   PRG — сам файл.
 *   T64 (архив лент): заголовок «C64…», записи по 32 байта с 0x40: тип, адрес начала и конца, смещение данных в
 *   файле, имя. Конец у многих архивов записан неверно — длина берётся до следующей записи или конца файла.
 *   D64 (дискета 1541, 35 или 40 дорожек, с байтами ошибок или без): каталог — дорожка 18 с сектора 1 цепочкой;
 *   файл PRG — цепочка секторов (байт 0 — дорожка следующего, 1 — сектор или в последнем — номер последнего байта).
 *   Многофайловые игры догружают части с дисковода: с ядра 0.2 (15.11.2026) у C64 есть 1541 (устройство 8). Его
 *   диск — образ D64 в SDRAM ядра с 100000 (ESP кладёт мостом, LINK 5b — вставлен/вынут); дорожки дисковод берёт
 *   оттуда сам. Запуск программы из D64 вставляет этот образ в дисковод, а $BA (последнее устройство) = 8 —
 *   как после LOAD"…",8: загрузчики игр берут номер дисковода оттуда.
 * Образ (D64, T64 с несколькими файлами) меню показывает папкой: его программы — строками.
 */
#define C64_FILE_MAX (256u * 1024u)
#define NES_ROM_MAX C64_FILE_MAX
#define R_BR_ADDR 0x160u            /* LINK 58: адрес байта пакета */
#define R_BR_CMD  0x164u            /* LINK 59: W {seq, запись[15], слов}; R — выполненный seq */
#define R_BR_STAT 0x168u            /* LINK 5A: {ошибка, занят} */
#define W_BR_BUF  0x5000u           /* LINK 1400: буфер пакета, 64 слова */
#define R_DISK    0x16Cu            /* LINK 5B: {выключен[3], G64[2], защита записи[1], вставлен[0]}; запись — смена */
#define R_DSTAT   0x170u            /* LINK 5C: {блоков [31:16], буфер дорожки изменён[12] (ядро 0.5), блок идёт[11],
                                       светодиод[10], мотор[9], дорожка×2} */
#define R_DWRITES 0x174u            /* LINK 5D (ядро 0.5): записанных дисководом в образ блоков 512 Б [15:0] */
#define DSTAT_BUSY  (1u << 11)
#define DSTAT_DIRTY (1u << 12)
#define DISK_BASE 0x100000u         /* образ диска в SDRAM ядра */
#define DRIVE_READY_MS 1600u       /* после снятия сброса — дисковод прошёл самотест (см. c64_run) */

static uint8_t *rom_data;           /* принятый или прочитанный файл (PSRAM) */
static size_t rom_size, rom_received;
static int rom_ready;
static volatile int evo_rom_wait;   /* меню ждёт файл с карты Evo */

static int sd_available(void)
{
    return core->size >= offsetof(zm_core_t, sd_read) + sizeof core->sd_read && core->sd_list && core->sd_read;
}

static uint16_t rom_crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xffff;
    while (n--) {
        crc ^= (uint16_t)*p++ << 8;
        for (unsigned b = 0; b < 8; ++b) crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}
static uint32_t rom_u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void rom_discard(void)
{
    if (rom_data) core->free(rom_data);
    rom_data = NULL;
    rom_size = rom_received = 0;
    rom_ready = 0;
}

/* --- форматы --- */
enum { F_NONE, F_PRG, F_T64, F_D64 };

static int c64_ext(const char *name)
{
    const size_t n = strlen(name);
    if (n < 5 || name[n - 4] != '.') return F_NONE;
    char e[4];
    for (int i = 0; i < 3; i++) { const char c = name[n - 3 + i]; e[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }
    e[3] = 0;
    return !strcmp(e, "prg") ? F_PRG : !strcmp(e, "t64") ? F_T64 : !strcmp(e, "d64") ? F_D64 : F_NONE;
}

static int d64_tracks(size_t size)
{
    if (size == 174848 || size == 175531) return 35;
    if (size == 196608 || size == 197376) return 40;
    return 0;
}

/* формат по содержимому (файл с карты Evo приходит без имени) */
static int c64_kind(const uint8_t *d, size_t n)
{
    if (d64_tracks(n)) return F_D64;
    if (n >= 64 && d[0] == 'C' && d[1] == '6' && d[2] == '4') return F_T64;
    if (n >= 3 && n <= 0x10000u + 2u) return F_PRG;
    return F_NONE;
}

static const char *rom_check(const uint8_t *d, size_t n)
{
    return c64_kind(d, n) == F_NONE ? "NOT A C64 PROGRAM (PRG, T64, D64)" : NULL;
}

/* PETSCII имени (до 16 знаков, D64 — до A0) -> ASCII для окна меню */
static void petscii_name(char *out, const uint8_t *p, unsigned n)
{
    unsigned k = 0;
    for (unsigned i = 0; i < n && p[i] != 0xA0; i++) {
        unsigned c = p[i];
        if (c >= 0xC1 && c <= 0xDA) c -= 0x80;            /* заглавные второй половины */
        else if (c >= 0x61 && c <= 0x7A) c -= 0x20;
        if (c < 0x20 || c > 0x5F) c = '?';
        out[k++] = (char)c;
    }
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
    if (!k) strcpy(out, "?");
}

/* PETSCII -> экранный код C64 (первый набор: прописные и графика — как каталог на экране C64 после включения).
   Управляющие коды в именах не бывают — «?». Меню ядра 0.3+ рисует имена этими кодами шрифтом C64. */
static uint8_t pet_screen(uint8_t c)
{
    if (c < 0x20 || (c >= 0x80 && c < 0xA0)) return 0x3F;
    if (c < 0x40) return c;                          /* пробел, цифры, знаки — те же коды */
    if (c < 0x60) return (uint8_t)(c - 0x40);        /* @, буквы, [ £ ] ↑ ← */
    if (c < 0x80) return (uint8_t)(c - 0x20);        /* 60–7F — как C0–DF: графика */
    if (c < 0xC0) return (uint8_t)(c - 0x40);        /* A0–BF: графика 60–7F */
    if (c < 0xFF) return (uint8_t)(c - 0x80);        /* C0–DF: графика 40–5F, E0–FE: 60–7E */
    return 0x5E;                                     /* FF — π */
}

/* программы образа: имя (ASCII — для журнала и строки состояния; PETSCII как есть — для строки шрифтом C64),
   блоков (D64) или байт (T64), где взять */
#define IMG_MAX 144
typedef struct {
    char name[24];
    uint8_t pet[16], pet_n;
    uint32_t size;
    uint16_t a, b;                                   /* D64: дорожка/сектор; T64: номер записи */
} img_entry_t;
static img_entry_t img_list[IMG_MAX];
static unsigned img_n;

static size_t d64_off(unsigned t, unsigned s)
{
    static const uint8_t spt[41] = {0, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 19, 19, 19, 19,
                                    19, 19, 19, 18, 18, 18, 18, 18, 18, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17};
    size_t off = 0;
    for (unsigned i = 1; i < t; i++) off += (size_t)spt[i] * 256u;
    return off + (size_t)s * 256u;
}
/* имя PETSCII как есть: D64 — до A0, T64 — без пробелов в конце */
static void img_pet(img_entry_t *it, const uint8_t *p)
{
    unsigned k = 0;
    while (k < 16 && p[k] != 0xA0) { it->pet[k] = p[k]; k++; }
    while (k && it->pet[k - 1] == 0x20) k--;
    it->pet_n = (uint8_t)k;
}
static int d64_ok(unsigned t, unsigned s, unsigned tracks)
{
    static const uint8_t spt[41] = {0, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 19, 19, 19, 19,
                                    19, 19, 19, 18, 18, 18, 18, 18, 18, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17};
    return t >= 1 && t <= tracks && s < spt[t];
}

/* каталог образа в img_list; 0 — не разобрать */
static int img_scan(const uint8_t *d, size_t n)
{
    img_n = 0;
    const int kind = c64_kind(d, n);
    if (kind == F_D64) {
        const unsigned tracks = (unsigned)d64_tracks(n);
        unsigned t = 18, s = 1, guard = 0;
        while (t && d64_ok(t, s, tracks) && guard++ < 40) {
            const uint8_t *sec = d + d64_off(t, s);
            for (unsigned e = 0; e < 8 && img_n < IMG_MAX; e++) {
                const uint8_t *en = sec + 32 * e;
                if ((en[2] & 0x07) != 2 || !(en[2] & 0x80)) continue;   /* только закрытые PRG */
                img_entry_t *it = &img_list[img_n++];
                petscii_name(it->name, en + 5, 16);
                img_pet(it, en + 5);
                it->size = (uint32_t)(en[30] | en[31] << 8) * 254u;
                it->a = en[3];
                it->b = en[4];
            }
            t = sec[0];
            s = sec[1];
        }
        return 1;
    }
    if (kind == F_T64) {
        const unsigned max = d[0x22] | d[0x23] << 8;
        for (unsigned i = 0; i < max && i < IMG_MAX && 0x40u + 32u * (i + 1) <= n; i++) {
            const uint8_t *en = d + 0x40 + 32 * i;
            const uint32_t off = rom_u32(en + 8);
            if (en[0] != 1 || off < 0x40 || off >= n) continue;
            img_entry_t *it = &img_list[img_n++];
            petscii_name(it->name, en + 16, 16);
            img_pet(it, en + 16);
            it->a = (uint16_t)i;
            it->b = 0;
            it->size = 0;
        }
        return img_n > 0;
    }
    return 0;
}

/* программа: адрес загрузки и данные в *out (PSRAM, освободить); 0 — нет */
static int img_extract(const uint8_t *d, size_t n, unsigned idx, uint8_t **out, size_t *len, uint16_t *load)
{
    *out = NULL;
    const int kind = c64_kind(d, n);
    if (kind == F_PRG) {
        *load = (uint16_t)(d[0] | d[1] << 8);
        *len = n - 2;
        *out = core->alloc(*len ? *len : 1, ZM_MEM_PSRAM);
        if (!*out) return 0;
        memcpy(*out, d + 2, *len);
        return 1;
    }
    if (idx >= img_n) return 0;
    if (kind == F_D64) {
        const unsigned tracks = (unsigned)d64_tracks(n);
        uint8_t *buf = core->alloc(0x10002u, ZM_MEM_PSRAM);
        if (!buf) return 0;
        size_t k = 0;
        unsigned t = img_list[idx].a, s = img_list[idx].b, guard = 0;
        while (d64_ok(t, s, tracks) && guard++ < 683) {
            const uint8_t *sec = d + d64_off(t, s);
            const unsigned last = sec[0] ? 255u : sec[1];
            for (unsigned i = 2; i <= last && k < 0x10002u; i++) buf[k++] = sec[i];
            if (!sec[0]) break;
            t = sec[0];
            s = sec[1];
        }
        if (k < 3) { core->free(buf); return 0; }
        *load = (uint16_t)(buf[0] | buf[1] << 8);
        *len = k - 2;
        memmove(buf, buf + 2, *len);
        *out = buf;
        return 1;
    }
    if (kind == F_T64) {
        const uint8_t *en = d + 0x40 + 32 * img_list[idx].a;
        const uint16_t start = (uint16_t)(en[2] | en[3] << 8), end = (uint16_t)(en[4] | en[5] << 8);
        const uint32_t off = rom_u32(en + 8);
        /* длина: до ближайшего смещения следующей записи или конца файла; указанная — если она не больше */
        uint32_t lim = (uint32_t)n;
        const unsigned max = d[0x22] | d[0x23] << 8;
        for (unsigned i = 0; i < max && 0x40u + 32u * (i + 1) <= n; i++) {
            const uint32_t o = rom_u32(d + 0x40 + 32 * i + 8);
            if (d[0x40 + 32 * i] == 1 && o > off && o < lim) lim = o;
        }
        uint32_t len_t = lim - off;
        if (end > start && (uint32_t)(end - start) <= len_t) len_t = end - start;
        if (len_t > 0x10000u - start) len_t = 0x10000u - start;
        *out = core->alloc(len_t ? len_t : 1, ZM_MEM_PSRAM);
        if (!*out) return 0;
        memcpy(*out, d + off, len_t);
        *len = len_t;
        *load = start;
        return 1;
    }
    return 0;
}

/* C64.ELF 0.12: порции DMA до 8 КБ вместо пакетов по 512 байт (плагин VDAC4 Cores 0.28, прошивка ESP 0.1.121+, ABI 1.13).
   Пакет — это чтение сектора, CRC16 на Z80, отправка и ожидание ответа: около 16 мс, образ D64 — 5,5 с.
   Порция — одно чтение 16 секторов и одна передача DMA. Ответ на 0x77 — шесть байт: последний — «порции
   можно»; плагин старше 0.28 его не смотрит и шлёт пакеты. Порция: 0x7A [смещение LE32][XOR данных][данные];
   суммы канала у неё нет, поэтому XOR. Ответ 0xFA такой же, как у пакета; ноль — плагин шлёт порцию ещё раз. */
static int rom_raw_ok(void)
{
    static int allowed;                           /* разрешение прошивка снимет сама при выгрузке слоя */
    if (!allowed)
        allowed = core->size >= offsetof(zm_core_t, link_media) + sizeof core->link_media &&
                  core->link_media && core->link_media(0x7a, 0x7a) == ZM_OK;
    return allowed;
}

/* Кусок файла по порядку. Повтор уже принятого куска — тоже «да»: у плагина потерялся ответ. */
static int rom_part(size_t at, const uint8_t *data, size_t count)
{
    if (at > rom_received || count > rom_size - at) return 0;
    if (at < rom_received) return count <= rom_received - at && !memcmp(rom_data + at, data, count);
    memcpy(rom_data + at, data, count);
    rom_received += count;
    return 1;
}

/* --- приём файла от плагина (карта Evo): 0x77 [размер], 0x78 [смещение][данные][CRC16] или порции 0x7A, 0x79 --- */
static int rom_receive(uint8_t cmd, const uint8_t *p, uint16_t n)
{
    uint8_t reply[6] = {0};
    const uint16_t reply_n = cmd == 0x77 ? 6 : 5;
    if (!evo_rom_wait) { core->reply(cmd | 0x80, reply, reply_n); return ZM_OK; }
    core->mutex_lock(lock);
    alive_ms = core->millis();
    core->mutex_unlock(lock);
    if (cmd == 0x77 && n == 4) {
        const uint32_t size = rom_u32(p);
        if (size >= 3 && size <= C64_FILE_MAX) {
            rom_discard();
            rom_data = core->alloc(size, ZM_MEM_PSRAM);
            if (rom_data) { rom_size = size; error_text[0] = 0; reply[0] = 1; reply[5] = (uint8_t)rom_raw_ok(); }
            else strcpy(error_text, "NOT ENOUGH PSRAM FOR THE FILE");
        } else strcpy(error_text, "FILE TOO BIG FOR C64");
    } else if (cmd == 0x78 && n > 6 && n <= 518 && rom_data && !rom_ready) {
        const size_t at = rom_u32(p), count = n - 6u;
        const uint16_t expected = (uint16_t)p[n - 2] | (uint16_t)p[n - 1] << 8;
        if (rom_crc16(p, n - 2) == expected) reply[0] = (uint8_t)rom_part(at, p + 4, count);
    } else if (cmd == 0x7a && n > 5 && rom_data && !rom_ready) {
        uint8_t x = p[4];
        for (size_t i = 5; i < n; i++) x ^= p[i];
        if (!x) reply[0] = (uint8_t)rom_part(rom_u32(p), p + 5, n - 5u);
    } else if (cmd == 0x79 && n == 0 && rom_data && rom_received == rom_size) {
        const char *error = rom_check(rom_data, rom_size);
        if (error) strcpy(error_text, error);
        else { rom_ready = 1; reply[0] = 1; }
    }
    wr32(reply + 1, (uint32_t)rom_received);
    core->reply(cmd | 0x80, reply, reply_n);
    return ZM_OK;
}

/* файл с карты Tang целиком; 0 — нет (текст — в error_text) */
static int rom_read_sd(const char *path)
{
    rom_discard();
    error_text[0] = 0;
    const int r = core->sd_read(path, &rom_data, &rom_size, C64_FILE_MAX, &running);
    if (r != ZM_OK) {
        strcpy(error_text, r == ZM_NO_MEMORY ? "NOT ENOUGH PSRAM FOR THE FILE" :
                           r == ZM_NOT_FOUND ? "FILE NOT FOUND" : r == ZM_BUSY ? "TANG SD IS BUSY, TRY AGAIN" :
                           "CANNOT READ THE FILE FROM TANG SD");
        rom_data = NULL;
        rom_size = 0;
        return 0;
    }
    const char *e = rom_check(rom_data, rom_size);
    if (e) { strcpy(error_text, e); rom_discard(); return 0; }
    rom_received = rom_size;
    rom_ready = 1;
    return 1;
}

/* --- мост SDRAM: ОЗУ C64 — байты 0x0000…0xFFFF --- */
/* Прошивка ESP передаёт за один вызов LINK не больше 16 слов (module_app.cpp: coreLinkRead/coreLinkWrite,
   count <= 16; больше — ZM_ERROR). Буфер пакета — до 64 слов, поэтому он идёт кусками по 16 (15.11.2026:
   на плате 0.2 писала 64 слова разом, и первая же запись давала «SDRAM BRIDGE: WRITE FAILED»). */
#define LINK_MAX_WORDS 16u
static int br_buf(uint32_t *w, unsigned n, int write)
{
    for (unsigned i = 0; i < n; i += LINK_MAX_WORDS) {
        const unsigned c = n - i > LINK_MAX_WORDS ? LINK_MAX_WORDS : n - i;
        const int r = write ? core->link_write(W_BR_BUF + 4u * i, w + i, c) : core->link_read(W_BR_BUF + 4u * i, w + i, c);
        if (r != ZM_OK) return 0;
    }
    return 1;
}
static int br_packet(uint32_t addr, uint32_t *w, unsigned n, int write)
{
    uint32_t v = 0, st = 0;
    if (n == 0 || n > 64) return 0;
    if (write && !br_buf(w, n, 1)) return 0;
    if (link_rd(R_BR_CMD, &v) != ZM_OK) return 0;
    const uint32_t seq = (v + 1) & 0xFFFFu;
    if (link_wr(R_BR_ADDR, addr) != ZM_OK || link_wr(R_BR_CMD, seq << 16 | (write ? 0x8000u : 0u) | n) != ZM_OK) return 0;
    for (int k = 0; k < 200; k++) {                 /* байт за такт C64 — пакет за ~0,3 мс */
        if (link_rd(R_BR_CMD, &v) == ZM_OK && (v & 0xFFFFu) == seq && link_rd(R_BR_STAT, &st) == ZM_OK && !(st & 1)) {
            if (st & 2) return 0;
            return write || br_buf(w, n, 0);
        }
        if (k > 4) core->delay(1);
    }
    return 0;
}

/* байты в ОЗУ C64 с любого адреса: края — чтением и записью слова */
static int c64_poke(uint32_t addr, const uint8_t *p, size_t len, void (*progress)(size_t, size_t))
{
    static uint32_t w[64];
    size_t done = 0;
    while (done < len) {
        const uint32_t a = (uint32_t)(addr + done);
        const uint32_t a0 = a & ~3u, pre = a & 3u;
        size_t room = 256 - pre;
        if (room > len - done) room = len - done;
        const unsigned words = (unsigned)((pre + room + 3) / 4);
        if ((pre || ((pre + room) & 3)) && !br_packet(a0, w, words, 0)) return 0;   /* края слова — сохранить */
        uint8_t *b = (uint8_t *)w;
        for (size_t i = 0; i < room; i++) b[pre + i] = p[done + i];
        if (!br_packet(a0, w, words, 1)) return 0;
        done += room;
        if (progress) progress(done, len);
    }
    return 1;
}
static int c64_peek(uint32_t addr, uint8_t *p, size_t len)
{
    static uint32_t w[64];
    size_t done = 0;
    while (done < len) {
        const size_t room = len - done > 256 ? 256 : len - done;
        if (!br_packet((uint32_t)(addr + done), w, (unsigned)((room + 3) / 4), 0)) return 0;
        memcpy(p + done, w, room);
        done += room;
    }
    return 1;
}

/* --- дисковод 1541: образ D64 в SDRAM ядра; записи дисковода — на карту, в тот же образ (0.10, c64_save.h) --- */
static char drive_name[64];          /* имя вставленного образа; пусто — дисковод пуст */
static int drive_card = -1;          /* откуда образ: 0 — Tang, 1 — Evo; -1 — записи не сохраняются (ядро старше 0.5) */
static char drive_path[512];         /* Tang — путь файла; Evo — папка образа */
static char drive_file[256];         /* имя образа в каталоге (Evo — как его отдаёт LIST плагина) */
static uint16_t drive_evo_index;     /* Evo — номер записи в каталоге плагина (READ); после записи образа — подсказка */
static size_t drive_size;
static uint16_t drive_wsaved, drive_wlast;   /* LINK 5D: уже на карте и последнее увиденное */
static uint32_t drive_wtime, drive_retry_at;
static int drive_discard;            /* сбой записи показан: повтор смены диска идёт без сохранения */
static const char *drive_why = "";   /* причина сбоя записи на карту, до 24 знаков */
static void (*drive_progress)(size_t, size_t);
static int drive_release(void);      /* c64_save.h: записи — на карту перед сменой/выниманием диска */
static int drive_flush(void);
static int drive_unsaved(void);
/* Образ, каким он лежит на карте Evo (0.11): с ним сравнивается образ дисковода, и на карту идут только отличия.
   NULL — копии нет (не хватило PSRAM либо правка на карте оборвалась): образ пишется целиком. */
static uint8_t *drive_shadow;
static void drive_shadow_set(const uint8_t *img, size_t size)
{
    if (drive_shadow) core->free(drive_shadow);
    drive_shadow = img ? core->alloc(size, ZM_MEM_PSRAM) : NULL;
    if (drive_shadow) memcpy(drive_shadow, img, size);
}

/* Перед сбросом машины: сброс дисковода (он идёт вместе с C64) потерял бы изменённый буфер дорожки, ещё не
   записанный в образ, — подождать, пока c1541_sd его запишет (до 2 с; у ядра старше 0.5 бита 12 нет). */
static void drive_settle(void)
{
    if (!drive_name[0]) return;
    uint32_t st = 0;
    const uint32_t start = core->millis();
    while (running && core->millis() - start < 2000u && link_rd(R_DSTAT, &st) == ZM_OK && (st & (DSTAT_BUSY | DSTAT_DIRTY)))
        core->delay(20);
}

static void c64_restart(void);

/* ждать приглашения BASIC после сброса: «READY.» в экранной памяти ($0400, 1000 байт) */
static int c64_wait_ready(uint32_t timeout_ms)
{
    static const uint8_t ready[6] = {0x12, 0x05, 0x01, 0x04, 0x19, 0x2E};
    static uint8_t scr[1000];
    const uint32_t start = core->millis();
    core->delay(500);
    while (running && core->millis() - start < timeout_ms) {
        if (c64_peek(0x0400, scr, sizeof scr))
            for (unsigned i = 0; i + 6 <= sizeof scr; i++)
                if (!memcmp(scr + i, ready, 6)) { core->delay(60); return 1; }
        core->delay(100);
    }
    return 0;
}

/* Программа в ОЗУ C64 и запуск. text — что набрать (RUN или SYS), в *how. 0 — сбой (error_text). */
static int c64_run(const uint8_t *data, size_t len, uint16_t load, void (*progress)(size_t, size_t), char *how, size_t cap)
{
    if ((uint32_t)load + len > 0x10000u) len = 0x10000u - load;
    /* Сброс. Тест ОЗУ KERNAL (RAMTAS) возвращает прежние байты, и «READY.» прошлого сеанса держался бы в
       экранной памяти до очистки экрана — экран стирается, пока машина держится в сбросе (мост работает и тогда). */
    static uint8_t blank[1000];
    memset(blank, 0x20, sizeof blank);
    drive_settle();
    link_wr(R_CTRL, c64_ctrl(0));
    if (!c64_poke(0x0400, blank, sizeof blank, NULL)) { strcpy(error_text, "SDRAM BRIDGE: WRITE FAILED"); return 0; }
    c64_restart();
    const uint32_t restarted = core->millis();
    if (!c64_wait_ready(6000)) { strcpy(error_text, "C64 DID NOT REACH READY AFTER RESET"); return 0; }
    if (!c64_poke(load, data, len, progress)) { strcpy(error_text, "SDRAM BRIDGE: WRITE FAILED"); return 0; }
    const uint32_t end = (uint32_t)load + (uint32_t)len;
    const uint8_t el = (uint8_t)end, eh = (uint8_t)(end >> 8);
    const uint8_t endp[2] = {el, eh}, dev = 8;
    if (!c64_poke(0xAE, endp, 2, NULL) || !c64_poke(0xBA, &dev, 1, NULL)) {   /* $BA: устройство 8, как после LOAD */
        strcpy(error_text, "SDRAM BRIDGE: WRITE FAILED");
        return 0;
    }
    char text[12];
    if (load == 0x0801) {
        const uint8_t ptr[6] = {el, eh, el, eh, el, eh};             /* VARTAB, ARYTAB, STREND */
        if (!c64_poke(0x2D, ptr, 6, NULL)) { strcpy(error_text, "SDRAM BRIDGE: WRITE FAILED"); return 0; }
        strcpy(text, "RUN");
    } else snprintf(text, sizeof text, "SYS%u", (unsigned)load);
    snprintf(how, cap, "%s", text);
    uint8_t keys[10];
    size_t k = strlen(text);
    memcpy(keys, text, k);
    keys[k++] = 13;
    const uint8_t count = (uint8_t)k;
    /* Дисковод 1541 сбрасывается вместе с C64 (линия RESET шины IEC) и около секунды проходит самотест ПЗУ и ОЗУ, а
       C64 с DolphinDOS (тест ОЗУ только $8000–$9FFF) пишет READY. уже через ~0,5 с. Программа, набранная сразу, на
       плате начинала обмен с дисководом (LISTEN — линия ATN) посреди его самотеста. Дисковод в это время держит DATA
       («занят»), C64 видит «устройство есть» и ждёт, а DOS в конце инициализации сбрасывает флаг ATN (VIA1 CA1,
       $EB34) — фронт ATN потерян, обслуживания нет, аппаратный ответ на ATN держит DATA вечно: зависание на «RUN»
       (Next Level, 15.11.2026; на плате — C64 в цикле KERNAL $ED5A, дисковод стоит, мотор выключен). RUN — не
       раньше, чем дисковод готов: самотест ~1,0 с и стоянки кадра ~5 %, с запасом 1,6 с от снятия сброса. */
    if ((core_version & 0xFFFFu) >= 2u)
        while (running && core->millis() - restarted < DRIVE_READY_MS) core->delay(20);
    if (!c64_poke(0x0277, keys, k, NULL) || !c64_poke(0xC6, &count, 1, NULL)) {
        strcpy(error_text, "SDRAM BRIDGE: WRITE FAILED");
        return 0;
    }
    return 1;
}

/* вынуть без сохранения: записи прежнего диска уже на карте или от них отказались (drive_release) */
static void drive_eject(void)
{
    link_wr(R_DISK, 0);
    drive_name[0] = 0;
    drive_card = -1;
}

/* Вставить образ: записи прежнего диска — на карту (drive_release), вынуть его (дисковод перестаёт читать), образ
   мостом в SDRAM, вставить — дисковод видит смену диска (датчик защиты записи мигает, как при смене дискеты), и
   дорожка 18 читается заново. card/path/index — откуда образ (0 — Tang: path — файл; 1 — Evo: path — папка, index —
   номер записи у плагина; -1 — не сохранять): туда c64_save.h пишет записи дисковода (ядро 0.5+). */
static int drive_insert(const uint8_t *img, size_t size, const char *name, void (*progress)(size_t, size_t),
                        int card, const char *path, uint16_t index)
{
    if (!d64_tracks(size)) { strcpy(error_text, "NOT A D64 DISK IMAGE"); return 0; }
    if ((core_version & 0xFFFFu) < 2u) { strcpy(error_text, "CORE 0.1 HAS NO DRIVE: PUT NEW C64.BIN TO /CORES"); return 0; }
    if (!drive_release()) return 0;
    drive_eject();
    if (!c64_poke(DISK_BASE, img, size, progress)) { strcpy(error_text, "SDRAM BRIDGE: WRITE FAILED"); return 0; }
    if (link_wr(R_DISK, 1) != ZM_OK) { strcpy(error_text, "LINK: DRIVE 8 DID NOT ANSWER"); return 0; }
    snprintf(drive_name, sizeof drive_name, "%.63s", name);
    if (card >= 0 && path && (core_version & 0xFFFFu) >= 5u && (card == 1 || core->sd_write)) {
        uint32_t w = 0;
        link_rd(R_DWRITES, &w);
        drive_card = card;
        snprintf(drive_path, sizeof drive_path, "%s", path);
        snprintf(drive_file, sizeof drive_file, "%s", name);
        drive_evo_index = index;
        drive_size = size;
        drive_wsaved = drive_wlast = (uint16_t)w;
        drive_wtime = core->millis();
        drive_retry_at = 0;
        drive_discard = 0;
        drive_shadow_set(card == 1 ? img : NULL, size);
    }
    core->log("c64: drive 8: %s, %u bytes, writes %s", name, (unsigned)size,
              drive_card == 0 ? "to Tang SD" : drive_card == 1 ? "to Evo SD" : "not saved");
    return 1;
}
