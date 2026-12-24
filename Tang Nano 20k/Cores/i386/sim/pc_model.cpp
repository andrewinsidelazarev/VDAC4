// SPDX-License-Identifier: Apache-2.0
// Модель ПК VDAC4 (22.12.2026): машина pc_core в Verilator и «ESP» рядом с ней.
//
// ЧТО ЗДЕСЬ НАСТОЯЩЕЕ. Машина — те же исходники, что идут в ПЛИС: процессор z386, контроллер памяти,
// диспетчер портов, буфер диска, VGA. Контроллер IDE — тот же pc_ide.c, что пойдёт в слой ESP.
// ЧТО МОДЕЛЬ. Микросхема памяти (sdram_sim.v) и сама ESP: вместо обмена по LINK эта программа держит связи
// pc_core напрямую — пишет таблицу портов, читает кольцо событий, отвечает на «ожидание», кладёт блоки
// диска. ESP здесь нарочно медленная (ключ lat — тактов процессора до ответа), как на плате.
//
// ХОД: сброс → ждём, пока машина очистит память → кладём тестовое ПЗУ в память мостом (как ESP кладёт BIOS)
// → отпускаем процессор → он идёт по шагам ПЗУ (sim/rom/test.S) и пишет их номера в порт 80h.
// Запуск — sim/run_model.py.
//
// РЕЖИМ СЕКУНДОМЕРА (слово speed первым ключом, запуск — sim/run_model.py --rom speed): вместо тестового ПЗУ
// идёт sim/rom/speed.S, модель по его отметкам в порту 80h считает, сколько тактов уходит на команду.
//
// ВТОРОЙ РЕЖИМ — ЗАГРУЗКА (слово boot первым ключом, запуск — sim/run_boot.py): в память кладутся настоящие
// BIOS и VGA BIOS, к контроллеру IDE подключён образ жёсткого диска из файла. Модель печатает коды POST,
// отладочный текст BIOS, команды диска и текст с экрана ПК, сохраняет кадры HDMI. Так видно, доходит ли
// машина до загрузки DOS, ещё до платы.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <deque>
#include <vector>
#include "Vpc_tb.h"
#include "Vpc_tb_sdram_sim.h"
#include "verilated.h"
extern "C" {
#include "pc_ide.h"
#include "pc_kbc.h"
#include "pc_cmos.h"
#include "pc_sb.h"
#include "pc_net.h"
#include "pc_nat.h"
#include "pc_iotab.h"
}

static Vpc_tb *top;
static uint64_t halves = 0;             // полупериодов clk2 от начала
static uint64_t cycles = 0;             // тактов процессора от начала
static double   hacc = 0;               // доля полупериода такта пикселей
static int      lat = 1000;             // задержка ответа ESP, тактов процессора (1000 — 30 мкс)
double sc_time_stamp() { return (double)halves; }

// ------------------------------------------------------------------ кадр машины по сигналу de: 640 точек в строке,
// строк столько, сколько в режиме ПК (400, 350 или 480). До 1280x720 их растягивает pc_scaler.sv — он во второй модели.
static std::vector<uint8_t> frame(640 * 480 * 3), shot(640 * 480 * 3);
static int px = 0, frames = 0, shot_frames = -1, shot_lines = 480;
static bool vs_prev = true, hclk_prev = false;
static void pixel() {
    if (top->de && px < 640 * 480) {
        frame[px * 3] = (top->rgb >> 16) & 0xff; frame[px * 3 + 1] = (top->rgb >> 8) & 0xff; frame[px * 3 + 2] = top->rgb & 0xff;
        px++;
    }
    if (vs_prev && !top->vs) {          // начало кадрового импульса: кадр закончен
        if (px == 640 * 400 || px == 640 * 350 || px == 640 * 480) { shot = frame; shot_frames = frames; shot_lines = px / 640; }
        frames++; px = 0;
    }
    vs_prev = top->vs;
}

