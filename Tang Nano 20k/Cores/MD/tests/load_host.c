/* SPDX-License-Identifier: GPL-3.0-or-later
 * Загрузка ROM с карты Evo на ПК (MD.ELF 1.8, 24.12.2026): настоящий app.c — меню F1 (game_menu.h), приём файла
 * (rom_source.h), передача в ядро (md_loader.h) — с поддельной прошивкой. LINK — регистры и мост SDRAM (md_link.sv):
 * пакет исполняется сразу, пределы вызова те же, что у прошивки (1…16 слов, адрес кратен 4). Плагин VDAC4 Cores
 * отвечает, пока слой ждёт (delay): READ по номеру, файл — пакетами 0x78 по 512 байт или порциями 0x7A по 8 КБ,
 * если их разрешил шестой байт ответа на 0x77; три отказа подряд — передача брошена, как у настоящего.
 * Проверки: старая прошивка и старый плагин — пакеты; новые оба — порции; испорченная порция идёт ещё раз, повтор
 * принятой (потерян ответ) не портит файл; чужой образ отвергнут на первой порции; .smd; .sst (без проверки
 * заголовка); ROM в SDRAM — слово в слово, сбой чтения обратно — отказ; CRC32 таблицей = CRC32 по биту.
 * Запуск слоя при тесной внутренней памяти ESP (1.9): куча из свободных кусков, движок звука и стеки — как у прошивки.
 * Запуск: python run_load.py. */
#define MD_APP_HOST_TEST
#include <stdarg.h>
#include <stdlib.h>
#include "../esp/main/app.c"

static int fails;
#define EXPECT(c, t) do { if (c) printf("верно: %s\n", t); else { printf("ОШИБКА (строка %d): %s\n", __LINE__, t); fails++; } } while (0)

/* --- синтез звука здесь не нужен --- */
static void *(*ym_alloc)(size_t);
void md_snd_set_alloc(void *(*a)(size_t), void (*r)(void *)) { ym_alloc = a; (void)r; }
size_t md_snd_size(void) { return 16912; }                     /* журнал платы: engine 16912 B */
void md_snd_init(void *m) { (void)m; for (int i = 0; i < 60; i++) ym_alloc(68); }      /* ymfm 4080 B */
void md_snd_reset(void *m) { (void)m; }
int md_snd_block_begin(void *m, const md_snd_write_t *w, unsigned nw, unsigned n) { (void)m; (void)w; (void)nw; (void)n; return 1; }
void md_snd_render_half(void *m, int h) { (void)m; (void)h; }
void md_snd_mix(void *m, float *o, float g) { (void)m; (void)o; (void)g; }
unsigned md_snd_split(const void *m, unsigned *mv) { (void)m; if (mv) *mv = 0; return 3; }
void md_snd_test_split(void *m, int on) { (void)m; (void)on; }
void md_snd_cycles(const void *m, uint32_t *a, uint32_t *b) { (void)m; *a = *b = 0; }
void md_snd_parts(const void *m, uint32_t p[5], int *h) { (void)m; memset(p, 0, 20); *h = 0; }
size_t md_snd_save(void *m, uint8_t *b, size_t c) { (void)m; (void)b; (void)c; return 0; }
int md_snd_load(void *m, const uint8_t *b, size_t n) { (void)m; (void)b; (void)n; return 1; }
void md_snd_bench(void *m, uint32_t o[12]) { (void)m; memset(o, 0, 48); }
void md_cpu_bench(void *m, uint32_t o[6], uint32_t (*ms)(void)) { (void)m; (void)ms; memset(o, 0, 24); }

