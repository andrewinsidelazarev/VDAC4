// Проверка режима PAL на всей машине: процессор, PPU, звук, картридж, загрузчик и контроллер SDRAM из настоящих
// исходников, микросхема SDRAM — модель по командам и выводам. VDAC4 0.12.
//   nes_pal_test ROM КАДРОВ РЕЖИМ ФАЗА БЕЗ_ТЕМПА [пауза | ТАКТОВ]
//   слово «пауза» — паузы каждые 7 кадров, всё длиннее (кадр не успевает встать на место, важна только сумма);
//   число — одна пауза такой длины на 5-м кадре, как меню F1: видно, за сколько кадров привязка вернулась.
//   РЕЖИМ — 0 NTSC, 1 PAL; ФАЗА — на сколько тактов сдвинуто начало кадра HDMI; БЕЗ_ТЕМПА — 1: остановок нет.
//   слово swap — машина запускается в другом режиме, на 4-м кадре пауза, как в меню F1, смена режима (F9), сброс,
//   через 1 мс снова пауза; дальше игра идёт в РЕЖИМЕ. Последний кадр должен быть тот же, что при запуске в нём.
// Печатает: длину кадра игры в тактах; когда кадр игры встал на место; сколько кадров HDMI показано с границей
// старого и нового кадра, повторено или пропущено после этого; сумму всех пикселей и памяти — по ней видно, что
// остановки не изменили ход игры.
// Переменная NES_FILM — файл, куда пишутся все кадры подряд (256 x 240 байтов, номера цветов): сравнить картинку.
// С макросом LIGHT памяти SDRAM и загрузчика нет (верх — nes_pal_light): вчетверо быстрее, для привязки к HDMI.
#ifdef LIGHT
#include "Vnes_pal_light.h"
#define Top Vnes_pal_light
#else
#include "Vnes_pal_top.h"
#define Top Vnes_pal_top
#endif
#include "verilated.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
static VerilatedContext ctx; static Top q{&ctx};
static std::vector<uint8_t> ram(8 * 1024 * 1024, 0), px(256 * 240);
static uint32_t row[4], rv; static int64_t due = -1, off = -1; static uint64_t tick, clk, holds;
static unsigned frames, oldline = 999, nesframe; static uint64_t sum = 1469598103934665603ull, last_start, period_min = ~0ull, period_max;
static bool playing; static unsigned mark = 1000000;
static unsigned tag0[240], tag1[240];                      // номер кадра игры в начале и в конце каждой строки буфера
static uint64_t hd_start; static unsigned hd_len = 432000, hd_frame, hd_tag, hd_bad, hd_mixed, hd_prev, hd_repeat, hd_skip, hd_good_from;
static void mix(uint8_t b) { sum = (sum ^ b) * 1099511628211ull; }
static void hdmi() {                                       // чтение буфера: строка источника y — 720/224 строки HDMI
    const uint64_t t = clk - hd_start; const unsigned line = hd_len / 750;
    if (t % line == 0) {
        const unsigned l = unsigned(t / line);
        if (l < 720) { const unsigned y = l * 224 / 720 + 8;
            if (l == 0) { hd_tag = tag0[y]; hd_bad = 0; }
            if (tag0[y] != hd_tag || tag1[y] != hd_tag) hd_bad = 1; }
        if (l == 720 && playing) {
            if (hd_bad) { hd_mixed++; hd_good_from = hd_frame + 1; }
            else if (hd_prev && hd_tag == hd_prev) { hd_repeat++; hd_good_from = hd_frame + 1; }
            else if (hd_prev && hd_tag != hd_prev + 1) { hd_skip++; hd_good_from = hd_frame + 1; }
            hd_prev = hd_tag; hd_frame++;
        }
    }
    if (t + 1 == hd_len) { hd_start = clk + 1; q.hdmi_frame = !q.hdmi_frame; }
}
static void step(unsigned n) { while (n--) {
#ifdef LIGHT
    if (tick++ % 3) continue;
    static bool cr, cw, pr, pw;
    q.clk = 0; ctx.time(tick); q.eval();
    if (q.cpumem_read && !cr) q.cpumem_din = ram[q.cpumem_addr];
    if (q.cpumem_write && !cw) ram[q.cpumem_addr] = q.cpumem_dout;
    if (q.ppumem_read && !pr) q.ppumem_din = ram[q.ppumem_addr];
    if (q.ppumem_write && !pw) ram[q.ppumem_addr] = q.ppumem_dout;
    cr = q.cpumem_read; cw = q.cpumem_write; pr = q.ppumem_read; pw = q.ppumem_write;
    q.clkref = !q.clkref; q.clk = 1; ctx.time(tick + 1); q.eval();
#else
    q.fclk = 0; q.eval(); const bool c = tick % 3 == 0; q.clk = c; q.fclk = 1; ctx.time(tick); q.eval();
    const unsigned cmd = (q.O_sdram_cs_n << 3) | (q.O_sdram_ras_n << 2) | (q.O_sdram_cas_n << 1) | q.O_sdram_wen_n;
    const unsigned phys = (q.O_sdram_ba << 21) | (row[q.O_sdram_ba] << 10) | ((q.O_sdram_addr & 255) << 2);
    if (cmd == 3) row[q.O_sdram_ba] = q.O_sdram_addr & 2047;
    if (cmd == 4) for (unsigned i = 0; i < 4; i++) if (!(q.O_sdram_dqm & (1 << i))) ram[phys + i] = q.dq_output >> (8 * i);
    if (cmd == 5) { rv = 0; for (unsigned i = 0; i < 4; i++) rv |= uint32_t(ram[phys + i]) << (8 * i); due = tick + 2; }
    bool ch = false; if (int64_t(tick) == off) { q.dq_drive = 0; ch = true; }
    if (int64_t(tick) == due) { q.dq_input = rv; q.dq_drive = 1; off = tick + 1; ch = true; }
    if (ch) q.eval();
    tick++;
    if (!c) continue;
#endif
    clk++; if (playing) holds += q.pace_taken_out;
    if (q.cycle < 256 && q.scanline < 240) {
        px[q.scanline * 256 + q.cycle] = q.color;
        if (q.cycle == 0) tag0[q.scanline] = nesframe;
        if (q.cycle == 255) tag1[q.scanline] = nesframe;
    }
    if (q.scanline == 0 && oldline != 0) {
        nesframe++; tag0[0] = nesframe;
        if (playing && last_start && frames > mark) { const uint64_t p = clk - last_start; if (p < period_min) period_min = p; if (p > period_max) period_max = p; }
        last_start = clk;
    }
    if (q.scanline == 240 && oldline != 240 && playing) { for (auto b : px) mix(b); frames++;
        static FILE *film = getenv("NES_FILM") ? fopen(getenv("NES_FILM"), "wb") : nullptr;     // все кадры в файл
        if (film) { fwrite(px.data(), 1, px.size(), film); fflush(film); } }
    oldline = q.scanline;
    hdmi();
} }
int main(int argc, char **argv) {
    std::ifstream f(argv[1], std::ios::binary); std::vector<uint8_t> rom((std::istreambuf_iterator<char>(f)), {});
    const unsigned n = atoi(argv[2]), region = atoi(argv[3]), phase = atoi(argv[4]); const bool swap = argc > 6 && !strcmp(argv[6], "swap"), pauses = argc > 6 && !swap; const unsigned once = pauses ? atoi(argv[6]) : 0;
    q.region_pal = swap ? !region : region; q.pace_off = atoi(argv[5]); if (!region) hd_len = 360000;
#ifdef LIGHT
    q.reset_nes = 1; q.mapper_flags = (rom[7] & 0xf0) | (rom[6] >> 4) | (rom[6] & 1) << 14 | unsigned(rom[5] == 0) << 15;
    for (unsigned a = rom[4], b = 0; a > 1; a >>= 1) q.mapper_flags = (q.mapper_flags & ~0x700u) | ++b << 8;
    for (unsigned a = rom[5], b = 0; a > 1; a >>= 1) q.mapper_flags = (q.mapper_flags & ~0x3800u) | ++b << 11;
    step(24 + 3 * phase);
#else
    q.sys_resetn = 0; q.loading = 1; q.clk = 0; q.fclk = 0; q.eval(); step(24); q.sys_resetn = 1; step(14004);
    step(3 * phase); while (tick % 3) step(1);
    const size_t e1 = 16, e2 = 16 + rom[4] * 16384u; size_t i = 0;
    for (auto c : rom) { q.loader_do = c; q.loader_do_valid = 1; step(3); i++; if (i == e1 || i == e2 || i == rom.size()) { q.loader_do_valid = 0; step(12); } }
    q.loader_do_valid = 0; step(120); if (!q.loader_done || q.loader_fail) { puts("картридж не принят"); return 2; }
#endif
    const size_t prg = rom[4] * 16384u, chr = rom[5] * 8192u; memcpy(&ram[0], &rom[16], prg); memcpy(&ram[0x200000], &rom[16 + prg], chr);
    playing = true; nesframe = 1; last_start = 0; mark = n > 50 ? 45 : 1;
#ifdef LIGHT
    q.reset_nes = 0;
#else
    q.loading = 0;
#endif
    if (swap) {
        while (frames < 4) step(999);
        const uint64_t before = period_max;
        q.pause_req = 1; step(3 * 5000); if (!q.paused_out) { puts("ОШИБКА: нет паузы до смены"); return 1; }
        const unsigned at = q.scanline; q.region_pal = region;
        bool dropped = false; for (unsigned i = 0; i < 600; i++) { step(3); dropped |= !q.paused_out; }
        step(3 * 21000);                                    // 1 мс — столько ждёт NES.ELF
        if (!dropped || !q.paused_out) { printf("ОШИБКА: сброс %d, снова пауза %d\n", dropped, q.paused_out); return 1; }
        printf("смена: кадр до неё %llu тактов, строка паузы %u, после сброса строка %u\n", (unsigned long long)before, at, unsigned(q.scanline));
        q.pause_req = 0; last_start = 0; period_min = ~0ull; period_max = 0; frames = 0; oldline = 999;
    }
    while (frames < n) {
        step(999); const unsigned k = frames; 
#ifndef LIGHT
        q.keys[1] = (k >= 6 && k < 9) || (k >= 20 && k < 26) ? 1u << (40 - 32) : 0;
#endif
        static unsigned done; if (pauses && k != done && (once ? k == 5 : k % 7 == 3)) { done = k; q.pause_req = 1; step(3 * (once ? once : 5000 + 777 * k)); if (!q.paused_out) { puts("ОШИБКА: пауза"); return 1; } q.pause_req = 0; }
    }
    uint64_t last = 1469598103934665603ull; for (auto b : px) last = (last ^ b) * 1099511628211ull;
    for (size_t a = 0x300000; a < 0x400000; a++) mix(ram[a]);
    printf("последний кадр %016llx  ", (unsigned long long)last);
    printf("режим %u фаза %u темп %d пауза %d: кадров %u, кадр %llu...%llu тактов, остановок %.1f на кадр; HDMI: разрез %u, повтор %u, пропуск %u, чисто с кадра %u из %u; сумма %016llx\n",
        region, phase, !q.pace_off, pauses, frames, (unsigned long long)period_min, (unsigned long long)period_max, double(holds) / frames, hd_mixed, hd_repeat, hd_skip, hd_good_from, hd_frame, (unsigned long long)sum);
    fflush(stdout); _Exit(0);
}