// Полупериод clk2: фронт (rise) или спад. clk — вдвое медленнее, фронты совпадают. Такт, в котором машина рисует
// строки (37,125 МГц), идёт сам по себе: его полупериод — 1,778 полупериода clk2.
static void half(bool rise) {
    if (rise) top->clk = (halves / 2) % 2 == 0;
    top->clk2 = rise;
    hacc += 1.0;
    if (hacc >= 1.7777) { hacc -= 1.7777; top->hclk = !top->hclk; }
    top->eval();
    if (top->hclk && !hclk_prev) pixel();
    hclk_prev = top->hclk;
    halves++;
}
// Режим загрузки: отладочный текст BIOS. BIOS Bochs пишет его по букве в порты 402h (сведения) и 403h
// (отладка), а перед отказом — в 400h/401h. У машины этих портов нет (запись пропадает), модель подглядывает
// их прямо на шине процессора.
static bool boot = false, speed = false;
static std::string dbg_line;
static uint64_t mark_at[256];           // секундомер: такт записи каждой отметки в порт 80h
static bool mark_seen[256];
static int faults = 0;                  // сколько раз процессор уходил в обработку отказа
static bool io_stat = false;            // режим загрузки, PC_MODEL_IO=1: считать обращения к портам
static uint32_t io_hits[2][1024];       // [запись][порт 0…3FFh]
static void io_report() {
    printf("    порты:");
    for (int n = 0; n < 6; n++) {
        int best = -1, w = 0; uint32_t most = 0;
        for (int k = 0; k < 2; k++) for (int p = 0; p < 1024; p++) if (io_hits[k][p] > most) { most = io_hits[k][p]; best = p; w = k; }
        if (best < 0) break;
        printf(" %s %03Xh x%u;", w ? "запись" : "чтение", best, most);
        io_hits[w][best] = 0;
    }
    printf("\n");
    memset(io_hits, 0, sizeof io_hits);
}
static bool fault_prev = false;
// След переходов между сегментами кода (режим загрузки): последние 48 смен регистра CS — откуда и куда.
// При первом отказе процессора след печатается: по нему видно, кто привёл программу в место отказа.
struct cs_jump { uint16_t from_cs, to_cs; uint32_t from_ip, to_ip; uint64_t at; };
static cs_jump cs_trail[48];
static int cs_count = 0;
static uint16_t cs_prev = 0xffff;
static uint32_t ip_prev = 0;
static void cs_trace() {
    if (top->dbg_cs != cs_prev) {
        cs_trail[cs_count++ % 48] = {cs_prev, top->dbg_cs, ip_prev, top->dbg_eip, cycles};
        cs_prev = top->dbg_cs;
    }
    ip_prev = top->dbg_eip;
}
// PC_MODEL_PROF=1: на что уходят такты процессора. Считается в каждом такте, печатается раз в секунду машины.
//   ждёт память   — микропрограмма стоит, пока кэш данных или память не ответят (stall_mem);
//   нет кода      — очередь команд пуста: процессор ждёт выборку кода;
//   кэш кода      — промахи (строку берут из SDRAM) и такты, занятые ими;
//   кэш данных    — чтения мимо кэша и записи (каждая запись идёт в SDRAM) с их тактами;
//   шина          — такты автомата машины в записи/чтении VGA по плоскостям и в выборке строк видео.
static bool prof = false;
static struct { uint64_t cycles, stall_mem, pf_empty, ic_cycles, ic_miss, dc_rd_cycles, dc_rd_miss, dc_rd, dc_wr_cycles, dc_wr, vga, video; } pf;
static int ic_prev = 0, dc_prev = 0;
static void prof_cycle() {
    pf.cycles++;
    if (top->dbg_stall_mem) pf.stall_mem++;
    if (top->dbg_pf_empty) pf.pf_empty++;
    const int ic = top->dbg_ic_state, dc = top->dbg_dc_state, bus = top->dbg_bus_state;
    if (ic >= 2 && ic != 5) pf.ic_cycles++;                       // MISS, ISSUE, COLLECT, LOOK_WAIT, READOUT, RETURN
    if (ic == 2 && ic_prev != 2) pf.ic_miss++;
    if (dc == 1 && dc_prev == 0) pf.dc_rd++;                       // IDLE -> LOOK: чтение через кэш
    if ((dc == 2 || dc == 3) && !top->dbg_dc_write) { pf.dc_rd_cycles++; if (dc == 2 && dc_prev == 1) pf.dc_rd_miss++; }
    if (dc == 6 || (dc == 2 && top->dbg_dc_write)) { pf.dc_wr_cycles++; if (dc_prev == 0) pf.dc_wr++; }
    if (bus >= 8 && bus != 12 && bus != 13 && bus != 14) pf.vga++;  // VGA_R/W_*: плоскостной доступ
    if (bus == 12) pf.video++;                                      // VIDEO_WAIT: строка картинки для HDMI
    ic_prev = ic; dc_prev = dc;
}
static pc_sb_t sb;
static int events;
static void prof_report() {
    const double c = pf.cycles ? (double)pf.cycles : 1.0;
    printf("    звук: прерываний Sound Blaster %u, байтов %u, записей в кольце %d\n", sb.irqs, sb.bytes, events);
    printf("    профиль за %.0f мс: ждёт память %.0f%%, нет кода %.0f%%; кэш кода: промахов %llu (%.0f%% тактов); "
           "кэш данных: чтений %llu, мимо %llu (%.0f%%), записей %llu (%.0f%%); VGA по плоскостям %.0f%%, строки видео %.0f%%\n",
           c / 33000.0, 100 * pf.stall_mem / c, 100 * pf.pf_empty / c, (unsigned long long)pf.ic_miss, 100 * pf.ic_cycles / c,
           (unsigned long long)pf.dc_rd, (unsigned long long)pf.dc_rd_miss, 100 * pf.dc_rd_cycles / c,
           (unsigned long long)pf.dc_wr, 100 * pf.dc_wr_cycles / c, 100 * pf.vga / c, 100 * pf.video / c);
    memset(&pf, 0, sizeof pf);
}
// Кадры игры: Doom рисует в невидимую страницу VGA и показывает её записью адреса начала экрана (регистр 0Ch
// контроллера CRTC, порт 3D4h словом). Такт каждой такой записи — время кадра. Демо в режиме -timedemo идёт
// всегда одинаково, поэтому время до кадра номер N прямо сравнивает два варианта машины.
static int game_frames = 0;
static uint64_t frame_first = 0, frame_last = 0;
static void frame_flip() {
    if (!top->dbg_io || !top->dbg_io_wr || (top->dbg_port & 0xfffc) != 0x3d4 || (top->dbg_be & 3) != 3) return;
    if ((top->dbg_wdata & 0xff) != 0x0c) return;
    game_frames++;
    if (game_frames == 1) frame_first = cycles;
    printf("  кадр игры %d: %.1f мс (+%.1f мс)\n", game_frames, cycles / 33000.0, game_frames > 1 ? (cycles - frame_last) / 33000.0 : 0.0);
    frame_last = cycles;
    fflush(stdout);
}
static void debug_ports() {
    if (boot) cs_trace();
    if (prof) { prof_cycle(); frame_flip(); }
    if (top->dbg_fault && !fault_prev) {
        faults++;
        if (boot && faults <= 10) {
            // код у места отказа — из памяти модели (адрес — как в реальном режиме: сегмент * 16 + смещение)
            auto &mem = top->__PVT__pc_tb__DOT__chip->mem;
            const uint32_t at = ((uint32_t)top->dbg_cs << 4) + top->dbg_eip;
            printf("  отказ процессора на %04X:%08X  (%.1f мс); код:", top->dbg_cs, top->dbg_eip, cycles / 33000.0);
            for (uint32_t a = at - 8; a < at + 16; a++) printf("%s%02X", a == at ? " [" : " ", (unsigned)((mem[(a & 0x7fffff) >> 2] >> (8 * (a & 3))) & 0xff));
            printf(" ]\n");
            // таблица описателей, как её видит процессор (GDTR), и что лежит по этому адресу в памяти
            const uint32_t g = top->dbg_gdt_base;
            printf("    GDTR: база %08X, предел %04X; селектор %04X; память таблицы:", g, top->dbg_gdt_limit, top->dbg_selector);
            for (uint32_t a = g; a < g + 32; a++) printf("%s%02X", (a - g) % 8 == 0 ? " | " : " ", (unsigned)((mem[(a & 0x7fffff) >> 2] >> (8 * (a & 3))) & 0xff));
            printf("\n");
            if (faults == 1) {
                printf("    след смен сегмента кода (старые сверху):\n");
                for (int i = cs_count > 48 ? cs_count - 48 : 0; i < cs_count; i++) {
                    const cs_jump &j = cs_trail[i % 48];
                    printf("      %04X:%04X -> %04X:%04X  (%.3f мс)\n", j.from_cs, j.from_ip, j.to_cs, j.to_ip, j.at / 33000.0);
                }
            }
            fflush(stdout);
        }
    }
    fault_prev = top->dbg_fault;
    // PC_MODEL_IO=1: счёт обращений к портам между отчётами — видно, какой порт программа опрашивает в ожидании
    if (io_stat && top->dbg_io) {
        const int b = top->dbg_port & 0xfffc;
        for (int lane = 0; lane < 4; lane++)
            if (top->dbg_be >> lane & 1) io_hits[top->dbg_io_wr ? 1 : 0][(b + lane) & 0x3ff]++;
    }
    if (!top->dbg_io || !top->dbg_io_wr) return;
    const int base = top->dbg_port & 0xfffc;
    for (int lane = 0; lane < 4; lane++) {
        if (!(top->dbg_be >> lane & 1)) continue;
        const int port = base + lane;
        const uint8_t c = (uint8_t)(top->dbg_wdata >> (8 * lane));
        if (speed) {
            if (port == 0x80) {
                if (mark_seen[c]) printf("  отметка %02X повторно: такт %llu (программа на %04X:%08X)\n", c,
                                         (unsigned long long)cycles, top->dbg_cs, top->dbg_eip);
                if (getenv("PC_MODEL_MARKS")) {                 // отладка самого ПЗУ: все отметки и память у кода
                    auto &mem = top->__PVT__pc_tb__DOT__chip->mem;
                    printf("  отметка %02X: такт %llu, %04X:%08X; память 00000h: %08X %08X %08X, 10000h: %08X %08X %08X\n", c,
                           (unsigned long long)cycles, top->dbg_cs, top->dbg_eip, mem[0], mem[1], mem[2],
                           mem[0x4000], mem[0x4001], mem[0x4002]);
                }
                mark_at[c] = cycles; mark_seen[c] = true;
            }
            continue;
        }
        if (port == 0x402 || port == 0x403) {
            if (c == '\n') { printf("  BIOS: %s\n", dbg_line.c_str()); dbg_line.clear(); fflush(stdout); }
            else if (c >= 32 && c < 127) dbg_line += (char)c;
        } else if (port == 0x400 || port == 0x401) {
            printf("  BIOS: ОТКАЗ (запись в порт %03Xh), такт %llu\n", port, (unsigned long long)cycles); fflush(stdout);
        }
    }
}
// Такт процессора: входы, выставленные перед вызовом, действуют на его первом фронте.
// Счёт обращений к SDRAM (24.12.2026). Каждое обращение сейчас открывает строку микросхемы (ACTIVE) и закрывает её.
// Считаем, сколько обращений попало бы в уже открытую строку, если строки не закрывать: «по банкам» — у каждого из
// четырёх банков микросхемы своя открытая строка (банк — биты адреса 22:21, как сейчас); «вперемежку» — банк берётся
// из битов 11:10 адреса, так что четыре соседних килобайта лежат в разных банках.
static struct { uint64_t rd, wr, ref, words, hit_bank, hit_mix, from = 0; uint32_t row_bank[4], row_mix[4]; bool on = false; } ram_st;
static void ram_stat() {
    if (top->dbg_mref) { ram_st.ref++; for (int i = 0; i < 4; i++) ram_st.row_bank[i] = ram_st.row_mix[i] = ~0u; }   // регенерация закрывает все строки
    if (!top->dbg_mrd && !top->dbg_mwr) return;
    const uint32_t a = top->dbg_maddr;
    if (top->dbg_mrd) { ram_st.rd++; ram_st.words += top->dbg_mwords; } else { ram_st.wr++; ram_st.words++; }
    const uint32_t b1 = a >> 21 & 3, r1 = a >> 10, b2 = a >> 10 & 3, r2 = a >> 12;
    if (ram_st.row_bank[b1] == r1) ram_st.hit_bank++; else ram_st.row_bank[b1] = r1;
    if (ram_st.row_mix[b2] == r2) ram_st.hit_mix++; else ram_st.row_mix[b2] = r2;
}
static void ram_report() {
    const double ms = (cycles - ram_st.from) / 33000.0; const uint64_t n = ram_st.rd + ram_st.wr;
    if (!n || ms <= 0) return;
    printf("SDRAM за %.1f мс: обращений %llu (%.2f млн/с): чтений %llu, записей %llu, слов %llu; регенераций %llu\n", ms,
           (unsigned long long)n, n / ms / 1000.0, (unsigned long long)ram_st.rd, (unsigned long long)ram_st.wr, (unsigned long long)ram_st.words, (unsigned long long)ram_st.ref);
    printf("  в открытую строку попало бы: по банкам %.1f %% (открытий строк %.2f млн/с), вперемежку %.1f %% (%.2f млн/с)\n",
           100.0 * ram_st.hit_bank / n, (n - ram_st.hit_bank) / ms / 1000.0, 100.0 * ram_st.hit_mix / n, (n - ram_st.hit_mix) / ms / 1000.0);
}
static void clk_cycle() { half(true); half(false); half(true); half(false); cycles++; debug_ports(); ram_stat(); }