/* --- LINK: регистры и мост SDRAM --- */
static uint32_t regs[0x4000], sdram[0x800000 / 4];
static unsigned link_refused, bridge_packets;
static int spoil_read;                          /* сбой памяти: слово 5000 читается с другим битом */
static int link_bad(uint32_t a, uint32_t n) { if ((a & 3) || !n || n > 16 || a / 4 + n > 0x4000) { link_refused++; return 1; } return 0; }
static int h_read(uint32_t a, uint32_t *w, uint32_t n)
{
    if (link_bad(a, n)) return ZM_ERROR;
    for (uint32_t i = 0; i < n; i++) w[i] = a == R_BR_CMD ? regs[a / 4] >> 16 : regs[a / 4 + i];
    return ZM_OK;
}
static int h_write(uint32_t a, const uint32_t *w, uint32_t n)
{
    if (link_bad(a, n)) return ZM_ERROR;
    for (uint32_t i = 0; i < n; i++) regs[a / 4 + i] = w[i];
    if (a == R_BR_CMD) {
        const uint32_t cnt = w[0] & 0x7F, at = regs[R_BR_ADDR / 4];
        bridge_packets++;
        if (!cnt || cnt > 64 || at + cnt > sizeof sdram / 4) { regs[R_BR_STAT / 4] = 2; return ZM_OK; }
        for (uint32_t i = 0; i < cnt; i++) {
            if (w[0] & 0x8000) sdram[at + i] = regs[W_BR_BUF / 4 + i];
            else regs[W_BR_BUF / 4 + i] = sdram[at + i] ^ (spoil_read && at + i == 5000 ? 0x100u : 0);
        }
    }
    return ZM_OK;
}

/* --- плагин VDAC4 Cores --- */
static const uint8_t *file; static size_t file_size;
static int plug_ver, hurt, lose;               /* hurt — испортить порцию с этим номером, lose — потерять её ответ */
static unsigned packets, parts, refusals;
static uint8_t ans[16]; static unsigned ans_n;
static int h_reply(uint8_t r, const void *d, uint16_t n) { (void)r; ans_n = n; memcpy(ans, d, n < sizeof ans ? n : sizeof ans); return ZM_OK; }
static int plug_send(void)
{
    static uint8_t b[5 + 8192];
    packets = parts = refusals = 0;
    wr32(b, (uint32_t)file_size);
    command(0x77, b, 4);
    if (ans[0] != 1) return 0;
    const int raw = plug_ver >= 28 && ans_n >= 6 && ans[5] == 1;
    size_t at = 0;
    unsigned bad = 0;
    while (at < file_size) {
        const size_t max = raw ? 8192 : 512, c = file_size - at < max ? file_size - at : max;
        wr32(b, (uint32_t)at);
        if (raw) {
            uint8_t x = 0;
            for (size_t i = 0; i < c; i++) x ^= b[5 + i] = file[at + i];
            b[4] = x;
            if ((int)parts == hurt) { b[5 + c / 2] ^= 0x10; hurt = -1; }
            command(0x7a, b, (uint16_t)(5 + c));
            if (!ans[0]) { refusals++; if (++bad == 3) return 0; continue; }
            if ((int)parts == lose) { lose = -1; continue; }              /* ответ потерян — та же порция ещё раз */
            parts++;
        } else {
            memcpy(b + 4, file + at, c);
            const uint16_t s = rom_crc16(b, 4 + c);
            b[4 + c] = (uint8_t)s; b[5 + c] = (uint8_t)(s >> 8);
            command(0x78, b, (uint16_t)(6 + c));
            if (!ans[0]) { refusals++; if (++bad == 3) return 0; continue; }
            packets++;
        }
        bad = 0;
        at += c;
        if (rom_u32(ans + 1) != at) return 0;
    }
    command(0x79, NULL, 0);
    return ans[0];
}
static void plugin_serve(void)
{
    if (!evo_req_pending || evo_req[0] != EVO_READ) return;
    evo_req_pending = 0;
    if (!plug_send()) { const uint8_t e = 4; command(0x6F, &e, 1); }
}

/* --- остальная прошивка --- */
static uint32_t ms;
static unsigned media_calls, media_range;
static uint32_t h_millis(void) { return ms; }
static void h_delay(uint32_t d) { ms += d ? d : 1; plugin_serve(); }
static void h_log(const char *f, ...) { va_list a; va_start(a, f); printf("  "); vprintf(f, a); va_end(a); printf("\n"); }
static void h_lock(void *m) { (void)m; }
static void h_give(void *s) { (void)s; }
/* Внутренняя память ESP — свободные куски; берётся меньший из подходящих. heap_n = 0 — памяти вдоволь. */
static uint32_t heap[64];
static unsigned heap_n, engine_int, ym_int;
static int heap_take(uint32_t n)
{
    int best = -1;
    if (!heap_n) return 1;
    n = (n + 7) & ~3u;                                           /* служебное слово кучи */
    for (unsigned i = 0; i < heap_n; i++) if (heap[i] >= n && (best < 0 || heap[i] < heap[best])) best = (int)i;
    if (best < 0) return 0;
    heap[best] -= n;
    return 1;
}
static void *h_alloc(size_t n, uint32_t caps)
{
    if (caps & ZM_MEM_INTERNAL) {
        if (!heap_take((uint32_t)n + 16)) return NULL;           /* 16 — заголовок блока прошивки */
        if (n > 10000) engine_int++; else ym_int++;
    }
    return calloc(1, n);
}
static void h_free(void *p) { free(p); }

