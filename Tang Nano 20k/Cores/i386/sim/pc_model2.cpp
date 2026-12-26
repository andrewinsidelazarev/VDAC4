// SPDX-License-Identifier: Apache-2.0
// Вторая модель ПК VDAC4 (22.12.2026): ядро целиком (pc_vdac4: машина, блок LINK, мост памяти, меню) и ESP,
// которая общается с ним по линиям QSPI тем же модулем esp/main/pc_machine.c, что пойдёт в слой I386.ELF.
//
// Отличие от первой модели (pc_model.cpp): там «ESP» держала связи машины напрямую, здесь — только выводы
// LINK, как на плате. Проверяются блок LINK (регистры, окна, мост памяти), модуль pc_machine.c и меню.
// Ход тот же: ждём очистки памяти, кладём тестовое ПЗУ мостом, пускаем процессор, обслуживаем его по LINK.
// В конце рисуем меню и снимаем кадр.
//
// РЕЖИМ ЗАГРУЗКИ (слово boot первым ключом; запуск — sim/run_model2.py --hdd ОБРАЗ): тот же порядок, что
// в слое I386.ELF (esp/main/app.c), — BIOS и VGA BIOS мостом памяти, образ диска первым устройством IDE,
// пустой привод компакт-дисков вторым, пуск процессора и опрос ядра. Каждый обмен по LINK здесь стоит ещё
// и заданное время (ключ CALL_US): у прошивки ESP обмен — не только биты на линиях. Так до платы видно,
// грузится ли DOS, когда машину ведёт настоящий pc_machine.c через настоящий блок LINK.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "Vpc_tb2.h"
#include "Vpc_tb2_sdram_sim.h"
#include "verilated.h"
extern "C" {
#include "pc_machine.h"
#include "pc_menu.h"
#include "pc_cache.h"
}

static Vpc_tb2 *q;
static uint64_t t = 0;                          // время, пс
// Такты кратны, как на плате с ядра 0.11: пять периодов такта памяти — это шесть периодов такта точек. Числа чуть
// округлены (74,24 и 61,87 МГц), чтобы полупериоды были целыми. PC_MODEL_PHASE — сдвиг такта памяти, пс: на плате он
// постоянный, но заранее не известен, поэтому модель гоняют с несколькими сдвигами.
static const uint64_t T66 = 16162, TH = 37040, TV = 29632;  // периоды такта памяти (имя clk66 — прежнее) и такта точек HDMI, пс
static uint64_t e66 = T66 / 2 + (getenv("PC_MODEL_PHASE") ? strtoull(getenv("PC_MODEL_PHASE"), 0, 10) : 700), eh = TH / 2, ev = TV / 2;     // когда следующий перепад
double sc_time_stamp() { return (double)t; }

// ---- кадр HDMI: 720x480 по сигналу de
static const int FW = 720, FH = 480;
static std::vector<uint8_t> frame(FW * FH * 3), shot(FW * FH * 3);
static int px = 0, frames = 0, shot_frame = -1;
static bool vs_prev = false;