// ------------------------------------------------------------------ «ESP»: связи pc_core
static void tab_write(uint16_t port, uint32_t word) {
    top->tab_we = 1; top->tab_wa = port; top->tab_wd = word; clk_cycle(); top->tab_we = 0;
}
static uint32_t ring_get(int idx) {
    top->ring_ra = idx; top->link_rclk = 1; top->eval(); top->link_rclk = 0; top->eval();
    return top->ring_rd;
}
static uint16_t buf_read(int idx) {
    top->buf_ra = idx; top->link_rclk = 1; top->eval(); top->link_rclk = 0; top->eval();
    return top->buf_rd;
}
// Мост памяти: слово в SDRAM по адресу addr (как ESP кладёт BIOS)
static void bridge_write(uint32_t addr, uint32_t data) {
    top->dma_req = 1; top->dma_wr = 1; top->dma_addr = addr; top->dma_data = data;
    for (int i = 0; ; i++) {
        top->eval();
        const bool grant = top->dma_grant;
        clk_cycle();
        if (grant) break;
        if (i > 100000) { printf("ОШИБКА: мост памяти не получил доступ\n"); exit(2); }
    }
    top->dma_req = 0;
    for (int i = 0; !top->dma_done; i++) {
        clk_cycle();
        if (i > 1000) { printf("ОШИБКА: мост памяти не дождался конца записи\n"); exit(2); }
    }
    clk_cycle();
}
// Мост памяти: 8 слов из SDRAM
static void bridge_read8(uint32_t addr, uint32_t *out) {
    top->dma_req = 1; top->dma_wr = 0; top->dma_addr = addr;
    for (int i = 0; ; i++) {
        top->eval();
        const bool grant = top->dma_grant;
        clk_cycle();
        if (grant) break;
        if (i > 100000) { printf("ОШИБКА: мост памяти не получил доступ\n"); exit(2); }
    }
    top->dma_req = 0;
    for (int got = 0, i = 0; got < 8; i++) {
        if (top->dma_done) out[got++] = top->mem_word;
        clk_cycle();
        if (i > 1000) { printf("ОШИБКА: мост памяти не дождался слов\n"); exit(2); }
    }
}

// ------------------------------------------------------------------ устройства на «ESP»
static pc_ide_t ide;
static uint8_t disk[64 * 512];
static int disk_reads = 0, irq14 = 0;
static int blk_read(void *, uint32_t lba, uint32_t n, uint8_t *d) { memcpy(d, disk + lba * 512, n * 512); disk_reads += n; return 0; }
static int blk_write(void *, uint32_t lba, uint32_t n, const uint8_t *d) { memcpy(disk + lba * 512, d, n * 512); return 0; }
static void hw_tab_set(void *, uint16_t port, uint8_t v) { tab_write(port, (pc_iotab_default[port] & 0x3ff00u) | v); }
static void hw_irq(void *, int line) { if (line == 14) irq14++; top->esp_irq = 1u << line; clk_cycle(); top->esp_irq = 0; }
static void hw_irq_drop(void *, int line) { top->esp_irq_drop = 1u << line; clk_cycle(); top->esp_irq_drop = 0; }
static void hw_status(void *, uint8_t st) { top->buf_st_we = 1; top->buf_st_d = st; clk_cycle(); top->buf_st_we = 0; }
static void hw_buf_put(void *, const uint16_t *w, int n) {
    for (int i = 0; i < n; i++) { top->buf_mem_we = 1; top->buf_mem_wa = i; top->buf_mem_wd = w[i]; clk_cycle(); }
    top->buf_mem_we = 0;
}
static void hw_buf_get(void *, uint16_t *w, int n) { for (int i = 0; i < n; i++) w[i] = buf_read(i); }
static void hw_buf_start(void *, int words, uint8_t end) {
    top->buf_ctl_we = 1; top->buf_ctl_d = 1u << 24 | (uint32_t)end << 16 | (uint32_t)words; clk_cycle(); top->buf_ctl_we = 0;
}

// Сетевая карта и её буфер в ПЛИС. Кадры: в прогоне тестового ПЗУ — обратно в карту («эхо»), в режиме загрузки с
// PC_MODEL_NET=1 — в настоящую сеть через pc_nat.c и сокеты Windows (win_net.cpp).
static void hw_net_tab(void *, uint16_t port, const uint32_t *e, int n) { for (int i = 0; i < n; i++) tab_write((uint16_t)(port + i), e[i]); }
static void hw_net_put(void *, const uint16_t *w, int n) {
    for (int i = 0; i < n; i++) { top->net_mem_we = 1; top->buf_mem_wa = i; top->buf_mem_wd = w[i]; clk_cycle(); }
    top->net_mem_we = 0;
}
static void hw_net_get(void *, uint16_t *w, int n) {
    for (int i = 0; i < n; i++) { top->buf_ra = i; top->link_rclk = 1; top->eval(); top->link_rclk = 0; top->eval(); w[i] = top->net_rd; }
}
static void hw_net_start(void *, int words) { top->net_ctl_we = 1; top->buf_ctl_d = 1u << 24 | (uint32_t)words; clk_cycle(); top->net_ctl_we = 0; }
pc_nat_host_t win_net(uint32_t (*millis)(void *), int (*room)(void *), void (*frame)(void *, const uint8_t *, int));
static pc_net_t net; static pc_nat_t nat; static bool net_on = false, net_nat = false; static std::deque<std::vector<uint8_t>> net_in;
static uint32_t net_ms(void *) { return (uint32_t)(cycles / 33000); }
static int net_room(void *) { return 16 - (int)net_in.size(); }
static void net_frame(void *, const uint8_t *f, int n) { net_in.emplace_back(f, f + n); printf("  кадр к ПК: %d байт  (%.1f мс)\n", n, cycles / 33000.0); }
static void net_tx(void *, const uint8_t *f, int n) {
    printf("  кадр от ПК: %d байт  (%.1f мс)\n", n, cycles / 33000.0);
    if (net_nat) pc_nat_guest(&nat, f, n); else net_in.emplace_back(f, f + n);
}
static void net_init(const pc_hw_t *hw, bool real) {
    static const uint8_t mac[6] = {0x02, 0x56, 0x44, 0x34, 0x86, 0x01};
    static uint8_t mem[PC_NAT_TCP * (PC_NAT_OUT + PC_NAT_IN)];
    net_on = true; net_nat = real;
    if (real) { const pc_nat_host_t h = win_net(net_ms, net_room, net_frame); pc_nat_init(&nat, &h, mem); }
    pc_net_init(&net, hw, mac, net_tx, nullptr);
}
static void net_service() {                             // принятые кадры — в кольцо карты, пока есть место
    while (!net_in.empty() && pc_net_room(&net, (int)net_in.front().size())) { pc_net_rx(&net, net_in.front().data(), (int)net_in.front().size()); net_in.pop_front(); }
}