/* task_start прошивки 0.1.197: TCB всегда внутри, стек — внутри или по флагам в PSRAM */
static struct { zm_task_fn fn; uint32_t stack; int psram; } tasks[8];
static unsigned tasks_n, task_calls;
static int h_task(zm_task_fn fn, void *arg, uint32_t stack, uint8_t prio, int8_t cpu)
{
    (void)arg; (void)prio; (void)cpu;
    const int first = !!(stack & ZM_TASK_STACK_PSRAM_FIRST), may = first || (stack & ZM_TASK_STACK_PSRAM);
    task_calls++;
    if (core->abi_minor < 18 && (first || (core->abi_minor < 12 && may))) return ZM_NO_MEMORY;    /* бита не знает: размер чудовищный */
    stack &= ~(ZM_TASK_STACK_PSRAM | ZM_TASK_STACK_PSRAM_FIRST);
    uint32_t was[64];
    memcpy(was, heap, sizeof was);
    int in = !first && heap_take(stack) && heap_take(360);
    if (!in) { memcpy(heap, was, sizeof was); if (!may || !heap_take(360)) { memcpy(heap, was, sizeof was); return ZM_NO_MEMORY; } }
    tasks[tasks_n].fn = fn; tasks[tasks_n].stack = stack; tasks[tasks_n++].psram = !in;
    return ZM_OK;
}
static int made[2];
static void *h_sync(void) { return made; }
/* Порядок запуска 1.8 на той же куче: движок (или PSRAM), ymfm, стеки 8 + 6 + 4 КБ — только внутри */
static int start_18(void)
{
    heap_take(16912 + 16);
    for (int i = 0; i < 60; i++) heap_take(68 + 16);
    return heap_take(8192) && heap_take(360) && heap_take(6144) && heap_take(360) && heap_take(4096) && heap_take(360);
}
static void quiet(const char *f, ...) { (void)f; }
static int start_on(const uint32_t *blocks, unsigned n)
{
    memcpy(heap, blocks, n * 4); heap_n = n;
    tasks_n = task_calls = engine_int = ym_int = 0;
    return start(core);
}
#define SND_INSIDE (engine_int == 1 && ym_int == 60 && tasks_n == 3 && !tasks[1].psram && !tasks[2].psram)
static int h_media(uint8_t a, uint8_t b) { media_calls++; media_range = a << 8 | b; return ZM_OK; }

/* CRC32 по биту — эталон */
static uint32_t slow_crc(const uint8_t *p, size_t n)
{
    uint32_t c = ~0u;
    while (n--) { c ^= *p++; for (int b = 0; b < 8; b++) c = (c >> 1) ^ (c & 1 ? 0xEDB88320u : 0); }
    return ~c;
}
static uint32_t rnd = 1;
static uint8_t next_byte(void) { rnd = rnd * 1103515245u + 12345u; return (uint8_t)(rnd >> 16); }

static uint8_t rom[2u << 20], smd[512 + (1u << 20)], sst[150000];
/* ROM в SDRAM: младшая половина слова — первые два байта, старший байт первым */
static int in_sdram(size_t size)
{
    for (size_t k = 0; k < size / 4; k++)
        if (sdram[k] != ((uint32_t)rom[4 * k + 2] << 24 | (uint32_t)rom[4 * k + 3] << 16 | (uint32_t)rom[4 * k] << 8 | rom[4 * k + 1])) return 0;
    return 1;
}
static uint32_t words_crc(size_t size)          /* метка игры: CRC32 слов SDRAM, младший байт первым */
{
    uint8_t *b = malloc(size);
    for (size_t k = 0; k < size / 4; k++) wr32(b + 4 * k, sdram[k]);
    const uint32_t c = slow_crc(b, size);
    free(b);
    return c;
}
static void load(const uint8_t *p, size_t n, int ver, int h, int l)
{
    static menu_item_t it;
    memset(&it, 0, sizeof it);
    strcpy(it.name, "game.gen");
    file = p; file_size = n; plug_ver = ver; hurt = h; lose = l;
    memset(sdram, 0xEE, sizeof sdram);
    regs[R_CTRL / 4] = 0;
    game_crc = 0;
    menu_open = 1; menu_card = 1;
    menu_status[0] = 0;
    menu_load(&it);
}
#define RUNS (regs[R_CTRL / 4] & MD_CTRL_RUN)

