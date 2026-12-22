// SPDX-License-Identifier: GPL-3.0-or-later
// Модель C64 VDAC4 (14.11.2026): netlist ядра после разводки (c64_tb.sv) и ESP на LINK — ведущий QSPI как у
// прошивки (команда 8 бит по IO0, адрес 32 бита тетрадами, чтение — 8 тактов разворота). Такты: clk66 и clk33
// (фронты совпадают, как CLKOUT и CLKOUTD одной PLL), hclk 74,25 МГц — независимо.
//
// c64_model.exe ПАПКА КАДРОВ СНИМКИ [СЦЕНАРИЙ]
//   КАДРОВ — сколько кадров HDMI прогнать; СНИМКИ — номера кадров HDMI через запятую (кадр — hdmi_NNNN.ppm);
//   СЦЕНАРИЙ — файл строк «кадр команда …» (по кадрам HDMI, по возрастанию):
//     ctrl X        — LINK 50 (управление: [0] работа, [1] NTSC, [2] 8580)
//     size X        — LINK 21 (размер картинки: [1:0] 100/95/90 %, [2] 16:9)
//     type ТЕКСТ    — набрать текст клавиатурой (коды HID в LINK 54, нажатие и отпускание); \n — Return
//     key HH        — нажать и отпустить клавишу с кодом HID HH (шестнадцатеричный)
//     joy X         — LINK 52 (джойстики)
//     poke АДРЕС ТЕКСТ — мостом SDRAM записать текст (коды экрана C64) с адреса и прочитать обратно
//     pokeh АДРЕС HEX  — то же байтами (шестнадцатеричная строка): машинный код
//     peek АДРЕС N  — мостом прочитать N байт и вывести в журнал
//     wr АДРЕС X    — запись слова LINK по байтовому адресу (дисковод: wr 0x16c 1 — диск вставлен)
//   Образ диска дисковода — ключом +disk=ФАЙЛ после СЦЕНАРИЯ (sdr8_chip_model.v, run_model.py --disk).
//   Каждые 10 кадров в журнале — и дисковод (LINK 5C): дорожка, мотор, светодиод, блоков прочитано.
// Итог — run.log: кадры, события SID (events.bin: слово события и время в тактах 33 МГц), сверки моста.
#include "Vc64_tb.h"
#include "verilated.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::printf("ОШИБКА, строка %d: %s\n", __LINE__, #x); std::fflush(stdout); std::exit(1); } } while (0)

static int g_argc;                       // ключи +… (+disk=) — контексту модели до первого eval
static char **g_argv;
static const uint64_t T66 = 15152;      // пс: 66 МГц (полупериод 7576)
static const uint64_t TH = 13468;       // пс: 74,25 МГц

struct Sim {
    VerilatedContext ctx;
    Vc64_tb q{&ctx};
    uint64_t t = 0, e66 = T66 / 2, eh = TH / 2;
    uint64_t c33 = 0;                    // тактов clk33
    // кадр HDMI
    std::vector<uint8_t> frame = std::vector<uint8_t>(1280 * 720 * 3);
    unsigned hx = 0, hy = 0, frames = 0, de_lines = 0, max_x = 0;
    int prev_de = 0, prev_vs = 0;
    std::set<unsigned> shots;
    std::string out;
    FILE *ev = nullptr;
    uint64_t events = 0;
    unsigned last_line_px = 0;