static pc_kbc_t kbc;
static pc_cmos_t cmos;
static int a20_calls = 0, reset_calls = 0;
static void hw_a20(void *, int on) { a20_calls++; top->kbc_a20 = on; }
static void hw_cpu_reset(void *) { reset_calls++; top->esp_reset = 1; clk_cycle(); top->esp_reset = 0; }
static void hw_now(void *, pc_time_t *t) { t->year = 2026; t->month = 12; t->day = 22; t->hour = 3; t->minute = 0; t->second = 0; t->weekday = 3; }
// звук: Sound Blaster и шкала времени — тот же код, что в слое ESP; память ПК читает мост машины
static pc_sound_t snd;
static uint64_t now8() { static uint64_t t = 0; t += (top->now - (uint32_t)t) & 0xffffff; return t; }
static int sb_mem(void *, uint32_t at, uint8_t *d, uint32_t n) {
    for (uint32_t got = 0; got < n; ) {
        uint32_t w[8];
        const uint32_t base = (at + got) & ~31u;
        bridge_read8(base, w);
        for (uint32_t k = (at + got) - base; k < 32 && got < n; k++, got++) d[got] = (uint8_t)(w[k >> 2] >> (8 * (k & 3)));
    }
    return 0;
}
// PC_MODEL_MOUSE: «мс:dx,dy,кнопки;…» — движения мыши (вверх — плюс)
struct mouse_move { uint64_t at; int dx, dy, buttons; };
static std::vector<mouse_move> mouse;
static size_t mouse_next = 0;
static int post_last = 0, waits = 0, result = 0;      // result: 1 — прошло, 2 — отказ
static uint8_t task[8];                 // режим загрузки: что процессор записал в 1F1h…1F7h
static int ide_log = 0, post_log = 0, unknown_waits = 0;
static uint64_t wait_cycles = 0;

// PC_MODEL_SND=ПУТЬ — записать звук ПК в файлы: ПУТЬ.raw — готовый звук (48 000 Гц, 16 бит, моно), посчитан как в
// звуковой задаче слоя (запас 30 мс, нормализатор громкости, пересчёт частоты, ограничитель); ПУТЬ.txt — команды карты и DMA
// со временем; ПУТЬ.dac — каждый отсчёт Sound Blaster: номер отсчёта шкалы и значение. Разбор — sim/snd_check.py.
#include "pc_resample.h"
#include "pc_level.h"
static FILE *snd_raw, *snd_txt, *snd_dac;
static void sound_files() {
    const char *p = getenv("PC_MODEL_SND");
    if (!p) return;
    const std::string base = p;
    snd_raw = fopen((base + ".raw").c_str(), "wb");
    snd_txt = fopen((base + ".txt").c_str(), "wb");
    snd_dac = fopen((base + ".dac").c_str(), "wb");
}
static void sound_write() {
    static md_rs_t rs;
    static pc_level_t loud;
    static bool first = true;
    if (first) { md_rs_reset(&rs); md_rs_set_step(&rs, PC_SND_RATE, 0.0f); pc_level_reset(&loud); first = false; }
    static uint32_t dac_seen = 0;
    for (; dac_seen != snd.dac_w; dac_seen = (dac_seen + 1) & (PC_SND_DACQ - 1)) {
        const int32_t rec[2] = {(int32_t)snd.dacq[dac_seen].at, snd.dacq[dac_seen].value};
        fwrite(rec, 4, 2, snd_dac);
    }
    const uint64_t now = pc_snd_sample(now8()), lat30 = PC_SND_RATE * 30 / 1000;
    static float mono[256], spk[256], out[320 * 2];
    while (snd.pos + 256 + lat30 <= now) {
        pc_snd_render(&snd, mono, spk, 256);
        pc_level_block(&loud, mono, spk, 256);
        const unsigned n = pc_rs_process(&rs, mono, 256, out, 320);
        for (unsigned i = 0; i < n; i++) { const int16_t v = (int16_t)(out[2 * i] * 32767.0f); fwrite(&v, 2, 1, snd_raw); }
    }
    static uint64_t flushed = 0;
    if (cycles - flushed > 33000000) { flushed = cycles; fflush(snd_raw); fflush(snd_txt); fflush(snd_dac); }
}
static void sound_log(const char *what, int port, int v) {
    static int lines = 0;
    if (snd_txt && lines < 2000000) { lines++; fprintf(snd_txt, "%.3f %s %03X %02X\n", cycles / 33000.0, what, port, v); }
}