// ---- развёртка по самим словам HDMI (23.12.2026): что увидит монитор. Вне картинки слово канала 0 несёт строчный и кадровый
// импульсы — управляющим кодом, а внутри пакета AVI — символом TERC4 (младшие два бита). Всё меряется в тактах точек от
// фронта строчного импульса и сверяется с CTA-861 для 720x480, 59,94 Гц (VIC 2): строка 858, импульс 62, картинка со 122-й
// точки; кадр 525 строк, кадровый импульс — ровно 6 строк и начинается вместе со строчным, картинка с 36-й строки.
// На проводе оба импульса активны нулём. На входе передатчика в модели снимаем внутренние активные единицы.
static struct {
    uint64_t c = 0, hs_at = 0, vs_at = 0, de_at = 0;
    int hs = 1, vs = 1, de = 0, lines = 0, hs_seen = 0, vs_seen = 0;
    long frames = 0, bad = 0, islands = 0, words = 0, pixels = 0;
    int island = 0;
    struct { uint32_t rgb; uint8_t de, hs, vs; } in[16] = {};
} ras;
static const int TX_DELAY = 11;                 // столько тактов идёт точка через передатчик hdmi_tx
static int tmds_decode(unsigned w) {
    unsigned d = w & 0xff, r;
    if (w & 0x200) d ^= 0xff;
    r = d & 1;
    for (int i = 1; i < 8; i++) { const unsigned x = (d >> i ^ d >> (i - 1)) & 1; r |= ((w & 0x100) ? x : !x) << i; }
    return (int)r;
}
static void ras_bad(const char *what, long got, long want) {
    if (got == want) return;
    if (ras.bad++ < 8) printf("  развёртка: %s %ld, должно быть %ld (кадр %ld)\n", what, got, want, ras.frames);
}
static void raster() {
    static const unsigned CTRL[4] = {0x354, 0x0AB, 0x154, 0x2AB};
    static const unsigned TERC4[16] = {0x29C, 0x263, 0x2E4, 0x2E2, 0x171, 0x11E, 0x18E, 0x13C, 0x2CC, 0x139, 0x19C, 0x2C6, 0x28E, 0x271, 0x163, 0x2C3};
    const unsigned w[3] = {q->tmds0, q->tmds1, q->tmds2};
    const auto &p = ras.in[(ras.c - TX_DELAY) & 15];
    // Отсчёт начинается с hrun в гашении. В 480p первый VS уже на 1614-м
    // такте, поэтому ждём только заполнения конвейера TMDS.
    if (ras.c >= TX_DELAY) {
        int hs = ras.hs, vs = ras.vs;
        if (p.de) {
            for (int k = 0; k < 3; k++) if (tmds_decode(w[k]) != (int)(p.rgb >> (8 * k) & 0xff)) ras_bad("слово точки", tmds_decode(w[k]), p.rgb >> (8 * k) & 0xff);
            ras.pixels++;
        } else {
            int code = -1, isl = -1;
            for (int i = 0; i < 4; i++) if (w[0] == CTRL[i]) code = i;
            if (code < 0) for (int i = 0; i < 16; i++) if (w[0] == TERC4[i]) isl = i;
            const bool guard = w[0] == 0x2CC && w[1] == 0x133 && w[2] == 0x2CC;     // защитная полоса перед картинкой
            if (code >= 0) { hs = code & 1; vs = code >> 1; }
            else if (!guard && isl >= 0) { hs = isl & 1; vs = isl >> 1 & 1; }
            else if (!guard) ras_bad("чужое слово вне картинки", w[0], 0);
            if (isl >= 0 && !guard) {
                // Обе защитные полосы и сам AVI приходятся на задний порог
                // первой строки VS. Ни один фронт HS/VS не попадает в пакет.
                ras_bad("HS внутри AVI", hs, 1);
                ras_bad("VS внутри AVI", vs, 0);
                if (!ras.island) ras_bad("строка AVI", (long)((ras.c - ras.vs_at) / 858), 0);
                if (ras.island < 2 || ras.island >= 34) {
                    ras_bad("защитная полоса AVI, синий", w[0], TERC4[13]);
                    ras_bad("защитная полоса AVI, зелёный", w[1], 0x133);
                    ras_bad("защитная полоса AVI, красный", w[2], 0x133);
                }
                ras.island++;
            } else if (ras.island) {
                ras_bad("длина островка AVI", ras.island, 36);
                ras.islands++;
                ras.island = 0;
            }
            ras.words++;
        }
        if (p.de && !ras.de) {
            if (ras.hs_seen > 1) ras_bad("картинка от строчного импульса", (long)(ras.c - ras.hs_at), 122);
            if (ras.vs_seen > 1 && !ras.lines) ras_bad("строк от кадрового импульса до картинки", (long)((ras.c - ras.vs_at) / 858), 36);
            ras.lines++; ras.de_at = ras.c;
        }
        if (!p.de && ras.de && ras.de_at) ras_bad("точек в строке картинки", (long)(ras.c - ras.de_at), 720);
        if (ras.hs && !hs) {
            if (ras.hs_seen++ > 0) ras_bad("длина строки", (long)(ras.c - ras.hs_at), 858);
            ras.hs_at = ras.c;
        }
        if (!ras.hs && hs && ras.hs_seen) ras_bad("строчный импульс", (long)(ras.c - ras.hs_at), 62);
        if (ras.vs && !vs) {
            if (ras.vs_seen++ > 0) { ras_bad("длина кадра", (long)(ras.c - ras.vs_at), 450450); ras_bad("строк картинки", ras.lines, 480); ras.frames++; }
            ras_bad("начало кадрового импульса от строчного", (long)(ras.c - ras.hs_at), 0);
            ras.vs_at = ras.c; ras.lines = 0;
        }
        if (!ras.vs && vs && ras.vs_seen) ras_bad("кадровый импульс", (long)(ras.c - ras.vs_at), 5148);
        ras.hs = hs; ras.vs = vs; ras.de = p.de;
    }
    ras.in[ras.c++ & 15] = {(uint32_t)q->h_rgb, (uint8_t)q->h_de, (uint8_t)q->h_hs, (uint8_t)q->h_vs};
}
static bool raster_ok(long least) {
    printf("развёртка HDMI: целых кадров %ld, пакетов AVI %ld, точек %ld, отклонений от CTA-861 %ld\n", ras.frames, ras.islands, ras.pixels, ras.bad);
    return !ras.bad && ras.frames >= least && ras.islands >= ras.frames;
}
static void hclk_rise() {
    // В стенде hclk принудительно тактируется даже при сброшенном CLKDIV.
    // OSER10 в этот момент ещё выключен. C0 при RESET не является импульсом.
    if (!q->h_running) return;
    raster();
    if (q->h_de && px < FW * FH) {
        frame[px * 3] = (q->h_rgb >> 16) & 0xff; frame[px * 3 + 1] = (q->h_rgb >> 8) & 0xff; frame[px * 3 + 2] = q->h_rgb & 0xff;
        px++;
    }
    if (!vs_prev && q->h_vs) { if (px == FW * FH) { shot = frame; shot_frame = frames; } frames++; px = 0; }   // импульс — высоким
    vs_prev = q->h_vs;
}
// Продвинуть время на d пикосекунд: такты идут сами, между ними модель двигает линии LINK.
static void advance(uint64_t d) {
    const uint64_t end = t + d;
    for (;;) {
        const uint64_t n0 = e66 < eh ? e66 : eh;
        const uint64_t n = ev < n0 ? ev : n0;
        if (n > end) break;
        t = n;
        bool rh = false;
        if (e66 == n) { q->clk66 = !q->clk66; if (q->clk66) q->clk33 = !q->clk33; e66 += T66 / 2; }
        if (eh == n) { q->hclk = !q->hclk; rh = q->hclk; eh += TH / 2; }
        if (ev == n) { q->vclk = !q->vclk; ev += TV / 2; }
        q->eval();
        if (rh) hclk_rise();
    }
    t = end;
}