    Sim() {
        ctx.commandArgs(g_argc, g_argv);
        q.clk66 = 0; q.clk33 = 0; q.hclk = 0; q.lock = 0; q.link_sck = 0; q.link_cs_n = 1; q.link_oe = 0; q.link_o = 0;
        q.eval();
    }
    void hclk_rise() {
        if (q.h_vs && !prev_vs) {                       // начало кадра HDMI
            if (shots.count(frames)) save(frames);
            frames++; hy = 0; hx = 0;
        }
        prev_vs = q.h_vs;
        if (q.h_de) {
            if (hx < 1280 && hy < 720) {
                uint8_t *p = &frame[(hy * 1280 + hx) * 3];
                p[0] = uint8_t(q.h_rgb >> 16); p[1] = uint8_t(q.h_rgb >> 8); p[2] = uint8_t(q.h_rgb);
            }
            hx++;
        } else if (prev_de) {                           // конец строки
            if (hx > max_x) max_x = hx;
            last_line_px = hx;
            hx = 0; hy++;
        }
        prev_de = q.h_de;
    }
    void clk33_rise() {
        c33++;
        if (q.snd_push && ev) {
            const uint32_t w = q.snd_word;
            std::fwrite(&w, 4, 1, ev); std::fwrite(&c33, 8, 1, ev);
            events++;
        }
    }
    void advance(uint64_t d) {
        const uint64_t end = t + d;
        for (;;) {
            const uint64_t n = e66 < eh ? e66 : eh;
            if (n > end) break;
            t = n;
            bool r33 = false, rh = false;
            if (e66 == n) {
                q.clk66 = !q.clk66;
                if (q.clk66) { q.clk33 = !q.clk33; r33 = q.clk33; }
                e66 += T66 / 2;
            }
            if (eh == n) { q.hclk = !q.hclk; rh = q.hclk; eh += TH / 2; }
            ctx.time(t / 100);
            q.eval();
            // выходы после фронта — уже новые; события берём по значению после eval (регистры — до фронта
            // уже записаны и держатся такт): строб события и слово — регистры c64_snd_events
            if (r33) clk33_rise();
            if (rh) hclk_rise();
        }
        t = end;
    }
    void save(unsigned n) {
        char name[512];
        std::snprintf(name, sizeof name, "%s/hdmi_%04u.ppm", out.c_str(), n);
        FILE *f = std::fopen(name, "wb");
        if (!f) return;
        std::fprintf(f, "P6\n1280 720\n255\n");
        std::fwrite(frame.data(), 1, frame.size(), f);
        std::fclose(f);
    }
    // --- QSPI ---
    const uint64_t sck = 25000;          // 40 МГц
    unsigned cycle(unsigned v, bool drive) {
        q.link_oe = drive; q.link_o = v; q.eval();
        advance(sck / 2); q.link_sck = 1; q.eval(); const unsigned got = q.link_i;
        advance(sck - sck / 2); q.link_sck = 0; q.eval(); return got;
    }
    void begin(unsigned cmd, uint32_t a) {
        q.link_cs_n = 0; q.eval();
        for (int i = 7; i >= 0; i--) cycle((cmd >> i) & 1, true);
        for (int i = 7; i >= 0; i--) cycle((a >> (i * 4)) & 15, true);
    }
    void end() { q.link_oe = 0; q.link_cs_n = 1; q.eval(); advance(sck); }
    void write(uint32_t a, const std::vector<uint32_t> &w) {
        begin(1, a); for (auto v : w) for (int i = 7; i >= 0; i--) cycle((v >> (i * 4)) & 15, true); end();
    }
    void wr(uint32_t a, uint32_t v) { write(a, {v}); advance(200000); }
    std::vector<uint32_t> read(uint32_t a, unsigned n) {
        begin(2, a); for (int i = 0; i < 8; i++) cycle(0, false);
        std::vector<uint32_t> r;
        for (unsigned k = 0; k < n; k++) { uint32_t v = 0; for (int i = 0; i < 8; i++) v = (v << 4) | cycle(0, false); r.push_back(v); }
        end(); return r;
    }
    uint32_t rd(uint32_t a) { return read(a, 1)[0]; }
    // мост SDRAM: пакет до 64 слов
    unsigned seq = 0;
    bool packet(uint32_t addr, std::vector<uint32_t> &w, bool write_it) {
        if (write_it) for (unsigned i = 0; i < w.size(); i += 16)
            write(0x5000 + 4 * i, std::vector<uint32_t>(w.begin() + i, w.begin() + std::min<size_t>(w.size(), i + 16)));
        seq = (rd(0x164) + 1) & 0xFFFF;
        wr(0x160, addr);
        wr(0x164, (seq << 16) | (write_it ? 0x8000u : 0) | unsigned(w.size()));
        for (int k = 0; k < 400; k++) {
            advance(20000000);                          // 20 мкс
            if ((rd(0x164) & 0xFFFF) == seq && !(rd(0x168) & 1)) {
                if (!write_it) for (unsigned i = 0; i < w.size(); i += 16) {
                    auto part = read(0x5000 + 4 * i, unsigned(std::min<size_t>(16, w.size() - i)));
                    for (unsigned j = 0; j < part.size(); j++) w[i + j] = part[j];
                }
                return true;
            }
        }
        return false;
    }
    // клавиша: событие в очередь LINK 54, ждать, пока очередь не опустеет
    void key_event(unsigned code, bool up) {
        wr(0x150, (up ? 0x80u : 0u) | (code & 0x7F));
        for (int k = 0; k < 100 && rd(0x150); k++) advance(20000000);
    }
    void key(unsigned code, bool shift = false) {
        if (shift) key_event(0x69, false);
        key_event(code, false);
        advance(25000000000ull);                        // 25 мс нажата (сканирование KERNAL — раз в 1/60 с)
        key_event(code, true);
        if (shift) key_event(0x69, true);
        advance(25000000000ull);
    }
};