static void sound_init() { sound_files(); pc_snd_init(&snd); static pc_hw_t h; h = kbc.hw; pc_sb_init(&sb, &h, &snd, sb_mem, nullptr); pc_sb_reset(&sb); }
static void event(uint32_t ev) {
    const int kind = ev >> 30, port = (ev >> 20) & 0x3ff, data = ev & 0xff;
    events++;
    if (boot && kind == 0 && port >= 0x1f1 && port <= 0x1f7) {      // журнал команд диска
        task[port - 0x1f0] = (uint8_t)data;
        if (port == 0x1f7 && ide_log < 400) {
            ide_log++;
            printf("  диск: команда %02X, счётчик %02X, адрес %02X %02X %02X, устройство %02X  (%.1f мс)\n", data,
                   task[2], task[3], task[4], task[5], task[6], cycles / 33000.0);
            fflush(stdout);
        }
    }
    if (boot && kind == 0 && port == 0x80) {
        if (data != post_last && post_log < 300) {
            post_log++;
            printf("  POST %02X  (%.1f мс)\n", data, cycles / 33000.0); fflush(stdout);
        }
        post_last = data;
    } else if (speed && kind == 0 && port == 0x80) {
        post_last = data;
        if (data == 0x7f) result = 1;                 // секундомер: ПЗУ прошло все опыты
    } else if (kind == 0 && port == 0x80) {
        post_last = data;
        printf("  шаг %02X  (такт %llu, %.1f мс)\n", data, (unsigned long long)cycles, cycles / 33000.0);
        fflush(stdout);
        if (data == 0xaa) result = 1;
        if (data == 0xee || data == 0xef) result = 2;
        // по кодам ПЗУ «нажимаем» клавиши: коды набора 2, как их шлёт клавиатура
        if (data == 0x10) { const uint8_t a[] = {0x1c}; pc_kbc_key(&kbc, a, 1); }
        if (data == 0x11) { const uint8_t e[] = {0x5a}; pc_kbc_key(&kbc, e, 1); }
    } else if (kind == 0 && port == 0x70) pc_cmos_index(&cmos, data);
    else if (kind == 0 && port == 0x71) {
        if (cmos.index == 0x0F) { printf("  CMOS 0Fh (куда после сброса) = %02X  (%.1f мс)\n", data, cycles / 33000.0); fflush(stdout); }
        pc_cmos_write(&cmos, data);
    }
    else if (kind == 0 && ((port >= 0x1f1 && port <= 0x1f7) || port == 0x3f6)) pc_ide_write(&ide, port, data);
    else if (kind == 2) { if (port == 0x1f0) pc_ide_block_done(&ide, data & 1); else pc_net_block_done(&net, data & 1); }
    else if (kind == 0 && net_on && pc_net_owns((uint16_t)port)) pc_net_write(&net, (uint16_t)port, (uint8_t)data);
    else if (kind == 0 && pc_sb_owns((uint16_t)port)) { sound_log("запись", port, data); pc_sb_write(&sb, now8(), (uint16_t)port, (uint8_t)data); }
    else if (kind == 0) {
        if (port == 0x388 || port == 0x389 || (port >= 0x220 && port <= 0x229) || port == 0x61 || port == 0x42 || port == 0x43) sound_log("запись", port, data);
        pc_snd_event(&snd, now8(), (uint16_t)port, (uint8_t)data);
    }
}
// Раз в такт: дочитать кольцо, потом ответить на «ожидание» (в таком порядке — как обязана ESP).
static void service() {
    static uint64_t sb_at = 0;
    if (cycles >= sb_at) {                                       // раз в миллисекунду — как рабочая задача слоя
        sb_at = cycles + 33000;
        const uint32_t irqs = sb.irqs;
        if (sb.playing) pc_sb_run(&sb, now8());
        if (sb.irqs != irqs) sound_log("прерывание", 0x22e, (int)(sb.irqs & 255));
        if (net_nat) pc_nat_poll(&nat);
        if (snd_raw) sound_write();
        else { snd.ev_r = snd.ev_w; snd.dac_r = snd.dac_w; }     // звук никто не слушает
        if (mouse_next < mouse.size() && cycles >= mouse[mouse_next].at && pc_kbc_mouse_ready(&kbc)) {
            const mouse_move &e = mouse[mouse_next++];
            printf("  мышь: %d,%d кнопки %d  (%.1f мс)\n", e.dx, e.dy, e.buttons, cycles / 33000.0);
            pc_kbc_mouse(&kbc, e.dx, e.dy, e.buttons);
        }
    }
    if (net_on && !net_in.empty()) net_service();
    if (top->ring_rp == top->ring_wp && !(top->wait_word >> 31)) return;
    for (int i = 0; i < lat; i++) clk_cycle();                   // ESP заметила не сразу
    while (top->ring_rp != top->ring_wp) {
        const uint32_t ev = ring_get(top->ring_rp);
        top->ring_rp = (top->ring_rp + 1) & 511;
        event(ev);
    }
    if (top->wait_word >> 31) {
        const uint32_t w = top->wait_word;
        const int port = (w >> 16) & 0x3ff, wr = (w >> 30) & 1;
        const uint64_t t0 = cycles;
        uint8_t resp = 0xff;
        if (!wr && port == 0x71) resp = pc_cmos_read(&cmos);
        if (!wr && port == 0x60) resp = pc_kbc_read(&kbc);
        if (wr && (port == 0x60 || port == 0x64)) pc_kbc_write(&kbc, port, w & 0xff);
        if (pc_sb_owns((uint16_t)port)) { if (wr) pc_sb_write(&sb, now8(), (uint16_t)port, (uint8_t)w); else resp = pc_sb_read(&sb, (uint16_t)port); sound_log(wr ? "запись" : "чтение", port, wr ? w & 255 : resp); }
        if (wr && port == 0x1f6) { task[6] = (uint8_t)w; pc_ide_select(&ide, w & 0xff); }
        const bool to_net = net_on && pc_net_owns((uint16_t)port);
        if (to_net) { if (wr) pc_net_write(&net, (uint16_t)port, (uint8_t)w); else resp = pc_net_read(&net, (uint16_t)port); }
        if (!to_net && !pc_sb_owns((uint16_t)port) && !((!wr && (port == 0x71 || port == 0x60)) || (wr && (port == 0x60 || port == 0x64 || port == 0x1f6)))) {
            if (boot && unknown_waits < 40)
                printf("  ожидание без устройства: %s порта %03Xh  (%.1f мс)\n", wr ? "запись" : "чтение", port, cycles / 33000.0);
            unknown_waits++;
        }
        top->resp_stb = 1; top->resp_data = resp; clk_cycle(); top->resp_stb = 0;
        waits++; wait_cycles += cycles - t0 + lat;
    }
}