// ---- QSPI, как ведёт его ESP: команда 8 бит по линии 0, адрес и данные — тетрадами по четырём линиям
static const uint64_t SCK = 25000;              // 40 МГц
static uint64_t link_words = 0, link_calls = 0;
static void poll_check();                       // ниже: не застрял ли опрос машины
static uint64_t call_overhead = 0;              // режим загрузки: сколько ещё стоит один обмен у прошивки, пс
static unsigned cycle(unsigned v, bool drive) {
    q->link_oe = drive; q->link_o = v; q->eval();
    advance(SCK / 2); q->link_sck = 1; q->eval(); const unsigned got = q->link_i;
    advance(SCK - SCK / 2); q->link_sck = 0; q->eval();
    return got;
}
static void begin(unsigned cmd, uint32_t a) {
    q->link_cs_n = 0; q->eval();
    for (int i = 7; i >= 0; i--) cycle((cmd >> i) & 1, true);
    for (int i = 7; i >= 0; i--) cycle((a >> (i * 4)) & 15, true);
}
static void end() { q->link_oe = 0; q->link_cs_n = 1; q->eval(); advance(8 * SCK); }
// Прошивка ESP даёт слою за обмен не больше 16 слов — модель режет так же.
static int io_write(void *, uint32_t addr, const uint32_t *w, uint32_t count) {
    for (uint32_t i = 0; i < count; ) {
        const uint32_t n = count - i < 16 ? count - i : 16;
        begin(1, addr + i * 4);
        for (uint32_t k = 0; k < n; k++) for (int b = 7; b >= 0; b--) cycle((w[i + k] >> (b * 4)) & 15, true);
        end();
        if (call_overhead) advance(call_overhead);
        i += n; link_calls++; link_words += n;
        poll_check();
    }
    return 0;
}
static int io_read(void *, uint32_t addr, uint32_t *w, uint32_t count) {
    for (uint32_t i = 0; i < count; ) {
        const uint32_t n = count - i < 16 ? count - i : 16;
        begin(2, addr + i * 4);
        for (int b = 0; b < 8; b++) cycle(0, false);
        for (uint32_t k = 0; k < n; k++) { uint32_t v = 0; for (int b = 0; b < 8; b++) v = (v << 4) | cycle(0, false); w[i + k] = v; }
        end();
        if (call_overhead) advance(call_overhead);
        i += n; link_calls++; link_words += n;
        poll_check();
    }
    return 0;
}

// ---- устройства и ход проверки
static pc_machine_t m;
static pc_sound_t snd;                          // звук: тот же путь, что в слое ESP (события, Sound Blaster, DMA)
static void sound_tick() {                      // раз в миллисекунду, как рабочая задача слоя
    static uint64_t next = 0;
    if (t < next) return;
    next = t + 1000000000ull;
    pc_sb_run(&m.sb, pc_machine_time(&m));
    snd.ev_r = snd.ev_w; snd.dac_r = snd.dac_w;
}
// Сетевая карта: отправленный кадр возвращается в неё же («эхо»), как в первой модели.
static pc_net_t net;
static std::vector<uint8_t> echo;
static void net_tx(void *, const uint8_t *f, int n) { echo.assign(f, f + n); }
static void net_tick() { if (!echo.empty() && pc_net_room(&net, (int)echo.size())) { pc_net_rx(&net, echo.data(), (int)echo.size()); echo.clear(); } }
static uint8_t disk[64 * 512];
static bool cad_received = false;
static int result = 0;                          // 1 — ПЗУ дошло до конца, 2 — отказ
static int blk_read(void *, uint32_t lba, uint32_t n, uint8_t *d) { memcpy(d, disk + lba * 512, n * 512); return 0; }
static int blk_write(void *, uint32_t lba, uint32_t n, const uint8_t *d) { memcpy(disk + lba * 512, d, n * 512); return 0; }
static void on_post(void *, uint8_t code) {
    printf("  шаг %02X  (%.2f мс)\n", code, t / 1e9);
    fflush(stdout);
    if (code == 0x1b) cad_received = true;
    if (code == 0xaa) result = 1;
    if (code == 0xee || code == 0xef) result = 2;
    if (code == 0x10) { const uint8_t a[] = {0x1c}; pc_kbc_key(&m.kbc, a, 1); }      // «нажать» A
    if (code == 0x11) { const uint8_t e[] = {0x5a}; pc_kbc_key(&m.kbc, e, 1); }      // «нажать» Enter
}
// Строка меню: знаки ASCII 20h…5Fh, по четыре в слове LINK (окно 0C00h)
static void osd_line(int row, const char *text, int color) {
    uint32_t words[16];
    memset(words, 0, sizeof words);
    for (int i = 0; text[i] && i < 56; i++) {
        unsigned c = (unsigned char)text[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c < 0x20 || c > 0x5f) c = '?';
        words[i / 4] |= ((uint32_t)color << 6 | (c - 0x20)) << (8 * (i % 4));
    }
    io_write(nullptr, (0x0c00 + row * 16) * 4, words, 16);
}