int main(void)
{
    static zm_core_t c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c; c.abi_major = 1; c.abi_minor = 19;
    c.link_read = h_read; c.link_write = h_write; c.millis = h_millis; c.delay = h_delay; c.log = h_log;
    c.mutex_lock = h_lock; c.mutex_unlock = h_lock; c.signal_give = h_give; c.reply = h_reply;
    c.alloc = h_alloc; c.free = h_free;
    core = &c;
    state = 2; session_live = 1; running = 1; core_version = 0x06010008u;
    menu_path[1][0] = '/'; menu_path[1][1] = 0;

    for (size_t i = 0; i < sizeof rom; i++) rom[i] = next_byte();
    memcpy(rom + 0x100, "SEGA MEGA DRIVE ", 16);
    memset(rom + 0x180, ' ', 0x80);
    memcpy(rom + 0x1F0, "JUE", 3);
    /* SMD: заголовок 512 байт, блоки по 16 КБ — сначала нечётные байты, затем чётные */
    smd[8] = 0xAA; smd[9] = 0xBB;
    for (size_t b = 0; b < (1u << 20) / 16384; b++)
        for (size_t i = 0; i < 8192; i++) {
            smd[512 + b * 16384 + i] = rom[b * 16384 + 2 * i + 1];
            smd[512 + b * 16384 + 8192 + i] = rom[b * 16384 + 2 * i];
        }

    { uint32_t c1 = 0; for (size_t i = 0; i < 4096; i += 4) c1 = crc32_add(c1, rom_u32(rom + i));
      EXPECT(c1 == slow_crc(rom, 4096), "CRC32 слов таблицей = CRC32 по биту"); }
    EXPECT(ss_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u, "CRC32 снимка: 123456789 -> CBF43926");

    load(rom, sizeof rom, 28, -1, -1);
    EXPECT(RUNS && in_sdram(sizeof rom) && packets == 4096 && !parts && ans_n == 5, "прошивка без link_media: 4096 пакетов, ROM в SDRAM");
    c.link_media = h_media;
    load(rom, sizeof rom, 27, -1, -1);
    EXPECT(RUNS && in_sdram(sizeof rom) && packets == 4096 && !parts, "плагин 0.27: прежние пакеты");
    const uint32_t was = game_crc;
    load(rom, sizeof rom, 28, -1, -1);
    EXPECT(RUNS && in_sdram(sizeof rom) && parts == 256 && !packets && !refusals, "плагин 0.28: 256 порций по 8 КБ, ROM в SDRAM слово в слово");
    EXPECT(media_calls == 1 && media_range == 0x7A7A, "link_media(7A, 7A) — один раз");
    EXPECT(game_crc && game_crc == was && game_crc == words_crc(sizeof rom), "метка игры для снимков — прежний CRC32");
    load(rom, sizeof rom - 5000, 28, 3, 7);
    EXPECT(RUNS && parts == 256 && refusals == 1 && in_sdram((sizeof rom - 5000) & ~(size_t)3),
           "испорченная порция 3 отвергнута и послана ещё раз, повтор порции 7 не испортил файл");
    load(smd, sizeof smd, 28, -1, -1);
    EXPECT(RUNS && parts == 129 && in_sdram(1u << 20) && regs[R_ROMSZ / 4] == 1u << 20, ".smd порциями: в SDRAM обычный образ 1 МБ");

    rom[0x100] = 'X'; rom[0x101] = 'X';
    load(rom, sizeof rom, 28, -1, -1);
    EXPECT(!RUNS && !parts && refusals == 3 && strstr(menu_status, "Wrong image!"), "чужой образ: отказ на первой порции, «Wrong image!» в меню");
    memcpy(rom + 0x100, "SE", 2);

    for (size_t i = 0; i < sizeof sst; i++) sst[i] = next_byte();
    file = sst; file_size = sizeof sst; plug_ver = 28; hurt = 0; lose = 2;
    snap_rx = 1; evo_rom_wait = 1;
    EXPECT(plug_send() && rom_ready && parts == 19 && refusals == 1 && !memcmp(rom_data, sst, sizeof sst), ".sst порциями: байт в байт, без проверки заголовка");
    snap_rx = 0; evo_rom_wait = 0;
    rom_discard();
    { uint8_t b[16] = {0}; command(0x7a, b, 16); EXPECT(!ans[0] && !rom_data, "порция без запроса — отказ"); }
    { const uint8_t one = 1; command(0x7a, &one, 1); EXPECT(ans_n == 3 && ans[0] == 1 && !ans[2], "короткая 7A — прежний вопрос экрана ядер"); }

    spoil_read = 1;
    load(rom, sizeof rom, 28, -1, -1);
    EXPECT(!RUNS && !game_crc, "сбой чтения SDRAM обратно: игра не запущена");

    /* --- запуск при тесной внутренней памяти: 24.12.2026 на плате 1.8 не запустилась --- */
    c.size = sizeof c; c.abi_minor = 23; c.task_start = h_task;
    c.mutex_create = h_sync; c.signal_create = h_sync;
    c.core_load = (void *)h_sync; c.sd_read = (void *)h_sync;
    c.log = quiet;
    {   /* свободно 48 КБ, больший кусок 24,5 КБ (NET diag на плате), остальное — куски мельче 8 КБ */
        static const uint32_t b[] = {25088, 7168, 6656, 5120, 2560, 1024, 400};
        memcpy(heap, b, sizeof b); heap_n = 7;
        EXPECT(!start_18(), "порядок 1.8: 48 КБ свободно, но цельных 8 КБ после движка нет — отказ, как на плате");
        EXPECT(start_on(b, 7) == ZM_OK && SND_INSIDE && tasks[0].fn == worker && tasks[0].psram && tasks[0].stack == 8192 && task_calls == 3,
               "1.9 на той же памяти: запущен, весь звук внутри, стек worker в PSRAM");
    }
    {   /* случайные раскладки: 40…50 КБ, больший кусок 18…25 КБ */
        unsigned old_ok = 0, ok = 0, inside = 0;
        const unsigned runs = 20000;
        for (unsigned k = 0; k < runs; k++) {
            uint32_t b[64]; unsigned n = 0;
            #define RND(a) ((next_byte() << 16 | next_byte() << 8 | next_byte()) % (a))
            uint32_t left = 40000 + RND(10000);
            b[n++] = 18432 + RND(7000);
            left -= b[0];
            while (left > 200 && n < 63) { uint32_t s = 100 + RND(b[0] - 100); if (s > left) s = left; b[n++] = s & ~3u; left -= s; }
            memcpy(heap, b, sizeof heap); heap_n = n;
            old_ok += start_18();
            ok += start_on(b, n) == ZM_OK;
            inside += SND_INSIDE;
        }
        printf("  раскладок %u: 1.8 запустилась на %u, 1.9 — на %u, весь звук внутри — %u\n", runs, old_ok, ok, inside);
        EXPECT(ok == runs && inside >= old_ok, "1.9 запускается на любой раскладке 40…50 КБ, звук внутри не реже, чем прежде");
    }
    {   static const uint32_t b[] = {4000, 3000, 1500};
        EXPECT(start_on(b, 3) == ZM_OK && tasks_n == 3 && tasks[1].psram && tasks[2].psram && !engine_int, "внутри всего 8,5 КБ: запущен, стеки и движок в PSRAM"); }
    {   static const uint32_t b[] = {40000, 20000};
        c.abi_minor = 13;
        EXPECT(start_on(b, 2) == ZM_OK && !tasks[0].psram && !tasks[1].psram && !tasks[2].psram, "прошивка старше 0.1.152: флагов PSRAM ей не дают, запуск прежний");
        static const uint32_t s[] = {17000, 9000, 4000};
        EXPECT(start_on(s, 3) == ZM_NO_MEMORY, "она же без памяти: прежний отказ");
    }
    EXPECT(!link_refused, "LINK: ни одного вызова сверх пределов прошивки");
    printf(fails ? "ОШИБОК: %d\n" : "ВСЁ ВЕРНО\n", fails);
    return fails ? 1 : 0;
}