// ------------------------------------------------------------------ режим загрузки
static std::vector<uint8_t> hdd;        // образ диска целиком в памяти: файл модель не меняет
static int disk_writes = 0;
static int hdd_read(void *, uint32_t lba, uint32_t n, uint8_t *d) {
    memcpy(d, hdd.data() + (size_t)lba * 512, (size_t)n * 512); disk_reads += n; return 0;
}
static int hdd_write(void *, uint32_t lba, uint32_t n, const uint8_t *d) {
    memcpy(hdd.data() + (size_t)lba * 512, d, (size_t)n * 512); disk_writes += n; return 0;
}
static std::vector<uint8_t> cd_image;   // образ компакт-диска (переменная окружения PC_MODEL_CD), секторы по 2048 байт
static int cd_reads = 0;
static int cd_read(void *, uint32_t lba, uint32_t n, uint8_t *d) {
    memcpy(d, cd_image.data() + (size_t)lba * 2048, (size_t)n * 2048); cd_reads += n; return 0;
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
// Текст с экрана ПК: 80x25 знаков по адресу B8000h, прямо из памяти модели SDRAM.
static std::string screen_text() {
    auto &mem = top->__PVT__pc_tb__DOT__chip->mem;
    std::string all;
    int last = 0;
    std::vector<std::string> rows;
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
    for (int row = 0; row < last; row++) all += "    | " + rows[row] + "\n";
    return all;
}
static void save_frame(const char *out_dir, int index) {
    char name[512];
    snprintf(name, sizeof name, "%s/boot_%03d.ppm", out_dir, index);
    FILE *o = fopen(name, "wb");
    if (o) { fprintf(o, "P6\n640 %d\n255\n", shot_lines); fwrite(shot.data(), 1, 640 * 3 * shot_lines, o); fclose(o); }
}
struct key_event { uint64_t at; std::vector<uint8_t> codes; };

// ------------------------------------------------------------------ старт с середины
// PC_MODEL_SNAP=ФАЙЛ — снимок быстрого эмулятора (pc_fast.cpp, snap=): память, экран, таблица портов и устройства. Модель идёт в
// сто раз медленнее платы, поэтому к нужной минуте работы ПК её приводит эмулятор, а схему проверяем уже с этого места.
// Регистры процессора загрузит программа из снимка (sim/rom/snap.S): на неё указывает вектор сброса.
static void snap_load(const char *path, std::vector<uint8_t> &disk) {
    FILE *f = fopen(path, "rb");
    uint32_t head[8];
    if (!f || fread(head, 4, 8, f) != 8 || head[0] != 0x50414E53 || head[1] != sizeof ide || head[2] != sizeof kbc || head[3] != sizeof cmos) {
        printf("снимок %s не подходит\n", path); exit(2);
    }
    auto &mem = top->__PVT__pc_tb__DOT__chip->mem;
    std::vector<uint32_t> ram(8 * 1024 * 1024 / 4), planes(65536), tab(1024);
    static pc_ide_t i2; static pc_kbc_t k2; static pc_cmos_t c2;
    bool ok = fread(ram.data(), 4, ram.size(), f) == ram.size() && fread(planes.data(), 4, 65536, f) == 65536 && fread(tab.data(), 4, 1024, f) == 1024 &&
              fread(&i2, sizeof i2, 1, f) == 1 && fread(&k2, sizeof k2, 1, f) == 1 && fread(&c2, sizeof c2, 1, f) == 1;
    for (uint32_t i = 0; i < 0x780000 / 4; i++) mem[i] = ram[i];
    for (uint32_t i = 0; i < 65536; i++) mem[0x780000 / 4 + i] = planes[i];         // плоскости экрана — последние 512 КБ микросхемы
    i2.hw = ide.hw; k2.hw = kbc.hw; c2.now = cmos.now; c2.ctx = cmos.ctx;
    for (int i = 0; i < 2; i++) i2.unit[i].blk = ide.unit[i].blk;
    ide = i2; kbc = k2; cmos = c2;
    for (uint32_t i = 0; i < head[4] && ok; i++) {
        uint32_t lba;
        ok = fread(&lba, 4, 1, f) == 1 && fread(disk.data() + (size_t)lba * 512, 512, 1, f) == 1;
    }
    fclose(f);
    if (!ok) { printf("снимок %s оборван\n", path); exit(2); }
    for (int i = 0; i < 1024; i++) tab_write((uint16_t)i, tab[i]);
    top->kbc_a20 = head[5] != 0;
    hw_status(nullptr, (uint8_t)head[6]);
    printf("снимок %s: изменённых секторов %u\n", path, head[4]);
}

// pc_model boot ПАПКА ТАКТОВ ЗАДЕРЖКА BIOS VGABIOS ДИСК [КЛАВИШИ [ДО_ТЕКСТА]]
//   КЛАВИШИ — «мс:код.код,мс:код…» (коды набора 2, шестнадцатеричные), «-» — без клавиш;
//   ДО_ТЕКСТА — остановиться, когда эта строка появится на экране ПК (итог PASS).
static int main_boot(int argc, char **argv) {
    if (argc < 8) { printf("pc_model boot OUT MAX_CYCLES LAT BIOS VGABIOS HDD [KEYS [UNTIL]]\n"); return 2; }
    const char *out_dir = argv[2];
    const uint64_t max_cycles = strtoull(argv[3], nullptr, 10);
    lat = atoi(argv[4]);
    const std::vector<uint8_t> bios = load_file(argv[5]), vga = load_file(argv[6]);
    hdd = load_file(argv[7]);
    std::vector<key_event> keys;
    if (argc > 8 && strcmp(argv[8], "-")) {
        for (const char *p = argv[8]; *p; ) {
            key_event k; char *e;
            k.at = (uint64_t)(strtod(p, &e) * 33000.0); p = e;
            while (*p == ':' || *p == '.') { k.codes.push_back((uint8_t)strtoul(p + 1, &e, 16)); p = e; }
            keys.push_back(k);
            if (*p == ',') p++;
        }
    }
    const std::string until = argc > 9 ? argv[9] : "";
    if (const char *p = getenv("PC_MODEL_MOUSE")) {
        while (*p) {
            char *e; mouse_move m;
            m.at = (uint64_t)(strtod(p, &e) * 33000.0); p = e + 1;
            m.dx = (int)strtol(p, &e, 10); p = e + 1;
            m.dy = (int)strtol(p, &e, 10); p = e + 1;
            m.buttons = (int)strtol(p, &e, 10); p = e;
            mouse.push_back(m);
            if (*p == ';') p++;
        }
    }
    boot = true;
    io_stat = getenv("PC_MODEL_IO") != nullptr;
    prof = getenv("PC_MODEL_PROF") != nullptr;
    const int max_faults = getenv("PC_MODEL_DUMP") ? INT32_MAX : getenv("PC_MODEL_FAULTS") ? atoi(getenv("PC_MODEL_FAULTS")) : 500;     // при проверке процессора отказы — часть опытов
    const int max_frames = getenv("PC_MODEL_FRAMES") ? atoi(getenv("PC_MODEL_FRAMES")) : 0;     // хватит стольких кадров
    top = new Vpc_tb;

    top->lock = 1; top->video_enabled = 1; top->kbc_a20 = 0;
    top->reset_n = 0;
    for (int i = 0; i < 50; i++) clk_cycle();
    top->reset_n = 1;
    while (!top->ram_ready) {
        clk_cycle();
        if (cycles > 12000000) { printf("ОШИБКА: память не очищена за 12 млн тактов\n"); return 2; }
    }
    printf("память очищена: %.0f мс\n", cycles / 33000.0);

    // ПЗУ — мостом памяти, как их кладёт ESP: BIOS — в конец первого мегабайта, VGA BIOS — с C0000h
    auto put = [](uint32_t base, const std::vector<uint8_t> &d) {
        for (uint32_t i = 0; i + 3 < d.size(); i += 4)
            bridge_write(base + i, d[i] | d[i + 1] << 8 | d[i + 2] << 16 | (uint32_t)d[i + 3] << 24);
    };
    put(0x100000 - (uint32_t)bios.size(), bios);
    put(0xc0000, vga);
    uint32_t back[8];
    bridge_read8(0xfffe0, back);
    const size_t v = bios.size() - 16;
    const uint32_t want = bios[v] | bios[v + 1] << 8 | bios[v + 2] << 16 | (uint32_t)bios[v + 3] << 24;
    printf("BIOS %zu байт, VGA BIOS %zu байт в памяти (%.0f мс); вектор сброса %08X — %s\n", bios.size(), vga.size(),
           cycles / 33000.0, back[4], back[4] == want ? "верно" : "НЕВЕРНО");
    if (back[4] != want) return 2;

    const pc_hw_t hw = {nullptr, hw_tab_set, hw_irq, hw_irq_drop, hw_status, hw_buf_put, hw_buf_get, hw_buf_start, hw_a20, hw_cpu_reset, hw_net_tab, hw_net_put, hw_net_get, hw_net_start};
    const pc_blk_t blk = {nullptr, (uint32_t)(hdd.size() / 512), hdd_read, hdd_write};
    pc_ide_init(&ide, &hw);
    pc_ide_attach(&ide, 0, PC_IDE_DISK, &blk);
    // PC_MODEL_CD: «-» — привод без диска, путь — привод с этим образом; переменной нет — привода нет
    if (const char *cd = getenv("PC_MODEL_CD")) {
        pc_ide_attach(&ide, 1, PC_IDE_CDROM, nullptr);
        if (strcmp(cd, "-")) {
            cd_image = load_file(cd);
            const pc_blk_t cdblk = {nullptr, (uint32_t)(cd_image.size() / 2048), cd_read, nullptr};
            pc_ide_insert(&ide, 1, &cdblk);
            printf("компакт-диск: %u секторов\n", cdblk.sectors);
        } else printf("привод компакт-дисков без диска\n");
    }
    pc_ide_reset(&ide);
    pc_kbc_init(&kbc, &hw);
    pc_kbc_reset(&kbc);
    sound_init();
    if (const char *v = getenv("PC_MODEL_NET")) if (*v == '1') net_init(&hw, true);
    pc_cmos_init(&cmos, hw_now, nullptr, 7680, 1);
    printf("диск: %u секторов (%.1f МБ); ответ ESP через %d тактов\n", blk.sectors, hdd.size() / 1048576.0, lat);
    fflush(stdout);

    if (const char *snap = getenv("PC_MODEL_SNAP")) snap_load(snap, hdd);
    const uint64_t t_run = cycles;
    ram_st = decltype(ram_st){}; ram_st.from = cycles;          // счёт обращений к SDRAM — от пуска процессора
    top->esp_run = 1;
    uint64_t next = cycles + 4125000, stop_at = 0;                // отчёт — каждые 125 мс машины
    std::string text_prev;
    std::vector<uint8_t> shot_prev;
    int shots = 0, report_count = 0, frames_seen = 0;
    // PC_MODEL_RESTART=мс: перезапуск ПК, как пункт RESET PC в меню слоя (restart_pc в app.c); искомый текст ждём после него
    uint64_t restart_at = getenv("PC_MODEL_RESTART") ? (uint64_t)(atof(getenv("PC_MODEL_RESTART")) * 33000.0) : 0;
    size_t key_next = 0;
    while (cycles < max_cycles && (!stop_at || cycles < stop_at)) {
        clk_cycle();
        service();
        if (prof && game_frames != frames_seen) {        // каждый восьмой кадр игры — картинкой: видно, что на экране
            frames_seen = game_frames;
            if (game_frames % 8 == 0 && shot_frames >= 0 && shots < 200) { save_frame(out_dir, shots++); shot_prev = shot; }
        }
        if (max_frames && game_frames >= max_frames) { printf("набрано кадров игры: %d\n", game_frames); break; }
        if (restart_at && cycles - t_run >= restart_at) {
            restart_at = 0;
            top->esp_run = 0; clk_cycle();
            pc_ide_reset(&ide); pc_kbc_reset(&kbc); pc_sb_reset(&sb);
            if (const char *v = getenv("PC_MODEL_CMOS0F")) cmos.ram[0x0F] = (uint8_t)strtol(v, nullptr, 16);    // метка, как её оставил DOS/4GW
            printf("  байт 0Fh перед сбросом: %02X\n", cmos.ram[0x0F]);
            if (!getenv("PC_MODEL_KEEP_CMOS")) pc_cmos_reset(&cmos);     // ключ — как было до слоя 0.7
            for (int i = 0; i < 66000; i++) clk_cycle();
            for (uint32_t a = 0xb8000; a < 0xb9000; a += 4) bridge_write(a, 0x07200720);     // стереть экран: видно, что новое
            top->esp_run = 1;
            printf("  ПК перезапущен  (%.1f мс)\n", cycles / 33000.0); fflush(stdout);
            text_prev.clear();
        }
        if (post_last == 0xaa && !stop_at && getenv("PC_MODEL_DUMP")) {       // проверка процессора кончилась (tests/cpu/cpu_random.py)
            stop_at = cycles + 2000; result = 1;
        }
        if (faults > max_faults) {             // Windows на отказах работает: ей предел задают ключом PC_MODEL_FAULTS
            printf("СТОП: процессор зациклился на отказах (их уже %d)\n", faults); break; }
        if (key_next < keys.size() && cycles - t_run >= keys[key_next].at) {
            printf("  клавиша: %zu байт  (%.1f мс)\n", keys[key_next].codes.size(), cycles / 33000.0);
            pc_kbc_key(&kbc, keys[key_next].codes.data(), (int)keys[key_next].codes.size());
            key_next++;
        }
        if (cycles < next) continue;
        next += 4125000;
        const std::string text = screen_text();
        if (text != text_prev) {
            printf("экран, %.0f мс от пуска (программа на %04X:%08X):\n%s", (cycles - t_run) / 33000.0,
                   top->dbg_cs, top->dbg_eip, text.c_str());
            text_prev = text;
            if (shot_frames >= 0 && shot != shot_prev && shots < 60) { save_frame(out_dir, shots++); shot_prev = shot; }
            if (!until.empty() && !stop_at && !restart_at && text.find(until) != std::string::npos) {
                result = 1;
                stop_at = cycles + 3300000;                       // ещё 100 мс: кадр HDMI с этим текстом
            }
        } else {
            printf("%.0f мс: %04X:%08X, событий %d, ожиданий %d, секторов %d\n", (cycles - t_run) / 33000.0,
                   top->dbg_cs, top->dbg_eip, events, waits, disk_reads);
        }
        if (io_stat) io_report();
        if (prof && report_count % 8 == 7) prof_report();
        // графический режим: текст не меняется, поэтому кадр HDMI сохраняется ещё и раз в две секунды, если он другой
        if (++report_count % 16 == 0 && shot_frames >= 0 && shot != shot_prev && shots < 200) { save_frame(out_dir, shots++); shot_prev = shot; }
        fflush(stdout);
    }
    if (const char *p = getenv("PC_MODEL_DUMP")) if (result == 1) {              // вся память ПК — в файл
        auto &mem = top->__PVT__pc_tb__DOT__chip->mem;
        if (FILE *f = fopen(p, "wb")) { fwrite(&mem[0], 4, 0x780000 / 4, f); fclose(f); }
    }
    if (shot_frames >= 0 && shot != shot_prev) save_frame(out_dir, shots++);
    ram_report();
    printf("от пуска процессора %.0f мс; событий кольца %d, ожиданий %d (в среднем %.0f тактов, без устройства %d)\n",
           (cycles - t_run) / 33000.0, events, waits, waits ? (double)wait_cycles / waits : 0.0, unknown_waits);
    printf("секторов диска прочитано %d, записано %d, прерываний диска %d; A20 от клавиатуры менялась %d раз, сбросов %d\n",
           disk_reads, disk_writes, irq14, a20_calls, reset_calls);
    if (getenv("PC_MODEL_CD")) printf("секторов компакт-диска прочитано %d\n", cd_reads);
    if (!until.empty()) printf(result == 1 ? "PASS pc_model boot: на экране есть «%s»\n" : "FAIL pc_model boot: на экране нет «%s»\n",
                               until.c_str());
    delete top;
    return until.empty() || result == 1 ? 0 : 1;
}

// ------------------------------------------------------------------ режим секундомера: итог
// Опыты ПЗУ sim/rom/speed.S: номер, повторов, сколько тактов та же команда занимает у настоящего 80386
// (по справочнику Intel; m — длина следующей команды — принята за 1) и что это за команда.
struct speed_test { int id, count, base; double i386; const char *name; };
static const speed_test speed_tests[] = {
    {0x01, 2000, 0,    10, "пустой цикл: dec cx / jnz"},
    {0x02, 2000, 1,     2, "mov dx,bx            регистр-регистр"},
    {0x03, 2000, 1,     2, "add dx,bx"},
    {0x04, 2000, 1,     4, "mov dx,[mem]         чтение слова"},
    {0x05, 2000, 1,     2, "mov [mem],dx         запись слова"},
    {0x06, 2000, 1,     7, "add [mem],dx         чтение и запись"},
    {0x07, 2000, 1,     6, "push dx / pop dx"},
    {0x08, 2000, 1,     4, "mov edx,[mem]        чтение 32 бит"},
    {0x09, 2000, 1,     2, "mov [mem],edx        запись 32 бит"},
    {0x0a, 2000, 1,     5, "lodsw                чтение подряд"},
    {0x0b, 2000, 1,     4, "stosw                запись подряд"},
    {0x0c, 2000, 1,    19, "call / ret"},
    {0x0d, 2000, 1,    13, "imul dx,bx"},
    {0x0e, 2000, 1,     8, "jmp short"},
    {0x0f, 2000, 0x10,  4, "mov dx,[bx], шаг 32  чтение мимо кэша"},
    {0x11, 4096, 0,     4, "rep movsw            на слово"},
    {0x12, 4096, 0,     5, "rep stosw            на слово"},
    {0x13, 2000, 1,     4, "mov dl,[bx+si]       чтение байта"},
    {0x14, 2000, 1,     2, "mov [mem],dx в строку кода цикла"},
};
// ПЗУ sim/rom/doom.S: циклы вида «как в игре»; третье число — оценка для 80386 с быстрой памятью по справочнику
static const speed_test game_tests[] = {
    {0x61, 2000, 0,   9, "пустой цикл"},
    {0x62, 2048, 0,  28, "точка стены, в видеопамять"},
    {0x63, 2048, 0,  28, "точка стены, в обычную память"},
    {0x64, 2048, 0,  31, "точка пола, в видеопамять"},
    {0x65, 1000, 0,  42, "умножение 16.16 с памятью"},
    {0x66,  500, 0,  57, "деление 64/32"},
    {0x67,  500, 0, 100, "вызов функции C"},
    {0x68, 1000, 0,  13, "указатель мимо кэша"},
    {0x69,  500, 0,  43, "структура: 6 чтений, 2 записи"},
};
static void game_report() {
    printf("\n  %-34s %8s %8s\n", "тактов на одну операцию", "у нас", "80386");
    for (const speed_test &t : game_tests)
        if (mark_seen[t.id] && mark_seen[t.id + 0x80])
            printf("  %-34s %8.1f %8.0f\n", t.name, (double)(mark_at[t.id + 0x80] - mark_at[t.id]) / t.count, t.i386);
}
static void speed_report() {
    if (mark_seen[0x61]) { game_report(); return; }
    printf("\nтактов процессора на команду (такт — 30,3 нс при 33 МГц)\n");
    printf("  %-40s %10s %10s %10s %8s\n", "команда", "A20 выкл.", "A20 вкл.", "из ПЗУ", "80386");
    for (const speed_test &t : speed_tests) {
        double v[3] = {-1, -1, -1};
        for (int ph = 0; ph < 3; ph++) {
            const int a = t.id + ph * 0x20, b = t.base + ph * 0x20;
            if (!mark_seen[a] || !mark_seen[a + 0x80]) continue;
            v[ph] = (double)(mark_at[a + 0x80] - mark_at[a]) / t.count;
            if (t.base && mark_seen[b] && mark_seen[b + 0x80])           // вычесть цикл без команды
                v[ph] -= (double)(mark_at[b + 0x80] - mark_at[b]) / speed_tests[0].count;
        }
        printf("  %-40s %10.2f %10.2f %10.2f %8.0f\n", t.name, v[0], v[1], v[2], t.i386);
    }
    printf("  из опытов с командой вычтен пустой цикл (у чтения с шагом — цикл с одним add bx,32)\n");
    printf("  «из ПЗУ» — код опытов исполняется из сегмента F000h при включённой линии A20, как код BIOS\n");
}

// Windows 11 переводит программы без окна в экономный режим (медленные ядра, низкая частота), и длинный прогон
// модели шёл втрое медленнее. Здесь модель просит обычную скорость.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
static void full_speed() {
    PROCESS_POWER_THROTTLING_STATE st = {};
    st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    st.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    st.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof st);
}
#else
static void full_speed() {}
#endif