// ------------------------------------------------------------------ режим загрузки
static std::vector<uint8_t> hdd;
static int sectors_read = 0, sectors_written = 0, post_prev = -1;
// Чтение карты Tang занимает время: PC_MODEL_SD="мкс на обращение,мкс на сектор" (без неё — мгновенно).
// PC_MODEL_NOCACHE=1 — без кэша диска, как слой до 0.5.
static double sd_op = 0, sd_sector = 0;
static int card_reads = 0;
static int hdd_read(void *, uint32_t lba, uint32_t n, uint8_t *d) {
    memcpy(d, hdd.data() + (size_t)lba * 512, (size_t)n * 512);
    sectors_read += n; card_reads++;
    if (sd_op + sd_sector > 0) advance((uint64_t)((sd_op + sd_sector * n) * 1e6));
    return 0;
}
static pc_cache_t cache;
static std::vector<uint8_t> cache_mem;
static int hdd_write(void *, uint32_t lba, uint32_t n, const uint8_t *d) { memcpy(hdd.data() + (size_t)lba * 512, d, (size_t)n * 512); sectors_written += n; return 0; }
// Опрос может не закончиться никогда (события идут быстрее, чем их читают) — тогда главный цикл модели встал бы вместе с ним.
// Поэтому за временем одного вызова следит сам обмен: дольше STUCK — это зависание слоя, модель говорит об этом и выходит.
static uint64_t poll_from = 0;
static const uint64_t STUCK = 1500000000000ull;                 // 1,5 с, пс
static void poll_check() {
    if (!poll_from || t - poll_from < STUCK) return;
    printf("FAIL pc_model2 boot: pc_machine_poll не возвращается уже %.0f мс; событий %u, ожиданий %u\n", (t - poll_from) / 1e9, m.events, m.waits);
    fflush(stdout);
    exit(1);
}
static void on_post_boot(void *, uint8_t code) {
    if (code == post_prev) return;
    post_prev = code;
    printf("  POST %02X  (%.1f мс)\n", code, t / 1e9); fflush(stdout);
}
static std::vector<uint8_t> load_file(const char *path) {
    std::vector<uint8_t> d;
    FILE *f = fopen(path, "rb");
    if (!f) { printf("нет файла %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET);
    d.resize((size_t)n);
    if (fread(d.data(), 1, d.size(), f) != d.size()) { printf("не читается %s\n", path); exit(2); }
    fclose(f);
    return d;
}
// Текст с экрана ПК (80x25 по адресу B8000h) — из памяти модели SDRAM
static std::string screen_text() {
    auto &mem = q->__PVT__pc_tb2__DOT__chip->mem;
    std::vector<std::string> rows;
    int last = 0;
    for (int row = 0; row < 25; row++) {
        std::string line;
        for (int col = 0; col < 80; col++) {
            const uint32_t a = 0xb8000 + (row * 80 + col) * 2;
            const uint8_t c = (uint8_t)(mem[a >> 2] >> (8 * (a & 3)));
            line += (c >= 32 && c < 127) ? (char)c : (c == 0 ? ' ' : '.');
        }
        while (!line.empty() && line.back() == ' ') line.pop_back();
        if (!line.empty()) last = row + 1;
        rows.push_back(line);
    }
    std::string all;
    for (int row = 0; row < last; row++) all += "    | " + rows[row] + "\n";
    return all;
}
// PC_MODEL_SNAP=ФАЙЛ — снимок быстрого эмулятора (как в pc_model.cpp): память, экран, таблица портов, устройства.
// Здесь машину со снимка ведёт настоящий pc_machine.c через настоящий LINK — так видны ошибки самого опроса.
static void snap_load(const char *path) {
    FILE *f = fopen(path, "rb");
    uint32_t head[8];
    if (!f || fread(head, 4, 8, f) != 8 || head[0] != 0x50414E53 || head[1] != sizeof m.ide || head[2] != sizeof m.kbc || head[3] != sizeof m.cmos) {
        printf("снимок %s не подходит\n", path); exit(2);
    }
    auto &mem = q->__PVT__pc_tb2__DOT__chip->mem;
    std::vector<uint32_t> ram(8 * 1024 * 1024 / 4), planes(65536), tab(1024);
    static pc_ide_t i2; static pc_kbc_t k2; static pc_cmos_t c2;
    bool ok = fread(ram.data(), 4, ram.size(), f) == ram.size() && fread(planes.data(), 4, 65536, f) == 65536 && fread(tab.data(), 4, 1024, f) == 1024 &&
              fread(&i2, sizeof i2, 1, f) == 1 && fread(&k2, sizeof k2, 1, f) == 1 && fread(&c2, sizeof c2, 1, f) == 1;
    for (uint32_t i = 0; i < 0x780000 / 4; i++) mem[i] = ram[i];
    for (uint32_t i = 0; i < 65536; i++) mem[0x780000 / 4 + i] = planes[i];         // плоскости экрана — последние 512 КБ
    i2.hw = m.ide.hw; k2.hw = m.kbc.hw; c2.now = m.cmos.now; c2.ctx = m.cmos.ctx;
    for (int i = 0; i < 2; i++) i2.unit[i].blk = m.ide.unit[i].blk;
    m.ide = i2; m.kbc = k2; m.cmos = c2;
    for (uint32_t i = 0; i < head[4] && ok; i++) {
        uint32_t lba;
        ok = fread(&lba, 4, 1, f) == 1 && fread(hdd.data() + (size_t)lba * 512, 512, 1, f) == 1;
    }
    fclose(f);
    if (!ok) { printf("снимок %s оборван\n", path); exit(2); }
    io_write(nullptr, 0x1000 * 4, tab.data(), 1024);            // таблица портов
    m.hw.a20(m.hw.ctx, head[5] != 0);
    m.hw.disk_status(m.hw.ctx, (uint8_t)head[6]);
    printf("снимок %s: изменённых секторов %u\n", path, head[4]);
}
// pc_model2 boot ПАПКА МС BIOS VGABIOS ДИСК CALL_US [ДО_ТЕКСТА]
static int main_boot(int argc, char **argv) {
    if (argc < 8) { printf("pc_model2 boot OUT MAX_MS BIOS VGABIOS HDD CALL_US [UNTIL]\n"); return 2; }
    const double max_ms = atof(argv[3]);
    const std::vector<uint8_t> bios = load_file(argv[4]), vga = load_file(argv[5]);
    hdd = load_file(argv[6]);
    const uint64_t overhead = (uint64_t)(atof(argv[7]) * 1e6);
    const std::string until = argc > 8 ? argv[8] : "";
    q = new Vpc_tb2;
    q->link_cs_n = 1; q->lock = 0; q->lock_h = 0; q->eval();
    advance(200000); q->lock = 1; q->lock_h = 1;
    const pc_link_io_t io = {nullptr, io_read, io_write};
    advance(3000000000ull);
    if (pc_machine_init(&m, &io, 7680, nullptr, nullptr) != 0) { printf("FAIL pc_model2 boot: сбой обмена\n"); return 1; }
    while (!pc_machine_ram_ready(&m)) {
        advance(2000000000ull);
        if (t > 400e9) { printf("FAIL pc_model2 boot: память не очищена\n"); return 1; }
    }
    printf("память очищена: %.0f мс\n", t / 1e9);
    call_overhead = overhead;                                   // с этого места обмен стоит как у прошивки
    const uint64_t t_rom = t;
    if (pc_machine_mem_write(&m, 0x100000 - (uint32_t)bios.size(), bios.data(), (uint32_t)bios.size()) != 0 ||
        pc_machine_mem_write(&m, 0xc0000, vga.data(), (uint32_t)vga.size()) != 0) { printf("FAIL pc_model2 boot: мост памяти\n"); return 1; }
    printf("BIOS %zu и VGA BIOS %zu байт положены мостом за %.0f мс (обмен LINK + %.0f мкс)\n", bios.size(), vga.size(),
           (t - t_rom) / 1e9, overhead / 1e6);
    if (const char *e = getenv("PC_MODEL_SD")) sscanf(e, "%lf,%lf", &sd_op, &sd_sector);
    if (!getenv("PC_MODEL_NOCACHE")) cache_mem.resize(PC_CACHE_LINES * PC_CACHE_LINE * 512);
    const pc_blk_t raw = {nullptr, (uint32_t)(hdd.size() / 512), hdd_read, hdd_write};
    pc_cache_init(&cache, &raw, cache_mem.data(), (uint32_t)cache_mem.size());
    const pc_blk_t blk = {&cache, raw.sectors, pc_cache_read, pc_cache_write};
    pc_ide_attach(&m.ide, 0, PC_IDE_DISK, &blk);
    m.cmos.ram[0x12] = 0xF0; m.cmos.ram[0x19] = 47;             // как в app.c: первый жёсткий диск есть
    pc_ide_attach(&m.ide, 1, PC_IDE_CDROM, nullptr);            // привод без диска
    pc_ide_reset(&m.ide);
    m.on_post = on_post_boot;
    // PC_MODEL_SB=1 — звук, PC_MODEL_NET=1 — сетевая карта: как в слое ESP. Без них эти порты без хозяина.
    const bool with_sound = getenv("PC_MODEL_SB") != nullptr;
    if (with_sound) { pc_snd_init(&snd); pc_machine_sound(&m, &snd); }
    if (getenv("PC_MODEL_NET")) { const uint8_t mac[6] = {0x52, 0x54, 0, 0x12, 0x34, 0x56}; pc_machine_net(&m, &net, mac, net_tx, nullptr); }
    if (const char *p = getenv("PC_MODEL_SNAP")) snap_load(p);
    uint64_t poll_worst = 0;                                    // самый долгий вызов pc_machine_poll: дольше 1,5 с слой не замечает F12
    const uint64_t t_run = t;
    pc_machine_run(&m, 1);
    uint64_t next = t + 125000000000ull;
    std::string text_prev;
    int idle = 0, result_boot = 0;
    uint64_t stop_at = 0;
    while (t < max_ms * 1e9 && !m.error && (!stop_at || t < stop_at)) {
        const uint64_t t_poll = t;
        poll_from = t;
        const int did = pc_machine_poll(&m);
        poll_from = 0;
        if (t - t_poll > poll_worst) { poll_worst = t - t_poll; printf("  самый долгий опрос: %.1f мс  (%.1f мс)\n", poll_worst / 1e9, (t - t_run) / 1e9); fflush(stdout); }
        if (with_sound) sound_tick();
        if (did || pc_cache_idle(&cache)) idle = 0;            // как app.c: ПК ничего не просит — читаем диск впрок
        else if (++idle >= 20) advance(1000000000ull);         // как слой ESP: после 20 пустых опросов — сон 1 мс
        if (t < next) continue;
        next += 125000000000ull;
        const std::string text = screen_text();
        if (text != text_prev) {
            printf("экран, %.0f мс от пуска:\n%s", (t - t_run) / 1e9, text.c_str());
            text_prev = text;
            if (!until.empty() && !stop_at && text.find(until) != std::string::npos) { result_boot = 1; stop_at = t + 50000000000ull; }
        } else {
            printf("%.0f мс: событий %u, ожиданий %u, секторов %d, обменов LINK %llu\n", (t - t_run) / 1e9, m.events, m.waits,
                   sectors_read, (unsigned long long)link_calls);
        }
        fflush(stdout);
    }
    printf("от пуска %.0f мс: событий %u, ожиданий %u (без устройства %u), секторов прочитано %d, записано %d, обменов LINK %llu%s\n",
           (t - t_run) / 1e9, m.events, m.waits, m.unknown_waits, sectors_read, sectors_written,
           (unsigned long long)link_calls, m.error ? ", СБОЙ ОБМЕНА" : "");
    printf("кэш диска: из памяти %u секторов, ждали карту %u, прочитано впрок %u; обращений к карте %d\n", cache.hits, cache.misses, cache.prefetched, card_reads);
    if (shot_frame >= 0) {
        char name[512];
        snprintf(name, sizeof name, "%s/boot_link.ppm", argv[2]);
        FILE *o = fopen(name, "wb");
        if (o) { fprintf(o, "P6\n%d %d\n255\n", FW, FH); fwrite(shot.data(), 1, shot.size(), o); fclose(o); }
    }
    if (!until.empty()) printf(result_boot && !m.error ? "PASS pc_model2 boot: на экране есть «%s»\n" : "FAIL pc_model2 boot: на экране нет «%s»\n", until.c_str());
    delete q;
    return (until.empty() || result_boot) && !m.error ? 0 : 1;
}

// ------------------------------------------------------------------ меню ядра через LINK (как в app.c)
static void m_row(void *, int row, const char *text, int color) { osd_line(row, text, color); }
static void m_show(void *, int visible, int selected, uint32_t band, uint32_t rule) {
    uint32_t v;
    v = band; io_write(nullptr, 0x34 * 4, &v, 1);
    v = rule; io_write(nullptr, 0x35 * 4, &v, 1);
    v = (uint32_t)(selected < 0 ? 63 : selected) << 8 | (visible ? 1u : 0u); io_write(nullptr, 0x30 * 4, &v, 1);
}
static int m_list(void *, const char *path, const char *, uint32_t skip, pc_menu_entry_t *out, int cap, int *more) {
    static const struct { const char *name; uint32_t size; int dir; } files[] = {
        {"GAMES", 0, 1}, {"FREEDOS.ISO", 240000000u, 0}, {"DOOM.ISO", 30000000u, 0}, {"win31.iso", 9000000u, 0}};
    *more = 0;
    if (strcmp(path, "/PC")) return 0;
    int n = 0;
    for (uint32_t i = skip; i < 4 && n < cap; i++, n++) {
        snprintf(out[n].name, sizeof out[n].name, "%s", files[i].name);
        out[n].size = files[i].size; out[n].dir = (uint8_t)files[i].dir;
    }
    return n;
}
static int m_set(void *, const char *) { return 0; }
static void m_reset(void *) {}
static int m_cad(void *) { return pc_kbc_ctrl_alt_del(&m.kbc); }
static int m_scale(void *, int scale) {
    uint32_t v = 0x535A0000u | (uint32_t)scale, check = 0;
    io_write(nullptr, 0x21 * 4, &v, 1);
    io_read(nullptr, 0x21 * 4, &check, 1);
    return v == check ? 0 : -1;
}
static int m_create(void *, int, int, char *, int) { return 0; }
// Дождаться трёх кадров и сохранить последний полный
static void snap(const char *dir, const char *name, double max_ms) {
    const int f0 = frames;
    while (frames < f0 + 3 && t < (max_ms + 400) * 1e9) advance(1000000000ull);
    if (shot_frame < 0) return;
    char file[512];
    snprintf(file, sizeof file, "%s/%s.ppm", dir, name);
    FILE *o = fopen(file, "wb");
    if (o) { fprintf(o, "P6\n%d %d\n255\n", FW, FH); fwrite(shot.data(), 1, shot.size(), o); fclose(o); }
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "boot")) { Verilated::commandArgs(argc, argv); return main_boot(argc, argv); }
    if (argc < 4) { printf("pc_model2 ROM OUT MAX_MS\n"); return 2; }
    const double max_ms = atof(argv[3]);
    Verilated::commandArgs(argc, argv);
    q = new Vpc_tb2;
    q->link_cs_n = 1; q->lock = 0; q->lock_h = 0; q->eval();
    advance(200000); q->lock = 1;
    // Два ложных захвата по 100 мкс. По отдельности оба короче
    // порога включения, вместе длиннее. Счётчик обязан начинать заново.
    for (int i = 0; i < 2; ++i) {
        q->lock_h = 1; advance(100000000ull);
        q->lock_h = 0; advance(2000000ull);
    }
    if (ras.c || q->h_running || q->h_rst_n) {
        printf("FAIL pc_model2: ранний пуск при дребезге LOCK\n"); return 1;
    }
    q->lock_h = 1;

    const pc_link_io_t io = {nullptr, io_read, io_write};
    uint32_t id[2];
    advance(3000000000ull);                                     // 3 мс: сброс ядра после захвата ФАПЧ
    io_read(nullptr, 0, id, 2);
    printf("ядро: метка %08X, версия %08X\n", id[0], id[1]);
    if (id[0] != 0x56444334 || id[1] != 0x080D0004) { printf("FAIL pc_model2: ядро не отвечает по LINK\n"); return 1; }
    if (pc_machine_init(&m, &io, 7680, nullptr, nullptr) != 0) { printf("FAIL pc_model2: сбой обмена\n"); return 1; }
    while (!pc_machine_ram_ready(&m)) {
        advance(2000000000ull);
        if (t > 400e9) { printf("FAIL pc_model2: память не очищена\n"); return 1; }
    }
    printf("память очищена: %.0f мс\n", t / 1e9);

    // тестовое ПЗУ — мостом памяти, и обратно для сверки
    FILE *f = fopen(argv[1], "rb");
    if (!f) { printf("нет файла %s\n", argv[1]); return 2; }
    std::vector<uint8_t> rom(0x2000, 0xff), back(0x2000);
    const size_t got = fread(rom.data(), 1, rom.size(), f);
    fclose(f);
    const uint64_t t_rom = t;
    if (pc_machine_mem_write(&m, 0xfe000, rom.data(), 0x2000) != 0) { printf("FAIL pc_model2: мост памяти, запись\n"); return 1; }
    if (pc_machine_mem_read(&m, 0xfe000, back.data(), 0x2000) != 0) { printf("FAIL pc_model2: мост памяти, чтение\n"); return 1; }
    const bool same = memcmp(rom.data(), back.data(), 0x2000) == 0;
    printf("ПЗУ %zu байт: записано и прочитано мостом за %.1f мс — %s\n", got, (t - t_rom) / 1e9, same ? "совпало" : "НЕ СОВПАЛО");
    if (!same) { printf("FAIL pc_model2: мост памяти исказил данные\n"); return 1; }
    // Чтение с любого адреса и любой длины: так берёт байты Sound Blaster. SDRAM читается пачками по 8 слов, а пачка
    // не переходит границу строки (1 КБ) — на ней прежний код слоя получал чужие байты: звук щёлкал (22.12.2026).
    int odd_bad = 0, odd_all = 0;
    for (uint32_t at = 0x3c0; at < 0x420; at++)
        for (uint32_t len : {1u, 11u, 12u, 33u, 128u}) {
            uint8_t part[128];
            odd_all++;
            if (pc_machine_mem_read(&m, 0xfe000 + at, part, len) != 0 || memcmp(part, rom.data() + at, len)) odd_bad++;
        }
    printf("чтение с произвольного адреса у границы 1 КБ: неверных %d из %d\n", odd_bad, odd_all);
    if (odd_bad) { printf("FAIL pc_model2: мост памяти исказил данные на границе строки SDRAM\n"); return 1; }

    for (int i = 0; i < 64 * 256; i++) { const uint16_t w = (uint16_t)(i * 3 + 1); disk[2 * i] = w & 0xff; disk[2 * i + 1] = w >> 8; }
    const pc_blk_t blk = {nullptr, 64, blk_read, blk_write};
    pc_ide_attach(&m.ide, 0, PC_IDE_DISK, &blk);
    pc_ide_reset(&m.ide);
    static pc_menu_t menu;
    const pc_menu_host_t host = {nullptr, m_row, m_show, m_list, m_set, m_set, m_reset, m_create, m_scale, m_cad};
    pc_menu_init(&menu, &host, id[1]);
    pc_menu_set_images(&menu, "/PC/HDD.IMG", "/PC/FREEDOS.ISO");
    bool cad_sent = false;
    m.on_post = on_post;
    pc_snd_init(&snd);
    pc_machine_sound(&m, &snd);
    static const uint8_t mac[6] = {0x02, 0x56, 0x44, 0x34, 0x86, 0x01};
    pc_machine_net(&m, &net, mac, net_tx, nullptr);

    const uint64_t t_run = t;
    const uint64_t words_run = link_words, calls_run = link_calls;
    pc_machine_run(&m, 1);
    uint64_t polls = 0;
    while (!result && t < max_ms * 1e9) {
        pc_machine_poll(&m);
        if (!cad_sent && m.post == 0x12) {
            pc_menu_open(&menu);
            pc_menu_key(&menu, PC_KEY_UP);
            pc_menu_key(&menu, PC_KEY_UP);
            pc_menu_key(&menu, PC_KEY_ENTER);
            if (menu.open) { printf("FAIL CAD menu stayed open\n"); return 1; }
            cad_sent = true;
        }
        sound_tick();
        net_tick();
        polls++;
        advance(20000000);                                      // ESP опрашивает ядро раз в 20 мкс
    }
    printf("от пуска %.2f мс: событий %u, ожиданий %u (без устройства %u), опросов %llu, обменов LINK %llu, слов %llu%s\n",
           (t - t_run) / 1e9, m.events, m.waits, m.unknown_waits, (unsigned long long)polls,
           (unsigned long long)(link_calls - calls_run), (unsigned long long)(link_words - words_run), m.error ? ", СБОЙ ОБМЕНА" : "");

    if (!cad_sent || !cad_received) { printf("FAIL CAD via IRQ1, POST %02X\n", m.post); return 1; }
    printf("Ctrl+Alt+Del: F11 -> LINK -> 8 IRQ1 OK\n");
    // Главное меню и список образов с подставной карты поверх картинки ПК.
    pc_menu_init(&menu, &host, id[1]);
    pc_menu_set_images(&menu, "/PC/HDD.IMG", "/PC/FREEDOS.ISO");
    pc_menu_open(&menu);
    snap(argv[2], "frame_link", max_ms);
    pc_menu_key(&menu, PC_KEY_UP);
    if (menu.scale != 1 || menu.scale_count != 2 || m_scale(nullptr, 2) == 0) {
        printf("FAIL pc_model2: SIZE initial state or invalid 90%% accepted\n"); return 1;
    }
    for (int n : {0, 1}) {
        pc_menu_key(&menu, n == 0 ? PC_KEY_RIGHT : PC_KEY_LEFT);
        if (menu.scale != n) { printf("FAIL pc_model2: SIZE toggle\n"); return 1; }
        snap(argv[2], n == 0 ? "size100" : "size95", max_ms);
    }
    pc_menu_key(&menu, PC_KEY_DOWN);
    uint32_t f0 = 0, f1 = 0;
    io_read(nullptr, 0x5d * 4, &f0, 1);
    pc_menu_key(&menu, PC_KEY_DOWN);
    pc_menu_key(&menu, PC_KEY_ENTER);                           // «CD-ROM» → список образов
    pc_menu_key(&menu, PC_KEY_DOWN);
    snap(argv[2], "frame_list", max_ms);
    io_read(nullptr, 0x5d * 4, &f1, 1);
    printf("LINK raster: %03x -> %03x\n", f0, f1);
    if ((f1 & 0x300) != 0x300 || !((f1 ^ f0) & 255)) {
        printf("FAIL pc_model2: frame monitor\n"); return 1;
    }

    pc_menu_key(&menu, PC_KEY_ESC);
    for (int i = 0; i < 3; ++i) pc_menu_key(&menu, PC_KEY_UP);
    snap(argv[2], "send_cad", max_ms);
    pc_menu_close(&menu);
    // LOCK ФАПЧ HDMI пропадает на 40 нс, 1 мкс и 100 мкс — такт при этом идёт. Развёртка не должна сбиться ни на точку,
    // а ядро обязано запомнить провал (слово 50h, бит 28: по нему ESP пишет в журнал).
    uint32_t ctl0 = 0, ctl1 = 0;
    io_read(nullptr, 0x50 * 4, &ctl0, 1);
    for (uint64_t gap : {40000ull, 1000000ull, 100000000ull}) {
        advance(3000000000ull); q->lock_h = 0; advance(gap); q->lock_h = 1;
    }
    // То же с LOCK ФАПЧ процессора (1 мкс и 100 мкс): машина не должна уйти в сброс, провал — в бите 27.
    bool sys_reset = false;
    for (uint64_t gap : {1000000ull, 100000000ull}) {
        advance(3000000000ull); q->lock = 0; advance(gap / 2); sys_reset |= !q->h_rst_n; advance(gap / 2); sys_reset |= !q->h_rst_n; q->lock = 1;
    }
    advance(40000000000ull);
    io_read(nullptr, 0x50 * 4, &ctl1, 1);
    if (sys_reset || (ctl0 >> 27 & 1) || !(ctl1 >> 27 & 1)) { printf("FAIL pc_model2: провал LOCK процессора: сброс машины %d, слово 50h %08X -> %08X\n", sys_reset, ctl0, ctl1); return 1; }
    if (!raster_ok(3)) { printf("FAIL pc_model2: развёртка HDMI\n"); return 1; }
    if ((ctl0 >> 28 & 1) || !(ctl1 >> 28 & 1)) { printf("FAIL pc_model2: провал LOCK не запомнен (%08X, %08X)\n", ctl0, ctl1); return 1; }
    if (result == 1 && !m.error) printf("PASS pc_model2: ПЗУ дошло до конца (AA) через LINK\n");
    else printf("FAIL pc_model2: последний шаг %02X%s\n", m.post, result == 2 ? " — отказ в ПЗУ" : " — время вышло");
    delete q;
    return result == 1 && !m.error ? 0 : 1;
}