static unsigned hid_of(char c, bool *shift) {
    *shift = false;
    if (c >= 'a' && c <= 'z') return 0x04 + (c - 'a');
    if (c >= 'A' && c <= 'Z') return 0x04 + (c - 'A');
    if (c >= '1' && c <= '9') return 0x1E + (c - '1');
    switch (c) {
    case '0': return 0x27;
    case '\n': return 0x28;
    case ' ': return 0x2C;
    case '+': return 0x2E;     // C64 «+» — HID «=» (fpga64_keyboard)
    case '-': return 0x2D;
    case '*': return 0x30;
    case '=': return 0x59;     // End — «=» C64
    case ':': return 0x33;
    case ';': return 0x34;
    case ',': return 0x36;
    case '.': return 0x37;
    case '/': return 0x38;
    case '"': *shift = true; return 0x1F;   // Shift+2
    case '$': *shift = true; return 0x21;   // Shift+4
    case '?': *shift = true; return 0x38;   // Shift+/
    default: return 0;
    }
}

int main(int argc, char **argv) {
    Verilated::commandArgs(argc, argv);
    g_argc = argc; g_argv = argv;
    if (argc < 4) { std::printf("c64_model.exe ПАПКА КАДРОВ СНИМКИ [СЦЕНАРИЙ]\n"); return 2; }
    Sim s;
    s.out = argv[1];
    const unsigned total = unsigned(std::atoi(argv[2]));
    for (const char *p = argv[3]; *p;) { s.shots.insert(unsigned(std::strtoul(p, (char **)&p, 10))); if (*p == ',') p++; else break; }
    struct Step { unsigned frame; std::string cmd, arg; };
    std::vector<Step> steps;
    if (argc > 4 && std::strcmp(argv[4], "-") && argv[4][0] != '+') {
        FILE *f = std::fopen(argv[4], "rb"); CHECK(f);
        char line[512];
        while (std::fgets(line, sizeof line, f)) {
            unsigned fr; char cmd[32]; int n = 0;
            if (std::sscanf(line, "%u %31s %n", &fr, cmd, &n) < 2) continue;
            std::string arg = line + n;
            while (!arg.empty() && (arg.back() == '\n' || arg.back() == '\r')) arg.pop_back();
            std::string a2;
            for (size_t i = 0; i < arg.size(); i++)
                if (arg[i] == '\\' && i + 1 < arg.size() && arg[i + 1] == 'n') { a2 += '\n'; i++; } else a2 += arg[i];
            steps.push_back({fr, cmd, a2});
        }
        std::fclose(f);
    }
    s.ev = std::fopen((s.out + "/events.bin").c_str(), "wb");
    s.advance(1000000);                                  // 1 мкс без замка PLL
    s.q.lock = 1; s.q.eval();
    s.advance(20000000);                                 // 20 мкс: сбросы, начало SDRAM
    const uint32_t id = s.rd(0x00), ver = s.rd(0x04);
    std::printf("LINK: метка %08x, VERSION %08x\n", id, ver);
    CHECK(id == 0x56444334);
    CHECK((ver >> 24) == 0x07);
    s.wr(0x0f << 2, 0x12345678); CHECK(s.rd(0x0f << 2) == 0x12345678);
    s.wr(0x84, 0x535A0000);                              // 100 %, 4:3
    s.wr(0x140, 1);                                      // машина работает, PAL
    size_t next = 0;
    unsigned last_report = 0;
    int fails = 0;
    while (s.frames < total) {
        while (next < steps.size() && steps[next].frame <= s.frames) {
            const Step &st = steps[next++];
            std::printf("кадр %u: %s %s\n", s.frames, st.cmd.c_str(), st.arg.c_str());
            if (st.cmd == "ctrl") s.wr(0x140, uint32_t(std::strtoul(st.arg.c_str(), nullptr, 0)));
            else if (st.cmd == "wr") {
                char *rest = nullptr;
                const uint32_t a = uint32_t(std::strtoul(st.arg.c_str(), &rest, 0));
                s.wr(a, uint32_t(std::strtoul(rest, nullptr, 0)));
            }
            else if (st.cmd == "size") s.wr(0x84, 0x535A0000u | uint32_t(std::strtoul(st.arg.c_str(), nullptr, 0)));
            else if (st.cmd == "joy") s.wr(0x148, uint32_t(std::strtoul(st.arg.c_str(), nullptr, 0)));
            else if (st.cmd == "key") s.key(unsigned(std::strtoul(st.arg.c_str(), nullptr, 16)));
            else if (st.cmd == "type") {
                for (char c : st.arg) { bool sh; const unsigned k = hid_of(c, &sh); if (k) s.key(k, sh); }
            } else if (st.cmd == "poke" || st.cmd == "pokeh" || st.cmd == "peek") {
                char *rest = nullptr;
                const uint32_t addr = uint32_t(std::strtoul(st.arg.c_str(), &rest, 0));
                while (rest && *rest == ' ') rest++;
                std::vector<uint8_t> bytes;
                if (st.cmd == "pokeh") {
                    for (const char *p = rest; p && p[0] && p[1]; p += 2) {
                        const char h[3] = {p[0], p[1], 0};
                        bytes.push_back(uint8_t(std::strtoul(h, nullptr, 16)));
                    }
                } else if (st.cmd == "poke") {
                    for (const char *p = rest; p && *p; p++) {            // буквы — коды экрана 1…26, прочее — ASCII
                        unsigned c = (unsigned char)*p;
                        if (c >= 'a' && c <= 'z') c -= 0x60; else if (c >= 'A' && c <= 'Z') c -= 0x40;
                        bytes.push_back(uint8_t(c));
                    }
                } else bytes.resize(std::strtoul(rest, nullptr, 0));
                const uint32_t a0 = addr & ~3u;
                const unsigned pre = addr & 3, nwords = unsigned((pre + bytes.size() + 3) / 4);
                std::vector<uint32_t> w(nwords, 0);
                CHECK(s.packet(a0, w, false));                         // прочитать слова целиком
                if (st.cmd != "peek") {
                    for (size_t i = 0; i < bytes.size(); i++) {
                        const size_t k = pre + i;
                        w[k / 4] = (w[k / 4] & ~(0xFFu << (8 * (k % 4)))) | (uint32_t(bytes[i]) << (8 * (k % 4)));
                    }
                    std::vector<uint32_t> keep = w;
                    CHECK(s.packet(a0, w, true));
                    std::vector<uint32_t> back(nwords, 0);
                    CHECK(s.packet(a0, back, false));
                    const bool same = back == keep;
                    std::printf("мост: записано %zu байт с %04x, чтение обратно %s\n", bytes.size(), addr, same ? "совпало" : "НЕ СОВПАЛО");
                    if (!same) {
                        fails++;
                        for (unsigned i = 0; i < nwords; i++) std::printf("  %08x / %08x\n", keep[i], back[i]);
                    }
                } else {
                    std::printf("мост: %04x:", addr);
                    for (size_t i = 0; i < bytes.size(); i++) std::printf(" %02x", unsigned(w[(pre + i) / 4] >> (8 * ((pre + i) % 4))) & 0xFF);
                    std::printf("\n");
                }
            }
            std::fflush(stdout);
        }
        s.advance(1000000000ull / 1000);                  // 1 мс
        if (s.frames != last_report && s.frames % 10 == 0) {
            last_report = s.frames;
            const uint32_t st = s.rd(0x14C), ds = s.rd(0x170);
            std::printf("кадр HDMI %u: время %.3f с, кадров C64 %u, развёртка %s, строк с картинкой %u, точек в строке %u, событий SID %llu\n",
                        s.frames, double(s.t) * 1e-12, st & 0xFFFF, (st >> 31) ? "подстроена" : "не подстроена",
                        s.hy, s.last_line_px, (unsigned long long)s.events);
            // ядро 0.5 (22.11.2026): LINK 5D — блоков, записанных дисководом в образ, 5C бит 12 — буфер дорожки изменён
            std::printf("  дисковод: дорожка %u%s, мотор %u, светодиод %u, блоков 512 Б %u, записано %u, буфер изменён %u\n",
                        (ds & 0x7F) / 2, (ds & 1) ? ".5" : "", (ds >> 9) & 1, (ds >> 10) & 1, ds >> 16,
                        s.rd(0x174) & 0xFFFF, (ds >> 12) & 1);
            std::fflush(stdout);
        }
    }
    if (s.ev) std::fclose(s.ev);
    std::printf("ИТОГ: кадров HDMI %u, событий SID %llu, ошибок моста %d\n", s.frames, (unsigned long long)s.events, fails);
    return fails ? 1 : 0;
}