int main(int argc, char **argv) {
    full_speed();
    if (argc > 1 && !strcmp(argv[1], "boot")) { Verilated::commandArgs(argc, argv); return main_boot(argc, argv); }
    if (argc > 1 && !strcmp(argv[1], "speed")) { speed = true; argc--; argv++; }
    if (argc < 4) { printf("pc_model [speed] ROM OUT MAX_CYCLES [lat]\n"); return 2; }
    const char *rom_path = argv[1], *out_dir = argv[2];
    const uint64_t max_cycles = strtoull(argv[3], nullptr, 10);
    if (argc > 4) lat = atoi(argv[4]);
    Verilated::commandArgs(argc, argv);
    top = new Vpc_tb;

    // сброс и очистка памяти машиной
    top->lock = 1; top->video_enabled = 1; top->kbc_a20 = 0;
    top->reset_n = 0;
    for (int i = 0; i < 50; i++) clk_cycle();
    top->reset_n = 1;
    while (!top->ram_ready) {
        clk_cycle();
        if (cycles > 12000000) { printf("ОШИБКА: память не очищена за 12 млн тактов\n"); return 2; }
    }
    printf("память очищена: такт %llu (%.0f мс)\n", (unsigned long long)cycles, cycles / 33000.0);

    // тестовое ПЗУ — в конец сегмента F000h (физический адрес F0000h + смещение)
    FILE *f = fopen(rom_path, "rb");
    if (!f) { printf("нет файла %s\n", rom_path); return 2; }
    std::vector<uint8_t> rom(0x2000, 0xff);
    const size_t got = fread(rom.data(), 1, rom.size(), f);
    fclose(f);
    for (uint32_t i = 0; i < 0x2000; i += 4)
        bridge_write(0xfe000 + i, rom[i] | rom[i + 1] << 8 | rom[i + 2] << 16 | (uint32_t)rom[i + 3] << 24);
    uint32_t back[8];
    bridge_read8(0xfffe0, back);                                // вектор сброса: читаем обратно мостом
    const uint32_t want = rom[0x1ff0] | rom[0x1ff1] << 8 | rom[0x1ff2] << 16 | (uint32_t)rom[0x1ff3] << 24;
    printf("ПЗУ %zu байт в памяти, вектор сброса %08X (%s), такт %llu\n", got, back[4], back[4] == want ? "верно" : "НЕВЕРНО",
           (unsigned long long)cycles);
    if (back[4] != want) return 2;

    // диск: сектор 0 — слова 3i+1 (их сумму сверяет ПЗУ)
    for (int i = 0; i < 64 * 256; i++) { const uint16_t w = (uint16_t)(i * 3 + 1); disk[2 * i] = w & 0xff; disk[2 * i + 1] = w >> 8; }
    const pc_hw_t hw = {nullptr, hw_tab_set, hw_irq, hw_irq_drop, hw_status, hw_buf_put, hw_buf_get, hw_buf_start, hw_a20, hw_cpu_reset, hw_net_tab, hw_net_put, hw_net_get, hw_net_start};
    const pc_blk_t blk = {nullptr, 64, blk_read, blk_write};
    pc_ide_init(&ide, &hw);
    pc_ide_attach(&ide, 0, PC_IDE_DISK, &blk);
    pc_ide_reset(&ide);
    pc_kbc_init(&kbc, &hw);
    pc_kbc_reset(&kbc);
    sound_init();
    net_init(&hw, false);
    pc_cmos_init(&cmos, hw_now, nullptr, 7680, 1);

    // пуск процессора
    const uint64_t t_run = cycles;
    top->esp_run = 1;
    while (!result && cycles < max_cycles) { clk_cycle(); service(); }
    // PC_MODEL_RESTARTS=N: перезапустить ПК N раз из «занятого» состояния, каждый раз в другой момент
    const int restarts = getenv("PC_MODEL_RESTARTS") ? atoi(getenv("PC_MODEL_RESTARTS")) : 0;
    int bad = restarts && result != 1;                  // ПЗУ не прошло и первый раз
    for (int k = 0; k < restarts && result == 1; k++) {
        for (int i = 0; i < 300000 + k * 7919; i++) { clk_cycle(); service(); }
        top->esp_run = 0; clk_cycle();                                    // порядок — как restart_pc() в app.c
        if (getenv("PC_MODEL_PULSE")) { top->esp_reset = 1; clk_cycle(); top->esp_reset = 0; }
        pc_ide_reset(&ide); pc_kbc_reset(&kbc); pc_sb_reset(&sb); pc_cmos_reset(&cmos);
        for (int i = 0; i < 66000; i++) { clk_cycle(); service(); }
        result = 0; post_last = 0;
        top->esp_run = 1;
        const uint64_t limit = cycles + 4000000;
        while (!result && cycles < limit) { clk_cycle(); service(); }
        printf("  перезапуск %d: %s, последний шаг %02X\n", k + 1, result == 1 ? "прошёл" : "НЕ ПРОШЁЛ", post_last);
        if (result != 1) bad++;
        result = 1;
    }
    if (restarts) printf("перезапусков %d, неудачных %d\n", restarts, bad);
    if (bad) result = 2;
    const int f_end = frames;                                    // ещё три кадра: на последнем экран уже полный
    for (int i = 0; i < 2500000 && frames < f_end + 3; i++) clk_cycle();

    printf("событий кольца %d, ожиданий %d (в среднем %.0f тактов), секторов диска %d, прерываний диска %d\n",
           events, waits, waits ? (double)wait_cycles / waits : 0.0, disk_reads, irq14);
    printf("линия A20 от контроллера клавиатуры менялась %d раз, сбросов процессора %d\n", a20_calls, reset_calls);
    printf("от пуска процессора %llu тактов (%.1f мс), кадров HDMI %d\n", (unsigned long long)(cycles - t_run),
           (cycles - t_run) / 33000.0, frames);
    if (shot_frames >= 0) {
        char name[512];
        snprintf(name, sizeof name, "%s/frame.ppm", out_dir);
        FILE *o = fopen(name, "wb");
        if (o) { fprintf(o, "P6\n640 %d\n255\n", shot_lines); fwrite(shot.data(), 1, 640 * 3 * shot_lines, o); fclose(o); }
    }
    if (speed) {
        speed_report();
        printf(result == 1 ? "PASS pc_model speed: все опыты пройдены\n" : "FAIL pc_model speed: ПЗУ не дошло до конца\n");
    } else if (result == 1) printf("PASS pc_model: ПЗУ дошло до конца (AA)\n");
    else printf("FAIL pc_model: последний шаг %02X%s\n", post_last, result == 2 ? " — отказ в ПЗУ" : " — время вышло");
    delete top;
    return result == 1 ? 0 : 1;
}
