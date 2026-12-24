// Быстрый эмулятор ядра «ПК 386» (23.12.2026).
//
// ЗАЧЕМ. Модель Verilator (pc_model.cpp) считает каждый триггер ядра и потому идёт в сто раз медленнее платы:
// минута работы ПК — полтора часа. Установка Windows 95 так не проверяется. Здесь процессор 386 — обычная
// программа: команда за командой, без тактов, и ПК идёт в несколько раз БЫСТРЕЕ платы.
//
// ЧТО ОБЩЕГО С ПЛАТОЙ. Диск, привод компакт-дисков, клавиатура, часы и Sound Blaster — тот же код на C, что идёт в слое
// ESP (pc_ide.c, pc_kbc.c, pc_cmos.c, pc_sb.c). Карта портов — та же таблица pc_iotab.h. BIOS, VGA BIOS и образы
// дисков — те же файлы. Своё здесь: процессор, контроллеры прерываний, таймер и видеокарта.
//
// ЗАЧЕМ ОН НУЖЕН ПРИ ОШИБКАХ. Процессор написан по описанию Intel, а не по схеме z386. Если программа падает на плате
// и падает здесь — виновата программа или наши устройства. Если здесь она проходит — ищем в процессоре ПЛИС.
//
//   pc_fast ПАПКА СЕКУНД ДИСК [имя=значение…]
//     bios= vga=       файлы ПЗУ (по умолчанию release/PC рядом с папкой sim — их подставляет run_fast.py)
//     cd=ФАЙЛ|-        привод компакт-дисков: образ ISO или пустой привод
//     keys=мс:код.код,…   клавиши кодами набора 2
//     until=ТЕКСТ      остановиться, когда текст появится на текстовом экране
//     shot=МС          как часто сохранять кадр, если он изменился (по умолчанию 2000)
//     trap=CS:EIP      остановиться перед командой и показать последние команды (шестнадцатеричные; можно несколько)
//     post=XX          остановиться, когда программа запишет это число в порт 80h
//     watch=CS:EIP     печатать регистры при каждом проходе через команду
//     faults=N         сколько отказов защиты печатать (по умолчанию 200)
//     save=ФАЙЛ        в конце записать диск в файл;  dump=ФАЙЛ — память ПК
//     delay=ТАКТОВ     через сколько тактов «ESP» замечает событие (по умолчанию 2000 — 60 мкс)
//     cpi=N            тактов на команду (по умолчанию 5)
//     snap=СЕК:ФАЙЛ    снимок состояния для модели ядра (можно несколько, по порядку);  load=ФАЙЛ — начать с такого снимка
//     snapcode=БАЙТЫ:ФАЙЛ  снимок перед командой с такими байтами (первый проход; например DBE3D93E165B — проверка сопроцессора)
//     iolog=МС:МС      печатать обращения к портам (кроме видео) и прерывания за этот отрезок времени ПК; повторы одного чтения — числом
//     path=МС:МС:ФАЙЛ  записать путь процессора за этот отрезок: строка на команду — CS:EIP, регистры, флаги
//     wiggle=МС seed=N двигать мышь: случайный сдвиг примерно раз в столько миллисекунд
//     net=1            вставить сетевую карту NE2000; в сеть она ходит через сокеты Windows (win_net.cpp)
//     net=2            то же, но связь с сетью — файл pc_wifi.h слоя ESP на потоках Windows (esp_net.c)
//     live=ФАЙЛ        управление на ходу: эмулятор ждёт строк, дописанных в файл, и исполняет их по порядку:
//                        run СЕК | until ТЕКСТ | key код.код… | type ТЕКСТ | click X Y [2 — дважды] | right X Y | move X Y |
//                        shot ФАЙЛ | save ФАЙЛ | net — состояние карты | netlog N | netregs N | quit;  выполнив всё, пишет «ждёт» и стоит. Время считает ПК, не часы.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
extern "C" {
#include "pc_ide.h"
#include "pc_kbc.h"
#include "pc_cmos.h"
#include "pc_sound.h"
#include "pc_sb.h"
#include "pc_net.h"
#include "pc_nat.h"
#include "pc_iotab.h"
}
#include "esp_net.h"
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32;

static const u32 RAM_TOP = 7680 * 1024;         // как в ядре: installed_ram
static u8 ram[8 * 1024 * 1024 + 16];
static u64 cyc = 0;                             // такты процессора, 33 МГц
static u64 next_evt = 0;                        // когда заглянуть к устройствам
static u32 a20_mask = 0xFFFFFFFF;
static inline u32 a20(u32 p) { return p & 0x800000 ? p : p & a20_mask; }     // как в ядре: у верхних адресов (ПЗУ) бит 20 не гасится
static bool halted = false, stop_now = false;
static std::string stop_why;
static const double MS = 33000.0;

// ================================================================== процессор
enum { ES, CS, SS, DS, FS, GS };
enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
enum : u32 { CF = 1, PF = 4, AF = 0x10, ZF = 0x40, SF = 0x80, TF = 0x100, IF = 0x200, DF = 0x400, OF = 0x800,
             IOPL = 0x3000, NT = 0x4000, RF = 0x10000, VM = 0x20000 };
struct Seg { u16 sel; u8 type; bool big; u32 base, limit; };    // type — байт прав: P DPL S TYPE
union Reg { u32 d; u16 w; u8 b[4]; };
static struct Cpu {
    Reg r[8]; u32 eip, fl;
    Seg s[6], ldt, tr;
    u32 gdt_base, gdt_lim, idt_base, idt_lim;
    u32 cr0, cr2, cr3, dr[8], t6, t7;
    int cpl;
} c;
struct Fault { int vec; bool has; u32 err; };
[[noreturn]] static void fault(int vec) { throw Fault{vec, false, 0}; }
[[noreturn]] static void fault(int vec, u32 err) { throw Fault{vec, true, err}; }
static inline bool pe() { return c.cr0 & 1; }
static inline bool v86() { return c.fl & VM; }
static inline bool prot() { return (c.cr0 & 1) && !(c.fl & VM); }

static void cpu_reset() {
    memset(&c, 0, sizeof c);
    c.fl = 2; c.eip = 0xFFF0;
    for (int i = 0; i < 6; i++) c.s[i] = Seg{0, 0x93, false, 0, 0xFFFF};
    c.s[CS] = Seg{0xF000, 0x93, false, 0xFFFF0000, 0xFFFF};
    c.idt_lim = 0x3FF; c.gdt_lim = 0xFFFF;
    c.r[EDX].d = 0x0308;
    halted = false;
}

// ------------------------------------------------------------------ память
static u8 vga_rd(u32 a);
static void vga_wr(u32 a, u8 v);
static u8 slow_rd(u32 p) {
    if (p >= 0xA0000 && p < 0xC0000) return vga_rd(p - 0xA0000);
    if (p >= 0xFFFF0000) return ram[0xF0000 | (p & 0xFFFF)];
    return p < RAM_TOP ? ram[p] : 0xFF;
}
static void slow_wr(u32 p, u8 v) {
    if (p >= 0xA0000 && p < 0xC0000) { vga_wr(p - 0xA0000, v); return; }
    if ((p >> 16) == 0x0C || (p >> 16) == 0x0F) return;     // ПЗУ: запись не действует; D0000…EFFFF у нас — память
    if (p < RAM_TOP) ram[p] = v;
}
static inline bool plain(u32 p, int n) { return p + n <= 0xA0000 || (p >= 0x100000 && p < RAM_TOP && p + n <= RAM_TOP); }
static inline u32 phys_rd(u32 p, int n) {
    p = a20(p);
    if (plain(p, n)) { if (n == 4) { u32 v; memcpy(&v, ram + p, 4); return v; } if (n == 2) { u16 v; memcpy(&v, ram + p, 2); return v; } return ram[p]; }
    u32 v = 0;
    for (int i = 0; i < n; i++) v |= (u32)slow_rd(a20(p + i)) << (8 * i);
    return v;
}
static inline void phys_wr(u32 p, u32 v, int n) {
    p = a20(p);
    if (plain(p, n)) { memcpy(ram + p, &v, n); return; }
    for (int i = 0; i < n; i++) slow_wr(a20(p + i), (u8)(v >> (8 * i)));
}
// Страницы: таблица последних переводов на 4096 записей. rights: 1 — можно читать системе, 2 — писать системе, 4 — читать
// программе, 8 — писать программе.
struct Tlb { u32 tag, phys; u8 rights; };
static Tlb tlb[4096];
static const u32 NO_PAGE = 0xFFFFFFFF;           // «страница кода не выбрана»: такого номера страницы не бывает
static u32 code_page = NO_PAGE; static const u8 *code_ptr = nullptr;      // страница, из которой идут команды
static void tlb_flush() { memset(tlb, 0xFF, sizeof tlb); for (auto &t : tlb) t.rights = 0; code_page = NO_PAGE; }
static u32 walk(u32 l, bool w, bool user) {
    const u32 pda = (c.cr3 & 0xFFFFF000) + (l >> 22) * 4;
    u32 pde = phys_rd(pda, 4);
    const u32 e = (w ? 2 : 0) | (user ? 4 : 0);
    if (!(pde & 1)) { c.cr2 = l; fault(14, e); }
    const u32 pta = (pde & 0xFFFFF000) + ((l >> 12) & 1023) * 4;
    u32 pte = phys_rd(pta, 4);
    if (!(pte & 1)) { c.cr2 = l; fault(14, e); }
    const u32 both = pde & pte;
    if (user && (!(both & 4) || (w && !(both & 2)))) { c.cr2 = l; fault(14, e | 1); }
    if (!(pde & 0x20)) phys_wr(pda, pde | 0x20, 4);
    const u32 want = pte | 0x20 | (w ? 0x40 : 0);
    if (want != pte) { phys_wr(pta, want, 4); pte = want; }
    Tlb &t = tlb[(l >> 12) & 4095];
    t.tag = l >> 12; t.phys = pte & 0xFFFFF000;
    t.rights = 1 | (pte & 0x40 ? 2 : 0) | (both & 4 ? 4 : 0) | ((both & 6) == 6 && (pte & 0x40) ? 8 : 0);
    return t.phys | (l & 0xFFF);
}
static inline u32 xlat(u32 l, bool w, bool user) {
    if (!(c.cr0 >> 31)) return l;
    const Tlb &t = tlb[(l >> 12) & 4095];
    if (t.tag == l >> 12 && (t.rights & (user ? (w ? 8 : 4) : (w ? 2 : 1)))) return t.phys | (l & 0xFFF);
    return walk(l, w, user);
}
static u32 lin_rd(u32 l, int n, bool user) {
    if ((l & 0xFFF) + n <= 0x1000) return phys_rd(xlat(l, false, user), n);
    u32 v = 0;
    for (int i = 0; i < n; i++) v |= phys_rd(xlat(l + i, false, user), 1) << (8 * i);
    return v;
}
static u32 watch_lo = 1, watch_hi = 0;          // отладка: печатать записи по этим линейным адресам
static void lin_wr(u32 l, u32 v, int n, bool user) {
    if (l >= watch_lo && l < watch_hi) printf("  запись %08X = %X (%d) из %04X:%08X (%.3f мс)\n", l, v, n, c.s[CS].sel, c.eip, cyc / MS);
    if ((l & 0xFFF) + n <= 0x1000) { phys_wr(xlat(l, true, user), v, n); return; }
    for (int i = 0; i < n; i++) xlat(l + i, true, user);        // сначала убедиться, что обе страницы доступны
    for (int i = 0; i < n; i++) phys_wr(xlat(l + i, true, user), v >> (8 * i) & 0xFF, 1);
}
static inline u32 sys_rd(u32 l, int n) { return lin_rd(l, n, false); }
static inline void sys_wr(u32 l, u32 v, int n) { lin_wr(l, v, n, false); }

// Проверка границы и прав сегмента; даёт линейный адрес.
static inline u32 seg_lin(int s, u32 o, int n, bool w) {
    const Seg &g = c.s[s];
    const u32 last = o + n - 1;
    const bool down = prot() && (g.type & 0x1C) == 0x14;
    if (last < o || (down ? o <= g.limit || last > (g.big ? 0xFFFFFFFFu : 0xFFFFu) : last > g.limit)) fault(s == SS ? 12 : 13, 0);
    if (prot()) {
        if (!(g.type & 0x80)) fault(13, 0);                                      // пустой селектор
        if (w ? (g.type & 0x0A) != 0x02 : (g.type & 0x0A) == 0x08) fault(13, 0);    // только чтение / только исполнение
    }
    return g.base + o;
}
static inline u32 rd(int s, u32 o, int n) { return lin_rd(seg_lin(s, o, n, false), n, c.cpl == 3); }
static inline void wr(int s, u32 o, u32 v, int n) { lin_wr(seg_lin(s, o, n, true), v, n, c.cpl == 3); }

// ------------------------------------------------------------------ выборка команд
static inline u8 f8() {
    const u32 e = c.eip;
    if (e > c.s[CS].limit) fault(13, 0);
    const u32 l = c.s[CS].base + e;
    c.eip = e + 1;
    if ((l >> 12) != code_page) {
        const u32 p = a20(xlat(l, false, c.cpl == 3));
        if (!(p < 0xA0000 || (p >= 0xC0000 && p < RAM_TOP) || p >= 0xFFFF0000)) return (u8)phys_rd(p, 1);
        code_page = l >> 12;
        code_ptr = ram + ((p >= 0xFFFF0000 ? 0xF0000 | (p & 0xFFFF) : p) & ~0xFFFu);
    }
    return code_ptr[l & 0xFFF];
}
static inline u32 f16() { const u32 a = f8(); return a | (u32)f8() << 8; }
static inline u32 f32() { const u32 a = f16(); return a | f16() << 16; }
static inline u32 fz(int n) { return n == 1 ? f8() : n == 2 ? f16() : f32(); }
static inline u32 sx8(u8 v) { return (u32)(s32)(int8_t)v; }
static inline u32 sx16(u16 v) { return (u32)(s32)(int16_t)v; }

// ------------------------------------------------------------------ регистры, стек, операнды
static inline u32 rg(int i, int n) { return n == 4 ? c.r[i].d : n == 2 ? c.r[i].w : c.r[i & 3].b[i >> 2]; }
static inline void rs(int i, u32 v, int n) { if (n == 4) c.r[i].d = v; else if (n == 2) c.r[i].w = (u16)v; else c.r[i & 3].b[i >> 2] = (u8)v; }
static inline u32 sp() { return c.s[SS].big ? c.r[ESP].d : c.r[ESP].w; }
static inline void sp_set(u32 v) { if (c.s[SS].big) c.r[ESP].d = v; else c.r[ESP].w = (u16)v; }
static inline void push(u32 v, int n) { const u32 p = c.s[SS].big ? c.r[ESP].d - n : (u16)(c.r[ESP].w - n); wr(SS, p, v, n); sp_set(p); }
static inline u32 pop(int n) { const u32 v = rd(SS, sp(), n); sp_set(sp() + n); return v; }

static int segov, rep, osz, mod, reg, rm, ea_s;         // разбор команды
static bool a32;
static u32 ea_o, start_eip;
static void modrm() {
    const u8 m = f8();
    mod = m >> 6; reg = m >> 3 & 7; rm = m & 7;
    if (mod == 3) return;
    int s = DS; u32 o = 0;
    if (!a32) {
        const Reg *r = c.r;
        switch (rm) {
        case 0: o = r[EBX].w + r[ESI].w; break;
        case 1: o = r[EBX].w + r[EDI].w; break;
        case 2: o = r[EBP].w + r[ESI].w; s = SS; break;
        case 3: o = r[EBP].w + r[EDI].w; s = SS; break;
        case 4: o = r[ESI].w; break;
        case 5: o = r[EDI].w; break;
        case 6: if (mod == 0) o = f16(); else { o = r[EBP].w; s = SS; } break;
        case 7: o = r[EBX].w; break;
        }
        if (mod == 1) o += sx8(f8()); else if (mod == 2) o += f16();
        o &= 0xFFFF;
    } else {
        int b = rm;
        if (rm == 4) {
            const u8 sib = f8();
            b = sib & 7;
            const int x = sib >> 3 & 7;
            if (x != 4) o = c.r[x].d << (sib >> 6);
        }
        if (b == 5 && mod == 0) o += f32();
        else { o += c.r[b].d; if (b == ESP || b == EBP) s = SS; }
        if (mod == 1) o += sx8(f8()); else if (mod == 2) o += f32();
    }
    ea_s = segov >= 0 ? segov : s;
    ea_o = o;
}
static inline u32 ge(int n) { return mod == 3 ? rg(rm, n) : rd(ea_s, ea_o, n); }
static inline void se(u32 v, int n) { if (mod == 3) rs(rm, v, n); else wr(ea_s, ea_o, v, n); }
static inline u32 ea_add(u32 k) { return a32 ? ea_o + k : (ea_o + k) & 0xFFFF; }

// ------------------------------------------------------------------ арифметика
static inline u32 mask_of(int n) { return n == 4 ? 0xFFFFFFFFu : n == 2 ? 0xFFFFu : 0xFFu; }
static inline void szp(u32 v, int n) {
    c.fl &= ~(SF | ZF | PF);
    if (!(v & mask_of(n))) c.fl |= ZF;
    if (v >> (n * 8 - 1) & 1) c.fl |= SF;
    if (!__builtin_parity(v & 0xFF)) c.fl |= PF;
}
static inline void flag(u32 f, bool on) { if (on) c.fl |= f; else c.fl &= ~f; }
static u32 add(u32 a, u32 b, int cy, int n) {
    const u64 t = (u64)(a & mask_of(n)) + (b & mask_of(n)) + cy; const u32 v = (u32)t; const int bits = n * 8;
    flag(CF, t >> bits & 1); flag(OF, ((a ^ v) & (b ^ v)) >> (bits - 1) & 1); flag(AF, (a ^ b ^ v) & 0x10); szp(v, n);
    return v & mask_of(n);
}
static u32 sub(u32 a, u32 b, int cy, int n) {
    const u64 t = (u64)(a & mask_of(n)) - (b & mask_of(n)) - cy; const u32 v = (u32)t; const int bits = n * 8;
    flag(CF, t >> bits & 1); flag(OF, ((a ^ b) & (a ^ v)) >> (bits - 1) & 1); flag(AF, (a ^ b ^ v) & 0x10); szp(v, n);
    return v & mask_of(n);
}
static u32 logic(u32 v, int n) { c.fl &= ~(CF | OF | AF); szp(v, n); return v; }
static u32 alu(int op, u32 a, u32 b, int n) {
    switch (op) {
    case 0: return add(a, b, 0, n);
    case 1: return logic(a | b, n);
    case 2: return add(a, b, c.fl & CF, n);
    case 3: return sub(a, b, c.fl & CF, n);
    case 4: return logic(a & b, n);
    case 5: case 7: return sub(a, b, 0, n);
    default: return logic(a ^ b, n);
    }
}
static u32 incdec(u32 a, bool dec, int n) { const u32 cf = c.fl & CF; const u32 v = dec ? sub(a, 1, 0, n) : add(a, 1, 0, n); c.fl = (c.fl & ~CF) | cf; return v; }
static u32 shift(int op, u32 a, int k, int n) {
    k &= 31;
    if (!k) return a;
    const int bits = n * 8; const u32 m = mask_of(n);
    a &= m;
    u32 v = a;
    switch (op) {
    case 0: { const int q = k % bits; v = q ? (a << q | a >> (bits - q)) & m : a; flag(CF, v & 1); flag(OF, (v >> (bits - 1) ^ v) & 1); return v; }
    case 1: { const int q = k % bits; v = q ? (a >> q | a << (bits - q)) & m : a; flag(CF, v >> (bits - 1) & 1); flag(OF, (v >> (bits - 1) ^ v >> (bits - 2)) & 1); return v; }
    case 2: for (; k; k--) { const u32 out = v >> (bits - 1) & 1; v = (v << 1 | (c.fl & CF)) & m; flag(CF, out); } flag(OF, (v >> (bits - 1) ^ c.fl) & 1); return v;
    case 3: flag(OF, (v >> (bits - 1) ^ c.fl) & 1); for (; k; k--) { const u32 out = v & 1; v = v >> 1 | (c.fl & CF) << (bits - 1); flag(CF, out); } return v;
    case 4: case 6: { const u64 t = (u64)a << k; v = (u32)t & m; flag(CF, t >> bits & 1); flag(OF, (v >> (bits - 1) ^ c.fl) & 1); break; }
    case 5: v = (u32)((u64)a >> k); flag(CF, (u64)a >> (k - 1) & 1); flag(OF, a >> (bits - 1)); break;
    case 7: { const s32 t = n == 4 ? (s32)a : n == 2 ? (s32)(int16_t)a : (s32)(int8_t)a; v = (u32)(t >> k) & m; flag(CF, t >> (k - 1) & 1); flag(OF, false); break; }
    }
    c.fl &= ~AF; szp(v, n);
    return v;
}
static bool cond(int k) {
    bool v;
    switch (k >> 1) {
    case 0: v = c.fl & OF; break;
    case 1: v = c.fl & CF; break;
    case 2: v = c.fl & ZF; break;
    case 3: v = c.fl & (CF | ZF); break;
    case 4: v = c.fl & SF; break;
    case 5: v = c.fl & PF; break;
    case 6: v = !(c.fl & SF) != !(c.fl & OF); break;
    default: v = (c.fl & ZF) || !(c.fl & SF) != !(c.fl & OF); break;
    }
    return v != (k & 1);
}

// ------------------------------------------------------------------ сегменты
struct Desc { u32 lo, hi, at; };
static bool desc_get(u32 sel, Desc &d) {
    const bool l = sel & 4;
    if (l && !(c.ldt.type & 0x80)) return false;
    const u32 base = l ? c.ldt.base : c.gdt_base, lim = l ? c.ldt.limit : c.gdt_lim, i = sel & 0xFFF8;
    if (i + 7 > lim) return false;
    d.at = base + i; d.lo = sys_rd(d.at, 4); d.hi = sys_rd(d.at + 4, 4);
    return true;
}
static Seg desc_seg(u32 sel, const Desc &d) {
    Seg s;
    s.sel = (u16)sel; s.type = (u8)(d.hi >> 8); s.big = d.hi >> 22 & 1;
    s.base = d.lo >> 16 | (d.hi & 0xFF) << 16 | (d.hi & 0xFF000000);
    s.limit = (d.lo & 0xFFFF) | (d.hi & 0xF0000);
    if (d.hi & 0x800000) s.limit = s.limit << 12 | 0xFFF;
    return s;
}
static void touch(Desc &d) { if (!(d.hi & 0x100)) { d.hi |= 0x100; sys_wr(d.at + 5, d.hi >> 8 & 0xFF, 1); } }   // бит «обращались»
static void load_seg(int s, u32 sel) {
    sel &= 0xFFFF;
    if (!prot()) {
        Seg &g = c.s[s];
        g.sel = (u16)sel; g.base = sel << 4;
        if (v86()) { g.limit = 0xFFFF; g.type = 0xF3; g.big = false; }
        else if (s == CS) g.type = 0x93; else g.type = 0x93;
        return;
    }
    const int rpl = sel & 3;
    if (!(sel & 0xFFFC)) {
        if (s == SS) fault(13, 0);
        c.s[s] = Seg{(u16)sel, 0, false, 0, 0};
        return;
    }
    Desc d;
    if (!desc_get(sel, d)) fault(13, sel & 0xFFFC);
    const u8 t = d.hi >> 8; const int dpl = t >> 5 & 3;
    if (s == SS) {
        if (rpl != c.cpl || (t & 0x1A) != 0x12 || dpl != c.cpl) fault(13, sel & 0xFFFC);
        if (!(t & 0x80)) fault(12, sel & 0xFFFC);
    } else {
        if (!(t & 0x10) || (t & 0x0A) == 0x08) fault(13, sel & 0xFFFC);
        if ((t & 0x0C) != 0x0C && dpl < std::max(c.cpl, rpl)) fault(13, sel & 0xFFFC);
        if (!(t & 0x80)) fault(11, sel & 0xFFFC);
    }
    touch(d);
    c.s[s] = desc_seg(sel, d);
}
static void set_cs(u32 sel, Desc &d, int cpl) { touch(d); c.s[CS] = desc_seg((sel & ~3u) | cpl, d); c.cpl = cpl; code_page = NO_PAGE; }
// Стек другого кольца из TSS
static void tss_stack(int dpl, u32 &ss, u32 &esp) {
    const bool wide = c.tr.type & 8;
    const u32 at = wide ? 4 + 8 * dpl : 2 + 4 * dpl;
    if (at + (wide ? 7 : 3) > c.tr.limit) fault(10, c.tr.sel & 0xFFFC);
    esp = sys_rd(c.tr.base + at, wide ? 4 : 2); ss = sys_rd(c.tr.base + at + (wide ? 4 : 2), 2);
}
static void load_inner_ss(u32 ss, int dpl) {
    Desc d;
    if (!(ss & 0xFFFC) || (int)(ss & 3) != dpl || !desc_get(ss, d)) fault(10, ss & 0xFFFC);
    const u8 t = d.hi >> 8;
    if ((t >> 5 & 3) != dpl || (t & 0x1A) != 0x12) fault(10, ss & 0xFFFC);
    if (!(t & 0x80)) fault(12, ss & 0xFFFC);
    touch(d);
    c.s[SS] = desc_seg(ss, d);
}
// Если посередине длинной команды случился отказ, сегменты и кольцо надо вернуть как были.
struct Guard {
    Seg s[6]; int cpl; bool ok = false;
    Guard() { memcpy(s, c.s, sizeof s); cpl = c.cpl; }
    ~Guard() { if (!ok) { memcpy(c.s, s, sizeof s); c.cpl = cpl; code_page = NO_PAGE; } }
};
[[noreturn]] static void no_task(const char *what) { printf("НЕ СДЕЛАНО: %s, %04X:%08X (%.3f мс)\n", what, c.s[CS].sel, start_eip, cyc / MS); stop_now = true; stop_why = "переключение задач"; fault(6); }

static void far_go(u32 sel, u32 off, bool call, int n) {
    if (!prot()) {
        if (call) { push(c.s[CS].sel, n); push(c.eip, n); }
        load_seg(CS, sel); c.eip = off; code_page = NO_PAGE;
        return;
    }
    if (!(sel & 0xFFFC)) fault(13, 0);
    Guard g; Desc d;
    if (!desc_get(sel, d)) fault(13, sel & 0xFFFC);
    u8 t = d.hi >> 8; int dpl = t >> 5 & 3; const int rpl = sel & 3;
    if (t & 0x10) {
        if (!(t & 8)) fault(13, sel & 0xFFFC);
        if (t & 4 ? dpl > c.cpl : rpl > c.cpl || dpl != c.cpl) fault(13, sel & 0xFFFC);
        if (!(t & 0x80)) fault(11, sel & 0xFFFC);
        if (off > desc_seg(sel, d).limit) fault(13, 0);
        if (call) { push(c.s[CS].sel, n); push(c.eip, n); }
        set_cs(sel, d, c.cpl); c.eip = off;
    } else {
        const int kind = t & 15;
        if (kind != 4 && kind != 12) { if (kind == 5 || kind == 1 || kind == 9) no_task("переход к задаче"); fault(13, sel & 0xFFFC); }
        if (dpl < std::max(c.cpl, rpl)) fault(13, sel & 0xFFFC);
        if (!(t & 0x80)) fault(11, sel & 0xFFFC);
        const int gn = kind == 12 ? 4 : 2, count = d.hi & 31;
        const u32 to = d.lo >> 16; off = (d.lo & 0xFFFF) | (gn == 4 ? d.hi & 0xFFFF0000 : 0);
        if (!(to & 0xFFFC)) fault(13, 0);
        if (!desc_get(to, d)) fault(13, to & 0xFFFC);
        t = d.hi >> 8; dpl = t >> 5 & 3;
        if ((t & 0x18) != 0x18 || dpl > c.cpl) fault(13, to & 0xFFFC);
        if (!(t & 0x80)) fault(11, to & 0xFFFC);
        if (call && !(t & 4) && dpl < c.cpl) {              // вызов внутреннего кольца: свой стек и копия параметров
            u32 par[32], ss, esp;
            for (int i = 0; i < count; i++) par[i] = rd(SS, c.s[SS].big ? sp() + i * gn : (sp() + i * gn) & 0xFFFF, gn);
            const u32 oss = c.s[SS].sel, oesp = c.r[ESP].d, ocs = c.s[CS].sel;
            tss_stack(dpl, ss, esp);
            load_inner_ss(ss, dpl);
            c.cpl = dpl; sp_set(esp); if (c.s[SS].big) c.r[ESP].d = esp;
            push(oss, gn); push(oesp, gn);
            for (int i = count; i--;) push(par[i], gn);
            push(ocs, gn); push(c.eip, gn);
            set_cs(to, d, dpl);
        } else {
            if (!call && !(t & 4) && dpl != c.cpl) fault(13, to & 0xFFFC);
            if (call) { push(c.s[CS].sel, gn); push(c.eip, gn); }
            set_cs(to, d, c.cpl);
        }
        c.eip = off;
    }
    g.ok = true;
}
static void drop_inner() {           // после возврата во внешнее кольцо сегменты внутреннего программе не видны
    for (int s : {ES, DS, FS, GS}) {
        const u8 t = c.s[s].type;
        if ((t & 0x80) && (t & 0x1C) != 0x1C && (t >> 5 & 3) < c.cpl) c.s[s] = Seg{0, 0, false, 0, 0};
    }
}
static void ret_checks(u32 cs, Desc &d, u32 off) {
    if (!(cs & 0xFFFC)) fault(13, 0);
    if (!desc_get(cs, d)) fault(13, cs & 0xFFFC);
    const u8 t = d.hi >> 8; const int dpl = t >> 5 & 3, rpl = cs & 3;
    if (rpl < c.cpl || (t & 0x18) != 0x18 || (t & 4 ? dpl > rpl : dpl != rpl)) fault(13, cs & 0xFFFC);
    if (!(t & 0x80)) fault(11, cs & 0xFFFC);
    if (off > desc_seg(cs, d).limit) fault(13, 0);
}
static void outer_stack(u32 ss, u32 esp, int rpl) {
    c.cpl = rpl;
    load_seg(SS, ss);
    if (c.s[SS].big) c.r[ESP].d = esp; else c.r[ESP].w = (u16)esp;
    drop_inner();
}
static void ret_far(int n, u32 extra) {
    if (!prot()) {
        const u32 ip = pop(n), cs = pop(n);
        load_seg(CS, cs); c.eip = ip; sp_set(sp() + extra); code_page = NO_PAGE;
        return;
    }
    Guard g; Desc d;
    const u32 ip = pop(n), cs = pop(n) & 0xFFFF;
    ret_checks(cs, d, ip);
    const int rpl = cs & 3;
    sp_set(sp() + extra);
    if (rpl == c.cpl) set_cs(cs, d, rpl);
    else {
        const u32 esp = pop(n), ss = pop(n);
        set_cs(cs, d, rpl);
        outer_stack(ss, esp, rpl);
        sp_set(sp() + extra);
    }
    c.eip = ip;
    g.ok = true;
}
static void set_flags(u32 v, int n) {               // POPF и IRET: чего кольцо менять не вправе, то не меняется
    u32 m = CF | PF | AF | ZF | SF | TF | DF | OF | NT;
    if (n == 4) m |= RF;
    if (!pe() || c.cpl == 0) m |= IOPL;
    if (!pe() || c.cpl <= (int)(c.fl >> 12 & 3)) m |= IF;
    c.fl = (c.fl & ~m) | (v & m) | 2;
}
// Команда сопроцессора (D8h…DFh) в ПК без него — так же, как её исполняет ядро (fpga/gen/z386.sv). FNSTCW и FNSTSW пишут единицы:
// ответить некому, шина пустая. По ним программы и узнают, что сопроцессора нет: fninit, fnstcw — и в памяти FFFFh вместо 037Fh.
// Загрузки операнд читают и могут получить отказ. Остальные выгрузки памяти не касаются: микрокод ждёт данных от сопроцессора, не
// получает и кончает команду.
static void esc(u8 op) {
    op &= 7;
    if (mod == 3) { if (op == 7 && reg >= 4) c.r[EAX].w = 0xFFFF; return; }      // FNSTSW AX (микрокод 386 так понимает DF E0…FF)
    if (reg == 7 && (op == 1 || op == 5)) wr(ea_s, ea_o, 0xFFFF, 2);
    static const u8 load[8][8] = {              // сколько байт читает загрузка; 0 — памяти не касается; 14 и 94 — среда и всё состояние
        {4, 4, 4, 4, 4, 4, 4, 4}, {4, 0, 0, 0, 14, 2, 0, 0}, {4, 4, 4, 4, 4, 4, 4, 4}, {4, 0, 0, 0, 0, 10, 0, 0},
        {8, 8, 8, 8, 8, 8, 8, 8}, {8, 0, 0, 0, 94, 0, 0, 0}, {2, 2, 2, 2, 2, 2, 2, 2}, {2, 0, 0, 0, 10, 8, 0, 0}};
    int n = load[op][reg]; if (osz == 4 && (n == 14 || n == 94)) n += 14;
    for (int k = 0; k < n; k += 2) rd(ea_s, ea_add(k), 2);        // словами, как с 16-битным сопроцессором (бит ET в CR0 = 0)
}
static void iret(int n) {
    if (!pe() || v86()) {
        if (v86() && (c.fl & IOPL) != IOPL) fault(13, 0);
        const u32 ip = pop(n), cs = pop(n), f = pop(n);
        load_seg(CS, cs); c.eip = ip; code_page = NO_PAGE;
        const u32 io = c.fl & IOPL;
        set_flags(f, n);
        if (v86()) c.fl = (c.fl & ~IOPL) | io;
        return;
    }
    if (c.fl & NT) no_task("IRET к другой задаче");
    Guard g; Desc d;
    const u32 ip = pop(n), cs = pop(n) & 0xFFFF, f = pop(n);
    if (n == 4 && (f & VM) && c.cpl == 0) {
        u32 v[6];
        for (u32 &x : v) x = pop(4);                 // ESP SS ES DS FS GS
        c.fl = (f & 0x37FD7) | 2; c.cpl = 3;
        load_seg(CS, cs); load_seg(SS, v[1]); load_seg(ES, v[2]); load_seg(DS, v[3]); load_seg(FS, v[4]); load_seg(GS, v[5]);
        c.r[ESP].d = v[0]; c.eip = ip & 0xFFFF; code_page = NO_PAGE; g.ok = true;
        return;
    }
    ret_checks(cs, d, ip);
    const int rpl = cs & 3;
    if (rpl == c.cpl) { set_flags(f, n); set_cs(cs, d, rpl); }
    else {
        const u32 esp = pop(n), ss = pop(n);
        set_flags(f, n);
        set_cs(cs, d, rpl);
        outer_stack(ss, esp, rpl);
    }
    c.eip = ip;
    g.ok = true;
}
// Прерывание: soft — команда INT, ext — внешняя причина (бит 0 кода ошибки)
static void deliver(int vec, bool soft, bool has, u32 err, bool ext) {
    if (!pe()) {
        if ((u32)vec * 4 + 3 > c.idt_lim) fault(13);
        push(c.fl & 0xFFFF, 2); push(c.s[CS].sel, 2); push(c.eip, 2);
        const u32 v = sys_rd(c.idt_base + vec * 4, 4);
        c.fl &= ~(IF | TF | RF);
        load_seg(CS, v >> 16); c.eip = v & 0xFFFF; code_page = NO_PAGE;
        return;
    }
    const u32 e = vec * 8 + 2 + (ext ? 1 : 0);
    if ((u32)vec * 8 + 7 > c.idt_lim) fault(13, e);
    const u32 lo = sys_rd(c.idt_base + vec * 8, 4), hi = sys_rd(c.idt_base + vec * 8 + 4, 4);
    const int kind = hi >> 8 & 0x1F;
    if (kind != 5 && kind != 6 && kind != 7 && kind != 14 && kind != 15) fault(13, e);
    if (soft && (int)(hi >> 13 & 3) < c.cpl) fault(13, e);
    if (!(hi & 0x8000)) fault(11, e);
    if (kind == 5) no_task("прерывание через шлюз задачи");
    const int n = kind >= 14 ? 4 : 2;
    const u32 sel = lo >> 16, off = (lo & 0xFFFF) | (n == 4 ? hi & 0xFFFF0000 : 0);
    if (!(sel & 0xFFFC)) fault(13, ext ? 1 : 0);
    Guard g; Desc d;
    if (!desc_get(sel, d)) fault(13, (sel & 0xFFFC) | (ext ? 1 : 0));
    const u8 t = d.hi >> 8; const int dpl = t >> 5 & 3;
    if ((t & 0x18) != 0x18 || dpl > c.cpl) fault(13, (sel & 0xFFFC) | (ext ? 1 : 0));
    if (!(t & 0x80)) fault(11, (sel & 0xFFFC) | (ext ? 1 : 0));
    const u32 of = c.fl, ocs = c.s[CS].sel, oip = c.eip;
    if (!(t & 4) && dpl < c.cpl) {
        if ((of & VM) && dpl != 0) fault(13, sel & 0xFFFC);
        const u32 oss = c.s[SS].sel, oesp = c.r[ESP].d;
        const u32 os[4] = {c.s[GS].sel, c.s[FS].sel, c.s[DS].sel, c.s[ES].sel};
        u32 ss, esp;
        tss_stack(dpl, ss, esp);
        const u32 keep = c.fl;
        c.fl &= ~VM;
        try {
            load_inner_ss(ss, dpl);
            c.cpl = dpl;
            if (c.s[SS].big) c.r[ESP].d = esp; else c.r[ESP].w = (u16)esp;
            if (of & VM) { for (u32 x : os) push(x, n); for (int s : {ES, DS, FS, GS}) c.s[s] = Seg{0, 0, false, 0, 0}; }
            push(oss, n); push(oesp, n);
            push(of, n); push(ocs, n); push(oip, n);
            if (has) push(err, n);
            set_cs(sel, d, dpl);
        } catch (Fault &) { c.fl = keep; throw; }
    } else {
        if (of & VM) fault(13, sel & 0xFFFC);
        push(of, n); push(ocs, n); push(oip, n);
        if (has) push(err, n);
        set_cs(sel, d, c.cpl);
    }
    c.eip = off;
    c.fl &= ~(TF | NT | RF | VM);
    if (!(kind & 1)) c.fl &= ~IF;
    g.ok = true;
}

// ------------------------------------------------------------------ порты
static u32 io_in(u32 port, int n);
static void io_out(u32 port, u32 v, int n);
static void io_check(u32 port, int n) {
    if (!pe() || (!v86() && c.cpl <= (int)(c.fl >> 12 & 3))) return;
    if ((c.tr.type & 0x80) && (c.tr.type & 8) && c.tr.limit >= 0x67) {
        const u32 map = sys_rd(c.tr.base + 0x66, 2) + (port >> 3);
        if (map + 1 <= c.tr.limit && !(sys_rd(c.tr.base + map, 2) >> (port & 7) & ((1u << n) - 1))) return;
    }
    fault(13, 0);
}

// ------------------------------------------------------------------ исполнение команды
static u32 save_r[8], save_fl;
static bool shadow = false;                     // следующая команда идёт без прерываний (после STI, MOV SS, POP SS)
static inline void commit() { for (int i = 0; i < 8; i++) save_r[i] = c.r[i].d; save_fl = c.fl; }
static inline void jump(u32 to) { if (osz == 2) to &= 0xFFFF; if (to > c.s[CS].limit) fault(13, 0); c.eip = to; }
static void cr0_set(u32 v) { const u32 old = c.cr0; c.cr0 = v & 0x8000001F; if ((old ^ c.cr0) & 0x80000001) tlb_flush(); }

static void string_op(int op) {
    const int n = op & 1 ? osz : 1;
    const u32 am = a32 ? 0xFFFFFFFF : 0xFFFF;
    const int s = segov >= 0 ? segov : DS;
    const u32 step = c.fl & DF ? (u32)-n : (u32)n;
    auto adv = [&](int i) { if (a32) c.r[i].d += step; else c.r[i].w = (u16)(c.r[i].w + step); };
    if (op >= 0x6C && op <= 0x6F) io_check(c.r[EDX].w, n);
    for (int k = 0;; k++) {
        if (rep) {
            if (!(c.r[ECX].d & am)) return;
            if (k == 32) { c.eip = start_eip; return; }         // дать место прерываниям; продолжим с этой же команды
        }
        const u32 si = c.r[ESI].d & am, di = c.r[EDI].d & am;
        switch (op) {
        case 0xA4: case 0xA5: wr(ES, di, rd(s, si, n), n); adv(ESI); adv(EDI); break;
        case 0xA6: case 0xA7: { const u32 a = rd(s, si, n), b = rd(ES, di, n); sub(a, b, 0, n); adv(ESI); adv(EDI); break; }
        case 0xAA: case 0xAB: wr(ES, di, rg(EAX, n), n); adv(EDI); break;
        case 0xAC: case 0xAD: rs(EAX, rd(s, si, n), n); adv(ESI); break;
        case 0xAE: case 0xAF: sub(rg(EAX, n), rd(ES, di, n), 0, n); adv(EDI); break;
        case 0x6C: case 0x6D: seg_lin(ES, di, n, true); wr(ES, di, io_in(c.r[EDX].w, n), n); adv(EDI); break;
        default: io_out(c.r[EDX].w, rd(s, si, n), n); adv(ESI); break;
        }
        cyc += 3;
        if (!rep) return;
        if (a32) c.r[ECX].d--; else c.r[ECX].w--;
        commit();
        if ((op & 0xF6) == 0xA6 && !(c.fl & ZF) == (rep == 0xF3)) return;
    }
}
static void mul_op(int k, u32 v, int n) {       // F6/F7: 4 MUL, 5 IMUL, 6 DIV, 7 IDIV
    if (k == 4) {
        const u64 t = (u64)rg(EAX, n) * v;
        if (n == 1) c.r[EAX].w = (u16)t; else { rs(EAX, (u32)t, n); rs(EDX, (u32)(t >> (n * 8)), n); }
        const bool hi = (t >> (n * 8)) != 0; flag(CF, hi); flag(OF, hi);
    } else if (k == 5) {
        const int64_t a = n == 4 ? (s32)c.r[EAX].d : n == 2 ? (int16_t)c.r[EAX].w : (int8_t)c.r[EAX].b[0];
        const int64_t b = n == 4 ? (s32)v : n == 2 ? (int16_t)v : (int8_t)v, t = a * b;
        if (n == 1) c.r[EAX].w = (u16)t; else { rs(EAX, (u32)t, n); rs(EDX, (u32)((u64)t >> (n * 8)), n); }
        const int64_t back = n == 4 ? (s32)t : n == 2 ? (int16_t)t : (int8_t)t;
        flag(CF, back != t); flag(OF, back != t);
    } else if (k == 6) {
        if (!v) fault(0);
        const u64 a = n == 1 ? c.r[EAX].w : (u64)rg(EDX, n) << (n * 8) | rg(EAX, n), q = a / v;
        if (q > mask_of(n)) fault(0);
        if (n == 1) { c.r[EAX].b[0] = (u8)q; c.r[EAX].b[1] = (u8)(a % v); } else { rs(EAX, (u32)q, n); rs(EDX, (u32)(a % v), n); }
    } else {
        const int64_t b = n == 4 ? (s32)v : n == 2 ? (int16_t)v : (int8_t)v;
        if (!b) fault(0);
        const u64 u = n == 1 ? c.r[EAX].w : (u64)rg(EDX, n) << (n * 8) | rg(EAX, n);
        const int64_t a = n == 4 ? (int64_t)u : n == 2 ? (s32)(u32)u : (int16_t)u;
        if (a == INT64_MIN && b == -1) fault(0);
        const int64_t q = a / b, r = a % b;
        const int64_t back = n == 4 ? (s32)q : n == 2 ? (int16_t)q : (int8_t)q;
        if (back != q) fault(0);
        if (n == 1) { c.r[EAX].b[0] = (u8)q; c.r[EAX].b[1] = (u8)r; } else { rs(EAX, (u32)q, n); rs(EDX, (u32)r, n); }
    }
}
static u32 imul2(u32 x, u32 y, int n) {
    const int64_t a = n == 4 ? (s32)x : (int16_t)x, b = n == 4 ? (s32)y : (int16_t)y, t = a * b;
    const int64_t back = n == 4 ? (s32)t : (int16_t)t;
    flag(CF, back != t); flag(OF, back != t);
    return (u32)t;
}
static bool lar_ok(u32 sel, Desc &d, bool lsl) {
    if (!(sel & 0xFFFC) || !desc_get(sel, d)) return false;
    const u8 t = d.hi >> 8; const int dpl = t >> 5 & 3;
    if (!(t & 0x10)) {
        const int k = t & 15;
        const bool sys = k == 1 || k == 2 || k == 3 || k == 9 || k == 11, gate = k == 4 || k == 5 || k == 12;
        if (!(sys || (gate && !lsl))) return false;
    } else if ((t & 0x0C) == 0x0C) return true;
    return dpl >= std::max(c.cpl, (int)(sel & 3));
}
static void op0f() {
    const int op = f8();
    if (op >= 0x80 && op < 0x90) { const u32 k = osz == 2 ? sx16((u16)f16()) : f32(); if (cond(op & 15)) jump(c.eip + k); return; }
    if (op >= 0x90 && op < 0xA0) { modrm(); se(cond(op & 15), 1); return; }
    switch (op) {
    case 0x00: {
        if (!prot()) fault(6);
        modrm();
        if (reg < 2) { const u32 v = reg ? c.tr.sel : c.ldt.sel; if (mod == 3) rs(rm, v, osz); else se(v, 2); return; }
        const u32 sel = ge(2);
        if (reg < 4) {
            if (c.cpl) fault(13, 0);
            if (!(sel & 0xFFFC)) { if (reg == 3) fault(13, 0); c.ldt = Seg{(u16)sel, 0, false, 0, 0}; return; }
            Desc d;
            if ((sel & 4) || !desc_get(sel, d)) fault(13, sel & 0xFFFC);
            const int k = d.hi >> 8 & 0x1F;
            if (reg == 2 ? k != 2 : k != 1 && k != 9) fault(13, sel & 0xFFFC);
            if (!(d.hi & 0x8000)) fault(11, sel & 0xFFFC);
            if (reg == 2) c.ldt = desc_seg(sel, d);
            else { d.hi |= 0x200; sys_wr(d.at + 5, d.hi >> 8 & 0xFF, 1); c.tr = desc_seg(sel, d); }
            return;
        }
        if (reg > 5) fault(6);
        Desc d; bool ok = lar_ok(sel, d, true) && (d.hi & 0x1000);
        if (ok) { const u8 t = d.hi >> 8; ok = reg == 4 ? (t & 0x0A) != 0x08 : (t & 0x0A) == 0x02; }
        flag(ZF, ok);
        return;
    }
    case 0x01: {
        modrm();
        if (reg == 4) { if (mod == 3) rs(rm, c.cr0, osz); else se(c.cr0, 2); return; }
        if (reg == 6) { if (c.cpl) fault(13, 0); const u32 v = ge(2); cr0_set((c.cr0 & ~0xEu) | (v & 0xF) | (c.cr0 & 1)); return; }
        if (mod == 3 || reg > 3) fault(6);
        if (reg < 2) { wr(ea_s, ea_o, reg ? c.idt_lim : c.gdt_lim, 2); wr(ea_s, ea_add(2), reg ? c.idt_base : c.gdt_base, 4); return; }
        if (c.cpl) fault(13, 0);
        const u32 lim = rd(ea_s, ea_o, 2); u32 base = rd(ea_s, ea_add(2), 4);
        if (osz == 2) base &= 0xFFFFFF;
        if (reg == 2) { c.gdt_base = base; c.gdt_lim = lim; } else { c.idt_base = base; c.idt_lim = lim; }
        return;
    }
    case 0x02: case 0x03: {
        if (!prot()) fault(6);
        modrm();
        const u32 sel = ge(2); Desc d;
        if (!lar_ok(sel, d, op == 3)) { c.fl &= ~ZF; return; }
        c.fl |= ZF;
        rs(reg, op == 2 ? d.hi & 0x00FFFF00 : desc_seg(sel, d).limit, osz);
        return;
    }
    case 0x06: if (c.cpl) fault(13, 0); c.cr0 &= ~8u; return;
    case 0x20: case 0x22: {
        modrm();
        if (c.cpl) fault(13, 0);
        if (op == 0x20) { c.r[rm].d = reg == 0 ? c.cr0 : reg == 2 ? c.cr2 : reg == 3 ? c.cr3 : (fault(6), 0); return; }
        const u32 v = c.r[rm].d;
        if (reg == 0) cr0_set(v); else if (reg == 2) c.cr2 = v; else if (reg == 3) { c.cr3 = v; tlb_flush(); } else fault(6);
        return;
    }
    case 0x21: case 0x23: modrm(); if (c.cpl) fault(13, 0); if (op == 0x21) c.r[rm].d = c.dr[reg]; else c.dr[reg] = c.r[rm].d; return;
    case 0x24: case 0x26: modrm(); if (c.cpl) fault(13, 0); { u32 &t = reg == 6 ? c.t6 : c.t7; if (op == 0x24) c.r[rm].d = t; else t = c.r[rm].d; } return;
    case 0xA0: push(c.s[FS].sel, osz); return;
    case 0xA8: push(c.s[GS].sel, osz); return;
    case 0xA1: case 0xA9: { const u32 v = rd(SS, sp(), 2); load_seg(op == 0xA1 ? FS : GS, v); sp_set(sp() + osz); return; }
    case 0xA3: case 0xAB: case 0xB3: case 0xBB: case 0xBA: {
        modrm();
        int k; u32 bit;
        if (op == 0xBA) { if (reg < 4) fault(6); k = reg - 4; }
        else { k = op == 0xA3 ? 0 : op == 0xAB ? 1 : op == 0xB3 ? 2 : 3; }
        if (op == 0xBA) bit = f8();
        else {
            bit = rg(reg, osz);
            if (mod != 3) ea_o = ea_add(osz == 4 ? (u32)((s32)bit >> 5) * 4 : (u32)((s32)(int16_t)bit >> 4) * 2);
        }
        bit &= osz * 8 - 1;
        const u32 v = ge(osz);
        flag(CF, v >> bit & 1);
        if (k) se(k == 1 ? v | 1u << bit : k == 2 ? v & ~(1u << bit) : v ^ 1u << bit, osz);
        return;
    }
    case 0xA4: case 0xA5: case 0xAC: case 0xAD: {
        modrm();
        const int k = (op & 1 ? c.r[ECX].b[0] : f8()) & 31, bits = osz * 8;
        const u32 a = ge(osz), b = rg(reg, osz);        // чтение — всегда: и при сдвиге на 0 отказ памяти остаётся отказом
        if (!k) { if (mod != 3) se(a, osz); return; }
        u32 v;
        if (op < 0xA8) {
            const u64 t = osz == 4 ? ((u64)a << 32 | b) << k : ((u64)a << 32 | (u64)b << 16 | a) << k;
            v = (u32)(t >> 32) & mask_of(osz); flag(CF, k <= bits ? a >> (bits - k) & 1 : b >> (2 * bits - k) & 1);
        } else {
            const u64 t = osz == 4 ? ((u64)b << 32 | a) : ((u64)a << 32 | (u64)b << 16 | a);
            v = (u32)(t >> k) & mask_of(osz); flag(CF, t >> (k - 1) & 1);
        }
        flag(OF, (v ^ a) >> (bits - 1) & 1);
        se(v, osz); szp(v, osz);
        return;
    }
    case 0xAF: modrm(); rs(reg, imul2(rg(reg, osz), ge(osz), osz), osz); return;
    case 0xB2: case 0xB4: case 0xB5: {
        modrm(); if (mod == 3) fault(6);
        const u32 o = rd(ea_s, ea_o, osz), s = rd(ea_s, ea_add(osz), 2);
        load_seg(op == 0xB2 ? SS : op == 0xB4 ? FS : GS, s); rs(reg, o, osz);
        return;
    }
    case 0xB6: modrm(); rs(reg, ge(1), osz); return;
    case 0xB7: modrm(); rs(reg, ge(2), osz); return;
    case 0xBE: modrm(); rs(reg, sx8((u8)ge(1)), osz); return;
    case 0xBF: modrm(); rs(reg, sx16((u16)ge(2)), osz); return;
    case 0xBC: case 0xBD: {
        modrm();
        const u32 v = ge(osz);
        flag(ZF, !v);
        if (v) rs(reg, op == 0xBC ? __builtin_ctz(v) : 31 - __builtin_clz(v), osz);
        return;
    }
    default: fault(6);
    }
}

static int soft_vec;                            // команда INT: какое прерывание выдать (−1 — никакого)
static void bcd(int op) {
    u8 &al = c.r[EAX].b[0], &ah = c.r[EAX].b[1];
    if (op == 0x27 || op == 0x2F) {
        const u8 old = al; const bool ocf = c.fl & CF; bool ncf = false; const int sg = op == 0x27 ? 1 : -1;
        if ((al & 15) > 9 || (c.fl & AF)) { const int t = al + sg * 6; al = (u8)t; ncf = ocf || (t & 0x100); c.fl |= AF; } else c.fl &= ~AF;
        if (old > 0x99 || ocf) { al = (u8)(al + sg * 0x60); ncf = true; }
        flag(CF, ncf); szp(al, 1);
    } else {
        const int sg = op == 0x37 ? 1 : -1;
        const bool adj = (al & 15) > 9 || (c.fl & AF);
        if (adj) { c.r[EAX].w = (u16)(c.r[EAX].w + sg * 6); ah = (u8)(ah + sg); }
        flag(AF, adj); flag(CF, adj); al &= 15; szp(al, 1);
    }
}
static void exec(int op) {
    if (op < 0x40 && (op & 7) < 6) {
        const int k = op >> 3, n = op & 1 ? osz : 1;
        switch (op & 7) {
        case 0: case 1: { modrm(); const u32 v = alu(k, ge(n), rg(reg, n), n); if (k != 7) se(v, n); return; }
        case 2: case 3: { modrm(); const u32 v = alu(k, rg(reg, n), ge(n), n); if (k != 7) rs(reg, v, n); return; }
        default: { const u32 v = alu(k, rg(EAX, n), fz(n), n); if (k != 7) rs(EAX, v, n); return; }
        }
    }
    if (op >= 0x70 && op < 0x80) { const u32 k = sx8(f8()); if (cond(op & 15)) jump(c.eip + k); return; }
    if (op >= 0xB0 && op < 0xB8) { rs(op & 7, f8(), 1); return; }
    if (op >= 0xB8 && op < 0xC0) { rs(op & 7, fz(osz), osz); return; }
    if (op >= 0x40 && op < 0x50) { rs(op & 7, incdec(rg(op & 7, osz), op & 8, osz), osz); return; }
    if (op >= 0x50 && op < 0x58) { push(rg(op & 7, osz), osz); return; }
    if (op >= 0x58 && op < 0x60) { const u32 v = pop(osz); rs(op & 7, v, osz); return; }
    switch (op) {
    case 0x06: push(c.s[ES].sel, osz); return;
    case 0x0E: push(c.s[CS].sel, osz); return;
    case 0x16: push(c.s[SS].sel, osz); return;
    case 0x1E: push(c.s[DS].sel, osz); return;
    case 0x07: case 0x17: case 0x1F: {
        const u32 v = rd(SS, sp(), 2), to = sp() + osz;
        const bool big = c.s[SS].big;
        load_seg(op == 0x07 ? ES : op == 0x17 ? SS : DS, v);
        if (big) c.r[ESP].d = to; else c.r[ESP].w = (u16)to;
        if (op == 0x17) shadow = true;
        return;
    }
    case 0x0F: op0f(); return;
    case 0x27: case 0x2F: case 0x37: case 0x3F: bcd(op); return;
    case 0x60: {                        // микрокод 386 пишет снизу вверх, от EDI: важно, если отказ случится на полпути
        const u32 e = c.r[ESP].d, p = c.s[SS].big ? e - 8 * osz : (u16)(e - 8 * osz);
        for (int i = 8; i--;) { const u32 a = p + (7 - i) * osz; wr(SS, c.s[SS].big ? a : (u16)a, i == ESP ? e : c.r[i].d, osz); }   // 16-битный стек переходит через край
        sp_set(p); return;
    }
    case 0x61: for (int i = 8; i--;) { const u32 v = pop(osz); if (i != ESP) rs(i, v, osz); } return;
    case 0x62: {
        modrm(); if (mod == 3) fault(6);
        const u32 v = rg(reg, osz), a = rd(ea_s, ea_o, osz), b = rd(ea_s, ea_add(osz), osz);
        const s32 x = osz == 4 ? (s32)v : (int16_t)v, l = osz == 4 ? (s32)a : (int16_t)a, h = osz == 4 ? (s32)b : (int16_t)b;
        if (x < l || x > h) fault(5);
        return;
    }
    case 0x63: {
        if (!prot()) fault(6);
        modrm();
        const u32 a = ge(2), b = rg(reg, 2);
        if ((a & 3) < (b & 3)) { se((a & ~3u) | (b & 3), 2); c.fl |= ZF; } else c.fl &= ~ZF;
        return;
    }
    case 0x68: push(fz(osz), osz); return;
    case 0x6A: push(sx8(f8()), osz); return;
    case 0x69: { modrm(); const u32 v = ge(osz); rs(reg, imul2(v, fz(osz), osz), osz); return; }
    case 0x6B: { modrm(); const u32 v = ge(osz); rs(reg, imul2(v, sx8(f8()), osz), osz); return; }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        string_op(op); return;
    case 0x80: case 0x81: case 0x82: case 0x83: {
        modrm();
        const int n = op & 1 ? osz : 1; const u32 b = op == 0x81 ? fz(osz) : sx8(f8());
        const u32 v = alu(reg, ge(n), b, n);
        if (reg != 7) se(v, n);
        return;
    }
    case 0x84: case 0x85: { modrm(); const int n = op & 1 ? osz : 1; logic(ge(n) & rg(reg, n), n); return; }
    case 0x86: case 0x87: { modrm(); const int n = op & 1 ? osz : 1; const u32 a = ge(n); se(rg(reg, n), n); rs(reg, a, n); return; }
    case 0x88: case 0x89: { modrm(); const int n = op & 1 ? osz : 1; se(rg(reg, n), n); return; }
    case 0x8A: case 0x8B: { modrm(); const int n = op & 1 ? osz : 1; rs(reg, ge(n), n); return; }
    case 0x8C: modrm(); if (reg > 5) fault(6); if (mod == 3) rs(rm, c.s[reg].sel, osz); else se(c.s[reg].sel, 2); return;    // «mov ebx, ss» обнуляет старшую половину: на это рассчитывает KERNEL32 Windows 95
    case 0x8D: modrm(); if (mod == 3) fault(6); rs(reg, ea_o, osz); return;
    case 0x8E: modrm(); if (reg > 5 || reg == CS) fault(6); load_seg(reg, ge(2)); if (reg == SS) shadow = true; return;
    case 0x8F: { const u32 v = pop(osz); modrm(); se(v, osz); return; }
    case 0x90: return;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: { const u32 a = rg(EAX, osz); rs(EAX, rg(op & 7, osz), osz); rs(op & 7, a, osz); return; }
    case 0x98: if (osz == 4) c.r[EAX].d = sx16(c.r[EAX].w); else c.r[EAX].w = (u16)sx8(c.r[EAX].b[0]); return;
    case 0x99: rs(EDX, rg(EAX, osz) >> (osz * 8 - 1) & 1 ? 0xFFFFFFFF : 0, osz); return;
    case 0x9A: { const u32 o = fz(osz), s = f16(); far_go(s, o, true, osz); return; }
    case 0x9B: return;
    case 0x9C: if (v86() && (c.fl & IOPL) != IOPL) fault(13, 0); push(c.fl & 0xFCFFFF, osz); return;
    case 0x9D: { if (v86() && (c.fl & IOPL) != IOPL) fault(13, 0); const u32 v = pop(osz), io = c.fl & IOPL; set_flags(osz == 4 ? v & ~RF : v, osz); if (v86()) c.fl = (c.fl & ~IOPL) | io; return; }
    case 0x9E: c.fl = (c.fl & ~0xD5u) | (c.r[EAX].b[1] & 0xD5); return;
    case 0x9F: c.r[EAX].b[1] = (u8)c.fl; return;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        const u32 o = a32 ? f32() : f16(); const int s = segov >= 0 ? segov : DS, n = op & 1 ? osz : 1;
        if (op < 0xA2) rs(EAX, rd(s, o, n), n); else wr(s, o, rg(EAX, n), n);
        return;
    }
    case 0xA8: case 0xA9: { const int n = op & 1 ? osz : 1; logic(rg(EAX, n) & fz(n), n); return; }
    case 0xC0: case 0xC1: { modrm(); const int n = op & 1 ? osz : 1, k = f8(); se(shift(reg, ge(n), k, n), n); return; }
    case 0xD0: case 0xD1: { modrm(); const int n = op & 1 ? osz : 1; se(shift(reg, ge(n), 1, n), n); return; }
    case 0xD2: case 0xD3: { modrm(); const int n = op & 1 ? osz : 1; se(shift(reg, ge(n), c.r[ECX].b[0], n), n); return; }
    case 0xC2: { const u32 k = f16(), to = pop(osz); jump(to); sp_set(sp() + k); return; }
    case 0xC3: jump(pop(osz)); return;
    case 0xC4: case 0xC5: {
        modrm(); if (mod == 3) fault(6);
        const u32 o = rd(ea_s, ea_o, osz), s = rd(ea_s, ea_add(osz), 2);
        load_seg(op == 0xC4 ? ES : DS, s); rs(reg, o, osz);
        return;
    }
    case 0xC6: case 0xC7: { modrm(); const int n = op & 1 ? osz : 1; const u32 v = fz(n); se(v, n); return; }
    case 0xC8: {
        const u32 size = f16(); const int level = f8() & 31;
        push(rg(EBP, osz), osz);
        const u32 frame = c.r[ESP].d;
        for (int i = 1; i < level; i++) {
            if (c.s[SS].big) c.r[EBP].d -= osz; else c.r[EBP].w -= (u16)osz;
            push(rd(SS, c.s[SS].big ? c.r[EBP].d : c.r[EBP].w, osz), osz);
        }
        if (level) push(frame, osz);
        if (c.s[SS].big) seg_lin(SS, c.r[ESP].d - size, osz, true);     // места под переменные нет — отказ сразу, как у 386
        rs(EBP, frame, osz);
        sp_set(sp() - size);
        return;
    }
    case 0xC9: sp_set(c.s[SS].big ? c.r[EBP].d : c.r[EBP].w); { const u32 v = pop(osz); rs(EBP, v, osz); } return;
    case 0xCA: { const u32 k = f16(); ret_far(osz, k); return; }
    case 0xCB: ret_far(osz, 0); return;
    case 0xCC: soft_vec = 3; return;
    case 0xCD: { const int v = f8(); if (v86() && (c.fl & IOPL) != IOPL) fault(13, 0); soft_vec = v; return; }
    case 0xCE: if (c.fl & OF) soft_vec = 4; return;
    case 0xCF: iret(osz); return;
    case 0xD4: { const u8 k = f8(), a = c.r[EAX].b[0]; if (!k) fault(0); c.r[EAX].b[1] = a / k; c.r[EAX].b[0] = a % k; szp(a % k, 1); return; }
    case 0xD5: { const u8 k = f8(); const u8 v = (u8)(c.r[EAX].b[0] + c.r[EAX].b[1] * k); c.r[EAX].w = v; szp(v, 1); return; }
    case 0xD6: c.r[EAX].b[0] = c.fl & CF ? 0xFF : 0; return;
    case 0xD7: { const u32 o = a32 ? c.r[EBX].d + c.r[EAX].b[0] : (c.r[EBX].w + c.r[EAX].b[0]) & 0xFFFF; c.r[EAX].b[0] = (u8)rd(segov >= 0 ? segov : DS, o, 1); return; }
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        if (c.cr0 & 0xC) fault(7);
        modrm(); esc(op);                       // сопроцессора нет: шина данных пустая, вместо его ответа читаются единицы
        return;
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        const u32 k = sx8(f8());
        bool go;
        if (op == 0xE3) go = !(a32 ? c.r[ECX].d : c.r[ECX].w);
        else {
            if (a32) go = --c.r[ECX].d; else go = --c.r[ECX].w;
            if (op == 0xE0) go = go && !(c.fl & ZF); else if (op == 0xE1) go = go && (c.fl & ZF);
        }
        if (go) jump(c.eip + k);
        return;
    }
    case 0xE4: case 0xE5: { const int n = op & 1 ? osz : 1; const u32 p = f8(); io_check(p, n); rs(EAX, io_in(p, n), n); return; }
    case 0xE6: case 0xE7: { const int n = op & 1 ? osz : 1; const u32 p = f8(); io_check(p, n); io_out(p, rg(EAX, n), n); return; }
    case 0xEC: case 0xED: { const int n = op & 1 ? osz : 1; const u32 p = c.r[EDX].w; io_check(p, n); rs(EAX, io_in(p, n), n); return; }
    case 0xEE: case 0xEF: { const int n = op & 1 ? osz : 1; const u32 p = c.r[EDX].w; io_check(p, n); io_out(p, rg(EAX, n), n); return; }
    case 0xE8: { const u32 k = fz(osz), from = c.eip; push(from, osz); jump(from + k); return; }
    case 0xE9: { const u32 k = fz(osz); jump(c.eip + k); return; }
    case 0xEA: { const u32 o = fz(osz), s = f16(); far_go(s, o, false, osz); return; }
    case 0xEB: { const u32 k = sx8(f8()); jump(c.eip + k); return; }
    case 0xF1: soft_vec = 1; return;
    case 0xF4: if (c.cpl) fault(13, 0); halted = true; return;
    case 0xF5: c.fl ^= CF; return;
    case 0xF6: case 0xF7: {
        modrm();
        const int n = op & 1 ? osz : 1;
        if (reg < 2) { const u32 k = fz(n); logic(ge(n) & k, n); return; }
        const u32 v = ge(n);
        if (reg == 2) se(~v, n); else if (reg == 3) se(sub(0, v, 0, n), n); else mul_op(reg, v, n);
        return;
    }
    case 0xF8: c.fl &= ~CF; return;
    case 0xF9: c.fl |= CF; return;
    case 0xFA: case 0xFB:
        if (pe() && c.cpl > (int)(c.fl >> 12 & 3)) fault(13, 0);
        if (op == 0xFA) c.fl &= ~IF; else { if (!(c.fl & IF)) shadow = true; c.fl |= IF; }
        return;
    case 0xFC: c.fl &= ~DF; return;
    case 0xFD: c.fl |= DF; return;
    case 0xFE: case 0xFF: {
        modrm();
        const int n = op & 1 ? osz : 1;
        if (reg < 2) { se(incdec(ge(n), reg, n), n); return; }
        if (n == 1 || reg == 7) fault(6);
        if (reg == 6) { push(ge(n), n); return; }
        if (reg == 2) { const u32 to = ge(n); push(c.eip, n); jump(to); return; }
        if (reg == 4) { jump(ge(n)); return; }
        if (mod == 3) fault(6);
        const u32 o = rd(ea_s, ea_o, n), s = rd(ea_s, ea_add(n), 2);
        far_go(s, o, reg == 3, n);
        return;
    }
    default: fault(6);
    }
}

// ================================================================== видеокарта
static u8 vram[4][65536], latch[4];
static struct { u8 si, seq[8], gi, gc[16], ci, crtc[32], ai, attr[32], misc, dac_mask; bool phase; } vg;
static u8 dac[768]; static int dac_w, dac_r;
static u8 vbe[16];                              // порты 540h…54Fh: через них VGA BIOS говорит с ядром
static void vga_reset() {
    memset(&vg, 0, sizeof vg);
    vg.seq[4] = 2; vg.gc[6] = 14; vg.gc[5] = 16; vg.gc[8] = 255; vg.gc[7] = 15; vg.misc = 103; vg.dac_mask = 255; vg.seq[2] = 3;
}
static bool vga_at(u32 &a) {                    // какое окно памяти включено
    switch (vg.gc[6] >> 2 & 3) {
    case 0: return true;
    case 1: return a < 0x10000;
    case 2: if (a < 0x10000 || a >= 0x18000) return false; a -= 0x10000; return true;
    default: if (a < 0x18000) return false; a -= 0x18000; return true;
    }
}
static u8 vga_rd(u32 a) {
    if (!vga_at(a)) return 0xFF;
    a &= 0xFFFF;
    if (vg.seq[4] & 8) return vram[a & 3][a & 0xFFFC];
    if (vg.gc[5] & 0x10) return vram[a & 1][a & 0xFFFE];
    for (int i = 0; i < 4; i++) latch[i] = vram[i][a];
    if (!(vg.gc[5] & 8)) return latch[vg.gc[4] & 3];
    u8 v = 0xFF;
    for (int i = 0; i < 4; i++) if (vg.gc[7] >> i & 1) v &= (u8)~(latch[i] ^ (vg.gc[2] >> i & 1 ? 0xFF : 0));
    return v;
}
static void vga_wr(u32 a, u8 v) {
    if (!vga_at(a)) return;
    a &= 0xFFFF;
    if (vg.seq[4] & 8) { if (vg.seq[2] >> (a & 3) & 1) vram[a & 3][a & 0xFFFC] = v; return; }
    if (vg.gc[5] & 0x10) { if (vg.seq[2] >> (a & 1) & 1) vram[a & 1][a & 0xFFFE] = v; return; }
    const int k = vg.gc[3] & 7, wm = vg.gc[5] & 3, fn = vg.gc[3] >> 3 & 3;
    const u8 rot = (u8)(v >> k | v << (8 - k));
    for (int i = 0; i < 4; i++) {
        if (!(vg.seq[2] >> i & 1)) continue;
        u8 src, bits = vg.gc[8];
        if (wm == 1) { vram[i][a] = latch[i]; continue; }
        if (wm == 0) src = vg.gc[1] >> i & 1 ? (vg.gc[0] >> i & 1 ? 0xFF : 0) : rot;
        else if (wm == 2) src = v >> i & 1 ? 0xFF : 0;
        else { src = vg.gc[0] >> i & 1 ? 0xFF : 0; bits &= rot; }
        if (fn == 1) src &= latch[i]; else if (fn == 2) src |= latch[i]; else if (fn == 3) src ^= latch[i];
        vram[i][a] = (u8)((src & bits) | (latch[i] & ~bits));
    }
}
static u8 vga_in(u32 p) {
    switch (p) {
    case 0x3C0: return vg.ai;
    case 0x3C1: return vg.attr[vg.ai & 31];
    case 0x3C4: return vg.si;
    case 0x3C5: return vg.seq[vg.si & 7];
    case 0x3C6: return vg.dac_mask;
    case 0x3C7: return 3;
    case 0x3C8: return (u8)(dac_w / 3);
    case 0x3C9: { const u8 v = dac[dac_r]; dac_r = (dac_r + 1) % 768; return v; }
    case 0x3CC: return vg.misc;
    case 0x3CE: return vg.gi;
    case 0x3CF: return vg.gc[vg.gi & 15];
    case 0x3B4: case 0x3D4: return vg.ci;
    case 0x3B5: case 0x3D5: return vg.crtc[vg.ci & 31];
    case 0x3BA: case 0x3DA: {                   // луч: кадр 60 Гц — 525 строк по 1048 тактов
        vg.phase = false;
        const u64 t = cyc % (525 * 1048);
        const u32 line = (u32)(t / 1048), x = (u32)(t % 1048);
        return (u8)((line >= 490 && line < 492 ? 8 : 0) | (line >= 480 || x >= 838 ? 1 : 0));
    }
    default: return 0xFF;
    }
}
static void vga_out(u32 p, u8 v) {
    switch (p) {
    case 0x3C0: if (!vg.phase) vg.ai = v & 31; else vg.attr[vg.ai] = v; vg.phase = !vg.phase; return;
    case 0x3C2: vg.misc = v; return;
    case 0x3C4: vg.si = v & 7; return;
    case 0x3C5: vg.seq[vg.si] = v; return;
    case 0x3C6: vg.dac_mask = v; return;
    case 0x3C7: dac_r = v * 3; return;
    case 0x3C8: dac_w = v * 3; return;
    case 0x3C9: dac[dac_w] = v & 63; dac_w = (dac_w + 1) % 768; return;
    case 0x3CE: vg.gi = v & 15; return;
    case 0x3CF: vg.gc[vg.gi] = v; return;
    case 0x3B4: case 0x3D4: vg.ci = v & 31; return;
    case 0x3B5: case 0x3D5: vg.crtc[vg.ci] = v; return;
    }
}
static const char *const cp866_hi[4] = {"АБВГДЕЖЗИЙКЛМНОП", "РСТУФХЦЧШЩЪЫЬЭЮЯ", "абвгдежзийклмноп", "рстуфхцчшщъыьэюя"};
static std::string cp866(u8 ch) {
    if (ch >= 32 && ch < 127) return std::string(1, (char)ch);
    if (ch == 0) return " ";
    int row = ch >= 0x80 && ch < 0xB0 ? (ch - 0x80) >> 4 : ch >= 0xE0 && ch < 0xF0 ? 3 : -1;
    if (row < 0) return ".";
    return std::string(cp866_hi[row] + 2 * (ch & 15), 2);
}
static bool text_mode() { return !(vg.gc[6] & 1); }
static std::string screen_text() {
    const u32 start = vg.crtc[12] << 8 | vg.crtc[13];
    std::string all, gap;
    for (int row = 0; row < 25; row++) {
        std::string line; int keep = 0;
        for (int col = 0; col < 80; col++) {
            const u8 ch = vram[0][(start + row * 80 + col) * 2 & 0xFFFE];
            line += cp866(ch);
            if (ch != 0 && ch != 32) keep = (int)line.size();
        }
        line.resize(keep);
        if (line.empty()) { gap += "    |\n"; continue; }
        all += gap + "    | " + line + "\n"; gap.clear();
    }
    return all;
}
static std::vector<u8> render() {               // графический экран: 16 цветов по плоскостям или 256 цветов
    std::vector<u8> px(640 * 480 * 3);
    const u32 start = vg.crtc[12] << 8 | vg.crtc[13], pitch = vg.crtc[19] * 2;
    const int high = (vg.crtc[18] | (vg.crtc[7] & 2) << 7 | (vg.crtc[7] & 0x40) << 3) + 1;
    const int dbl = (vg.crtc[9] & 0x80 ? 2 : 1) * ((vg.crtc[9] & 31) + 1);
    const bool c256 = vg.gc[5] & 0x40, wide = vg.crtc[1] >= 60;
    for (int y = 0; y < 480 && y < high; y++)
        for (int x = 0; x < 640; x++) {
            int v;
            if (c256) { const u32 a = start * (vg.seq[4] & 8 ? 4 : 1) + (y / dbl) * pitch * (vg.seq[4] & 8 ? 4 : 1);
                        const u32 q = x / 2; v = vg.seq[4] & 8 ? vram[q & 3][(a + q) & 0xFFFC] : vram[q & 3][(a + q / 4) & 0xFFFF]; }
            else {
                const int hx = wide ? x : x / 2; const u32 a = (start + (y / dbl) * pitch + hx / 8) & 0xFFFF; const int b = 7 - (hx & 7);
                v = (vram[0][a] >> b & 1) | (vram[1][a] >> b & 1) << 1 | (vram[2][a] >> b & 1) << 2 | (vram[3][a] >> b & 1) << 3;
                v = vg.attr[v] & 63;
            }
            for (int k = 0; k < 3; k++) px[(y * 640 + x) * 3 + k] = (u8)(dac[v * 3 + k] << 2 | dac[v * 3 + k] >> 4);
        }
    return px;
}

// ================================================================== прерывания и таймер
struct Pic { u8 irr, isr, imr, base, step, icw4; bool read_isr; };
static Pic pic[2];
static bool irq_dirty = true;
static void irq_raise(int line) { pic[line >> 3].irr |= 1 << (line & 7); irq_dirty = true; }
static void irq_clear(int line) { pic[line >> 3].irr &= ~(1 << (line & 7)); irq_dirty = true; }
static int pic_top(const Pic &p, u8 extra) {    // самая старшая незакрытая линия, если она старше обслуживаемой
    const u8 want = (p.irr | extra) & ~p.imr;
    for (int i = 0; i < 8; i++) { if (p.isr >> i & 1) return -1; if (want >> i & 1) return i; }
    return -1;
}
static bool irq_wait() { return pic_top(pic[0], pic_top(pic[1], 0) >= 0 ? 4 : 0) >= 0; }
static int irq_take() {
    const int sl = pic_top(pic[1], 0), m = pic_top(pic[0], sl >= 0 ? 4 : 0);
    if (m < 0) return -1;
    pic[0].isr |= 1 << m; pic[0].irr &= ~(1 << m); irq_dirty = true;
    if (m != 2) return pic[0].base + m;
    pic[1].isr |= 1 << sl; pic[1].irr &= ~(1 << sl);
    return pic[1].base + sl;
}
static void pic_out(Pic &p, int a, u8 v) {
    irq_dirty = true;
    if (!a) {
        if (v & 0x10) { p = Pic{}; p.step = 1; p.icw4 = v & 1; p.base = 0; return; }
        if (v & 8) { if (v & 2) p.read_isr = v & 1; return; }
        if ((v >> 5 & 3) == 1) { for (int i = 0; i < 8; i++) if (p.isr >> i & 1) { p.isr &= ~(1 << i); break; } }
        else if ((v >> 5) == 3) p.isr &= ~(1 << (v & 7));
        return;
    }
    if (p.step == 1) { p.base = v & 0xF8; p.step = 2; }
    else if (p.step == 2) p.step = p.icw4 ? 3 : 0;
    else if (p.step == 3) p.step = 0;
    else p.imr = v;
}
static u8 pic_in(const Pic &p, int a) { return a ? p.imr : p.read_isr ? p.isr : p.irr; }

static u64 pit_ticks() { return (u64)((unsigned __int128)cyc * 1193182 / 33000000); }
struct Pit { u32 reload = 65536; u64 start = 0; u8 mode = 3, access = 3, low = 0; bool high = false, rhigh = false, latched = false, st = false, on = false; u16 value = 0; u8 status = 0; u64 fired = 0; };
static Pit pit[3];
static u8 port61 = 0;
static u32 pit_count(const Pit &p) {
    if (!p.on) return p.reload & 0xFFFF;
    const u64 el = pit_ticks() - p.start;
    if (p.mode == 2 || p.mode == 3) return (u32)(p.reload - el % p.reload) & 0xFFFF;
    return (u32)(p.reload - el) & 0xFFFF;
}
static bool pit_level(const Pit &p) {
    if (!p.on) return p.mode != 0;
    const u64 el = pit_ticks() - p.start;
    if (p.mode == 3) return p.reload - el % p.reload > p.reload / 2;
    if (p.mode == 2) return el % p.reload != p.reload - 1;
    return el >= p.reload;
}
static u64 tick_cyc(u64 t) { return (u64)((unsigned __int128)t * 33000000 / 1193182) + 1; }
static u64 pit_next = ~0ull;                    // такт следующего прерывания таймера
static void pit_plan() {
    const Pit &p = pit[0];
    pit_next = !p.on || (p.mode != 2 && p.mode != 3 && p.fired) ? ~0ull : tick_cyc(p.start + (p.fired + 1) * p.reload);
    next_evt = 0;
}
static void pit_out(int a, u8 v) {
    if (a == 3) {
        const int k = v >> 6;
        if (k == 3) { for (int i = 0; i < 3; i++) if (v >> (i + 1) & 1) { Pit &p = pit[i];
            if (!(v & 0x10)) { p.st = true; p.status = (u8)((pit_level(p) ? 0x80 : 0) | (p.on ? 0 : 0x40) | p.access << 4 | p.mode << 1); }
            if (!(v & 0x20) && !p.latched) { p.value = (u16)pit_count(p); p.latched = true; p.rhigh = false; } }
            return; }
        Pit &p = pit[k];
        if (!(v & 0x30)) { if (!p.latched) { p.value = (u16)pit_count(p); p.latched = true; p.rhigh = false; } return; }
        p.access = v >> 4 & 3; p.mode = v >> 1 & 7; if (p.mode > 5) p.mode -= 4;
        p.high = p.rhigh = p.latched = p.st = p.on = false;
        if (k == 0) pit_plan();
        return;
    }
    Pit &p = pit[a];
    u32 r;
    if (p.access == 1) r = v; else if (p.access == 2) r = v << 8;
    else if (!p.high) { p.low = v; p.high = true; return; } else { r = v << 8 | p.low; p.high = false; }
    p.reload = r ? r : 65536; p.start = pit_ticks(); p.on = true; p.fired = 0;
    if (a == 0) pit_plan();
}
static u8 pit_in(int a) {
    if (a == 3) return 0xFF;
    Pit &p = pit[a];
    if (p.st) { p.st = false; return p.status; }
    const u16 v = p.latched ? p.value : (u16)pit_count(p);
    if (p.access == 1) { p.latched = false; return (u8)v; }
    if (p.access == 2) { p.latched = false; return (u8)(v >> 8); }
    p.rhigh = !p.rhigh;
    if (p.rhigh) return (u8)v;
    p.latched = false; return (u8)(v >> 8);
}

// ================================================================== устройства «на ESP»
static pc_ide_t ide; static pc_kbc_t kbc; static pc_cmos_t cmos; static pc_sound_t snd; static pc_sb_t sb;
// Сеть: карта, выход наружу и очередь кадров к карте (в слое ESP между ними две задачи и две очереди — app.c).
pc_nat_host_t win_net(uint32_t (*millis)(void *), int (*room)(void *), void (*frame)(void *, const uint8_t *, int));
void win_sleep(int ms);
unsigned win_ticks();
static pc_net_t net_own; static pc_net_t *netp = &net_own; static pc_nat_t nat; static int net_on = 0;       // net_on: 1 — win_net.cpp, 2 — код слоя ESP
static std::deque<std::vector<u8>> net_in;
static u32 net_ms(void *) { return (u32)(cyc / 33000); }
static int net_room(void *) { return 16 - (int)net_in.size(); }
static int net_show = 0;                        // netlog=N: печатать первые N кадров; netregs=N: первые N обращений к портам карты
static int net_regs = 0;
static void net_print(const char *where, const uint8_t *f, int n) {
    if (net_show <= 0) return;
    net_show--;
    printf("  кадр %s, %.1f мс, %d байт:", where, cyc / 33000.0, n);
    for (int i = 0; i < n && i < 64; i++) printf("%s%02X", i == 6 || i == 12 || i == 14 || i == 34 ? " | " : " ", f[i]);
    printf("\n");
}
static void net_frame(void *, const uint8_t *f, int n) { net_print("к ПК", f, n); net_in.emplace_back(f, f + n); }
static void net_tx(void *, const uint8_t *f, int n) { net_print("от ПК", f, n); pc_nat_guest(&nat, f, n); }
static void net_state() {
    printf("  карта: CR %02X ISR %02X IMR %02X DCR %02X RCR %02X TCR %02X, кольцо %02X-%02X BNRY %02X CURR %02X, линия %d, остаток обмена %u; кадров от ПК %u, к ПК %u, отброшено %u, в очереди %d\n",
           netp->cr, netp->isr, netp->imr, netp->dcr, netp->rcr, netp->tcr, netp->pstart, netp->pstop, netp->bnry, netp->curr, netp->line, netp->rbcr, netp->sent, netp->received, netp->dropped, (int)net_in.size());
}
static u32 tab[1024];
static bool fast_a20 = false, kbc_a20 = false, want_reset = false;
static void a20_update() { a20_mask = fast_a20 || kbc_a20 ? 0xFFFFFFFF : 0xFFEFFFFF; tlb_flush(); }
static struct { u16 mem[1024]; int ptr, len; bool active; u8 end, status; } blk;       // буфер диска в ПЛИС
static struct { u16 mem[1024]; int ptr, len; bool active; } nbuf;                      // и второй такой же — у сетевой карты
static u32 disk_reads = 0, disk_writes = 0, cd_reads = 0;
static void hw_tab_set(void *, uint16_t port, uint8_t v) { tab[port] = (tab[port] & 0x3FF00u) | v; }
static void hw_irq(void *, int line) { irq_raise(line); }
static void hw_irq_drop(void *, int line) { irq_clear(line); }
static void hw_status(void *, uint8_t st) { blk.status = st; }
static void hw_buf_put(void *, const uint16_t *w, int n) { memcpy(blk.mem, w, n * 2); }
static void hw_buf_get(void *, uint16_t *w, int n) { memcpy(w, blk.mem, n * 2); }
static void hw_buf_start(void *, int words, uint8_t end) { blk.len = words; blk.end = end; blk.ptr = 0; blk.active = words != 0; }
static void hw_net_tab(void *, uint16_t port, const uint32_t *e, int n) { memcpy(tab + port, e, n * 4); }
static void hw_net_put(void *, const uint16_t *w, int n) { memcpy(nbuf.mem, w, n * 2); }
static void hw_net_get(void *, uint16_t *w, int n) { memcpy(w, nbuf.mem, n * 2); }
static void hw_net_start(void *, int words) { nbuf.len = words; nbuf.ptr = 0; nbuf.active = words != 0; }
static void hw_a20(void *, int on) { kbc_a20 = on; a20_update(); }
static void hw_cpu_reset(void *) { want_reset = true; }
static void hw_now(void *, pc_time_t *t) { const u32 s = (u32)(cyc / 33000000); t->year = 2026; t->month = 12; t->day = 23; t->hour = 3 + s / 3600; t->minute = s / 60 % 60; t->second = s % 60; t->weekday = 4; }
static int sb_mem(void *, uint32_t at, uint8_t *d, uint32_t n) { for (u32 i = 0; i < n; i++) d[i] = at + i < RAM_TOP ? ram[at + i] : 0xFF; return 0; }
static u64 now8() { return cyc / 264; }         // единица — 8 мкс

static std::deque<std::pair<u64, u32>> ring;    // события портов: ESP замечает их не сразу
static u64 esp_delay = 2000;
static int stop_post = -1;                      // post=: остановиться на этом коде
static void event(u32 ev) {
    const int kind = ev >> 30, port = ev >> 20 & 0x3FF, data = ev & 0xFF;
    if (kind == 2) { if (port == 0x1F0) pc_ide_block_done(&ide, data & 1); else pc_net_block_done(netp, data & 1); return; }
    if (kind) return;
    if (port == 0x80) {                         // коды POST
        if (data == stop_post) { printf("POST %02X\n", data); stop_now = true; stop_why = "дошли до кода POST"; }
        return;
    }
    if (port == 0x70) pc_cmos_index(&cmos, (u8)data);
    else if (port == 0x71) pc_cmos_write(&cmos, (u8)data);
    else if ((port >= 0x1F1 && port <= 0x1F7) || port == 0x3F6) pc_ide_write(&ide, (u16)port, (u8)data);
    else if (net_on && pc_net_owns((u16)port)) pc_net_write(netp, (u16)port, (u8)data);
    else if (pc_sb_owns((u16)port)) pc_sb_write(&sb, now8(), (u16)port, (u8)data);
    else pc_snd_event(&snd, now8(), (u16)port, (u8)data);
}
static void ring_put(u32 ev) { ring.push_back({cyc + esp_delay, ev}); next_evt = std::min(next_evt, ring.front().first); }
static void ring_all() { while (!ring.empty()) { const u32 ev = ring.front().second; ring.pop_front(); event(ev); } }
static u8 opl_reg, opl_status; static u64 opl_t1 = ~0ull, opl_t2 = ~0ull; static u8 opl_r2, opl_r3;
static u8 local_in(u32 p) {
    if (p == 0x20 || p == 0x21) return pic_in(pic[0], p & 1);
    if (p == 0xA0 || p == 0xA1) return pic_in(pic[1], p & 1);
    if (p >= 0x40 && p <= 0x43) return pit_in(p & 3);
    if (p == 0x61) return (u8)((port61 & 0x0F) | (cyc / 495 & 1) << 4 | (pit_level(pit[2]) ? 0x20 : 0));
    if (p == 0x92) return fast_a20 || kbc_a20 ? 2 : 0;
    if (p == 0x388 || p == 0x220 || p == 0x228) { u8 s = opl_status; if (cyc >= opl_t1) s |= 0xC0; if (cyc >= opl_t2) s |= 0xA0; return s; }
    return vga_in(p);
}
static void local_out(u32 p, u8 v) {
    if (p == 0x20 || p == 0x21) pic_out(pic[0], p & 1, v);
    else if (p == 0xA0 || p == 0xA1) pic_out(pic[1], p & 1, v);
    else if (p >= 0x40 && p <= 0x43) pit_out(p & 3, v);
    else if (p == 0x61) port61 = v & 3;
    else if (p == 0x92) { fast_a20 = v & 2; a20_update(); }
    else if (p == 0x388 || p == 0x220 || p == 0x228) opl_reg = v;
    else if (p == 0x389 || p == 0x221 || p == 0x229) {
        if (opl_reg == 2) opl_r2 = v; else if (opl_reg == 3) opl_r3 = v;
        else if (opl_reg == 4) { if (v & 0x80) { opl_t1 = opl_t2 = ~0ull; opl_status = 0; } else {
            if (v & 1) opl_t1 = cyc + (256 - opl_r2) * 2640; if (v & 2) opl_t2 = cyc + (256 - opl_r3) * 10560; } }
    } else vga_out(p, v);
}
static std::string dbg_line;
// Журнал портов: iolog=МС:МС. Видеопорты и системный таймер молчат, повторы одного и того же чтения печатаются числом.
static double iolog_a = 0, iolog_b = 0;
static u64 path_a = ~0ull, path_b = 0; static FILE *path_file = nullptr;      // path=: см. вверху
static u32 iolog_last = ~0u, iolog_same = 0;
static bool iolog_on(u32 p) { const double t = cyc / MS; return t >= iolog_a && t < iolog_b && !(p >= 0x3C0 && p < 0x3E0) && !(p >= 0x1F0 && p < 0x1F1); }
static void iolog(char kind, u32 p, u32 v) {
    const u32 key = p << 8 | v | (kind == 'I' ? 1u << 30 : kind == 'P' ? 1u << 31 : 0);
    if (key == iolog_last && kind == 'I') { iolog_same++; return; }
    if (iolog_same) printf("      … и ещё %u таких же чтений\n", iolog_same);
    iolog_same = 0; iolog_last = key;
    if (kind == 'P') printf("  %10.3f мс ПРЕРЫВАНИЕ %02X на %04X:%08X\n", cyc / MS, v, c.s[CS].sel, c.eip);
    else printf("  %10.3f мс %s %03X %02X  %04X:%08X%s\n", cyc / MS, kind == 'I' ? "чтение" : "запись", p, v, c.s[CS].sel, c.eip, c.fl & VM ? " V86" : "");
}
static u8 in8_raw(u32 p);
static u8 in8(u32 p) { const u8 v = in8_raw(p); if (iolog_b > 0 && iolog_on(p)) iolog('I', p, v); return v; }
static u8 in8_raw(u32 p) {
    if (p >= 0x400) return p >= 0x540 && p < 0x550 ? (p == 0x542 ? 0x38 : p == 0x543 ? 0x87 : vbe[p & 15]) : 0xFF;
    const u32 w = tab[p];
    switch (w >> 8 & 7) {
    case PC_IO_R_TAB: return (u8)w;
    case PC_IO_R_TAB_EV: ring_put(1u << 30 | p << 20); return (u8)w;
    case PC_IO_R_WAIT:
        ring_all();
        if (p == 0x71) return pc_cmos_read(&cmos);
        if (p == 0x60) return pc_kbc_read(&kbc);
        if (net_on && pc_net_owns((u16)p)) return pc_net_read(netp, (u16)p);
        return pc_sb_owns((u16)p) ? pc_sb_read(&sb, (u16)p) : 0xFF;
    case PC_IO_R_LOCAL: return local_in(p);
    case PC_IO_R_DISK: return blk.status;
    default: return 0xFF;
    }
}
static void out8(u32 p, u8 v) {
    if (iolog_b > 0 && iolog_on(p)) iolog('O', p, v);
    if (p >= 0x400) {
        if (p == 0x402 || p == 0x403) { if (v == '\n') { printf("  BIOS: %s\n", dbg_line.c_str()); dbg_line.clear(); } else if (v >= 32 && v < 127) dbg_line += (char)v; }
        else if (p >= 0x540 && p < 0x550) vbe[p & 15] = v;
        return;
    }
    const u32 w = tab[p], ev = p << 20 | v;
    switch (w >> 11 & 7) {
    case PC_IO_W_RING: ring_put(ev); return;
    case PC_IO_W_RING_ECHO: tab[p] = (w & 0x3FF00u) | v; ring_put(ev); return;
    case PC_IO_W_LOCAL: local_out(p, v); return;
    case PC_IO_W_LOCAL_RING: local_out(p, v); ring_put(ev); return;
    case PC_IO_W_CMD: blk.status = 0x80; ring_put(ev); return;
    case PC_IO_W_WAIT:
        ring_all();
        if (p == 0x60 || p == 0x64) pc_kbc_write(&kbc, (u16)p, v);
        else if (p == 0x1F6) pc_ide_select(&ide, v);
        else if (net_on && pc_net_owns((u16)p)) pc_net_write(netp, (u16)p, v);
        else if (pc_sb_owns((u16)p)) pc_sb_write(&sb, now8(), (u16)p, v);
        return;
    default: return;
    }
}
static void blk_step(bool written) {
    if (++blk.ptr == blk.len) { blk.active = false; blk.status = blk.end; ring_put(2u << 30 | 0x1F0u << 20 | (written ? 1 : 0)); }
}
// Слово через порт данных сетевой карты. Буфер пуст — спросить ESP и повторить один раз (как pc_iodisp.sv).
static u32 net_word(bool write, u16 v) {
    if (!nbuf.active) { ring_all(); pc_net_read(netp, 0x310); }
    if (!nbuf.active) return 0xFFFF;
    if (write) nbuf.mem[nbuf.ptr] = v; else v = nbuf.mem[nbuf.ptr];
    if (++nbuf.ptr == nbuf.len) { nbuf.active = false; ring_put(2u << 30 | 0x310u << 20 | (write ? 1 : 0)); }
    return v;
}
static u32 io_in(u32 p, int n) {
    cyc += 10;
    if (net_regs > 0 && p >= 0x300 && p < 0x320) { net_regs--; printf("  карта: чтение %03X (%d), ответ %02X, программа %04X:%08X, %.3f мс\n", p, n, (u8)tab[p], c.s[CS].sel, c.eip, cyc / 33000.0); }
    if (p == 0x1F0) {
        u32 v = 0;
        for (int i = 0; i < (n + 1) / 2; i++) { u32 w = 0xFFFF; if (blk.active) { w = blk.mem[blk.ptr]; blk_step(false); } v |= w << (16 * i); }
        return v & mask_of(n);
    }
    u32 v = 0;
    if (p == 0x310 && net_on) { for (int i = 0; i < (n + 1) / 2; i++) v |= net_word(false, 0) << (16 * i); return v & mask_of(n); }
    for (int i = 0; i < n; i++) v |= (u32)in8((p + i) & 0xFFFF) << (8 * i);
    return v;
}
static void io_out(u32 p, u32 v, int n) {
    cyc += 10;
    if (net_regs > 0 && p >= 0x300 && p < 0x320) { net_regs--; printf("  карта: запись %03X = %X (%d), программа %04X:%08X, %.3f мс\n", p, v, n, c.s[CS].sel, c.eip, cyc / 33000.0); }
    if (p == 0x1F0) { for (int i = 0; i < (n + 1) / 2; i++) if (blk.active) { blk.mem[blk.ptr] = (u16)(v >> (16 * i)); blk_step(true); } return; }
    if (p == 0x310 && net_on) { for (int i = 0; i < (n + 1) / 2; i++) net_word(true, (u16)(v >> (16 * i))); return; }
    for (int i = 0; i < n; i++) out8((p + i) & 0xFFFF, (u8)(v >> (8 * i)));
}

// ================================================================== машина
static std::vector<u8> hdd, cd_image;
static void mark_dirty(u32 lba, u32 n);
static int hdd_read(void *, uint32_t lba, uint32_t n, uint8_t *d) { memcpy(d, hdd.data() + (size_t)lba * 512, (size_t)n * 512); disk_reads += n; return 0; }
static int hdd_write(void *, uint32_t lba, uint32_t n, const uint8_t *d) { memcpy(hdd.data() + (size_t)lba * 512, d, (size_t)n * 512); disk_writes += n; mark_dirty(lba, n); return 0; }
static int cd_read(void *, uint32_t lba, uint32_t n, uint8_t *d) { memcpy(d, cd_image.data() + (size_t)lba * 2048, (size_t)n * 2048); cd_reads += n; return 0; }
static std::vector<u8> load_file(const std::string &path) {
    std::vector<u8> d; FILE *f = fopen(path.c_str(), "rb");
    if (!f) { printf("нет файла %s\n", path.c_str()); exit(2); }
    _fseeki64(f, 0, SEEK_END); d.resize((size_t)_ftelli64(f)); _fseeki64(f, 0, SEEK_SET);
    if (fread(d.data(), 1, d.size(), f) != d.size()) { printf("не читается %s\n", path.c_str()); exit(2); }
    fclose(f);
    return d;
}
struct Trace { u32 cs, eip, r[8], fl; u16 ds, es, ss; };
static Trace trace[256]; static u32 trace_n = 0;
struct Point { u32 cs, eip; bool stop; u32 hits; };
static std::vector<Point> points;
static int fault_print = 200, fault_count = 0;
static void dump_regs(const char *why) {
    printf("%s %04X:%08X eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X флаги=%08X кольцо %d (%.3f мс)\n", why, c.s[CS].sel, c.eip,
           c.r[EAX].d, c.r[EBX].d, c.r[ECX].d, c.r[EDX].d, c.r[ESI].d, c.r[EDI].d, c.r[EBP].d, c.r[ESP].d, c.fl, c.cpl, cyc / MS);
    static const char *const names[6] = {"es", "cs", "ss", "ds", "fs", "gs"};
    for (int i = 0; i < 6; i++) printf("  %s=%04X база %08X граница %08X права %02X %s\n", names[i], c.s[i].sel, c.s[i].base, c.s[i].limit, c.s[i].type, c.s[i].big ? "32" : "16");
    printf("  cr0=%08X cr2=%08X cr3=%08X gdt=%08X/%04X idt=%08X/%04X ldt=%04X tr=%04X\n", c.cr0, c.cr2, c.cr3, c.gdt_base, c.gdt_lim, c.idt_base, c.idt_lim, c.ldt.sel, c.tr.sel);
}
static void dump_trace(int n) {
    for (u32 i = trace_n > (u32)n ? trace_n - n : 0; i < trace_n; i++) {
        const Trace &t = trace[i & 255];
        printf("    %04X:%08X eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X ds=%04X es=%04X ss=%04X fl=%05X\n", t.cs, t.eip,
               t.r[0], t.r[3], t.r[1], t.r[2], t.r[6], t.r[7], t.r[5], t.r[4], t.ds, t.es, t.ss, t.fl);
    }
}
// Выдать прерывание или отказ; отказ при выдаче — двойной отказ, третий — сброс процессора.
static void raise(int vec, bool soft, bool has, u32 err, bool ext) {
    for (int level = 0; level < 3; level++) {
        try { deliver(vec, soft, has, err, ext); return; }
        catch (Fault &f) {
            if (level == 1) { vec = 8; has = true; err = 0; }
            else { if (soft) c.eip = start_eip; vec = f.vec; has = f.has && pe(); err = f.err; }
            soft = false; ext = true;
            if (level == 0 && fault_count++ < fault_print) printf("  отказ при выдаче прерывания: %d (%X) на %04X:%08X (%.3f мс)\n", vec, err, c.s[CS].sel, start_eip, cyc / MS);
        }
    }
    printf("ТРОЙНОЙ ОТКАЗ на %04X:%08X (%.3f мс) — сброс процессора\n", c.s[CS].sel, start_eip, cyc / MS);
    want_reset = true;
}
static void step() {
    start_eip = c.eip;
    commit();
    Trace &t = trace[trace_n++ & 255];
    t.cs = c.s[CS].sel; t.eip = c.eip; memcpy(t.r, c.r, sizeof t.r); t.fl = c.fl; t.ds = c.s[DS].sel; t.es = c.s[ES].sel; t.ss = c.s[SS].sel;
    if (!points.empty())
        for (Point &p : points) if (p.eip == c.eip && p.cs == c.s[CS].sel) {
            p.hits++;
            dump_regs(p.stop ? "ОСТАНОВКА" : "ПРОХОД");
            if (p.stop) { dump_trace(60); stop_now = true; stop_why = "дошли до указанной команды"; return; }
        }
    const bool trap = c.fl & TF;
    shadow = false; soft_vec = -1; segov = -1; rep = 0;
    osz = c.s[CS].big ? 4 : 2; a32 = c.s[CS].big;
    try {
        for (int len = 0;; len++) {
            if (len > 14) fault(13, 0);
            const int op = f8();
            switch (op) {
            case 0x26: segov = ES; continue;
            case 0x2E: segov = CS; continue;
            case 0x36: segov = SS; continue;
            case 0x3E: segov = DS; continue;
            case 0x64: segov = FS; continue;
            case 0x65: segov = GS; continue;
            case 0x66: osz = c.s[CS].big ? 2 : 4; continue;
            case 0x67: a32 = !c.s[CS].big; continue;
            case 0xF0: continue;
            case 0xF2: case 0xF3: rep = op; continue;
            }
            exec(op);
            break;
        }
        if (soft_vec >= 0) raise(soft_vec, true, false, 0, false);
        else if (trap && !shadow) { c.dr[6] |= 0x4000; raise(1, false, false, 0, false); }
    } catch (Fault &f) {
        for (int i = 0; i < 8; i++) c.r[i].d = save_r[i];
        const u32 bad = c.eip;
        c.fl = save_fl; c.eip = start_eip;
        if (pe() && fault_count++ < fault_print) {
            printf("  отказ %d (%X) на %04X:%08X, кольцо %d%s, cr2=%08X (%.3f мс)\n", f.vec, f.err, c.s[CS].sel, start_eip, c.cpl, v86() ? " V86" : "", c.cr2, cyc / MS);
        }
        (void)bad;
        raise(f.vec, false, f.has && pe(), f.err, true);
    }
}

// ================================================================== снимок
// Состояние ПК в файл: память, видеопамять, устройства и программа sim/rom/snap.S, которая после сброса вернёт регистры на
// место. Его читает модель ядра (pc_model.cpp, PC_MODEL_SNAP) и сам эмулятор (load=). Снимок делается только в «тихом» месте:
// программа в третьем кольце (не в окне DOS), диск свободен, прерываний нет, а регистры сегментов совпадают с таблицами.
static const u8 snap_code[] = {
    0xFA, 0x8C, 0xC8, 0x8E, 0xD8, 0x8E, 0xD0, 0xBC, 0xF0, 0x0F, 0xBE, 0x00, 0x06, 0xAD, 0x83, 0xF8,
    0xFF, 0x74, 0x11, 0x89, 0xC2, 0xAC, 0xF6, 0xC6, 0x80, 0x75, 0x03, 0xEE, 0xEB, 0xEF, 0x80, 0xE6,
    0x7F, 0xEC, 0xEB, 0xE9, 0x0F, 0x01, 0x16, 0x00, 0x04, 0x66, 0x0F, 0x01, 0x1E, 0x10, 0x04, 0x66,
    0xA1, 0x24, 0x04, 0x0F, 0x22, 0xD8, 0x66, 0xA1, 0x20, 0x04, 0x0F, 0x22, 0xC0, 0xEA, 0x42, 0x00,
    0x08, 0x00, 0xB8, 0x10, 0x00, 0x8E, 0xD8, 0x8E, 0xD0, 0x66, 0xBC, 0x40, 0x04, 0x00, 0x00, 0x66,
    0x0F, 0x01, 0x16, 0x08, 0x04, 0x0F, 0x00, 0x16, 0x18, 0x04, 0x0F, 0x00, 0x1E, 0x1A, 0x04, 0x8E,
    0x06, 0x30, 0x04, 0x8E, 0x26, 0x32, 0x04, 0x8E, 0x2E, 0x34, 0x04, 0x66, 0x61, 0x2E, 0x8E, 0x1E,
    0x36, 0x04, 0x66, 0xCF};      // собрано из sim/rom/snap.S
static std::vector<u32> dirty_list; static std::vector<bool> dirty;     // секторы диска, записанные с начала работы
static void mark_dirty(u32 lba, u32 n) { for (; n--; lba++) if (!dirty[lba]) { dirty[lba] = true; dirty_list.push_back(lba); } }
static bool snap_ready() {
    if (!prot() || c.cpl != 3 || pic[0].isr || pic[1].isr || !ring.empty() || blk.active || ide.phase || irq_wait() || shadow || halted) return false;
    if (c.cr0 >> 31) for (u32 a = 0xD0000; a < 0xD2000; a += 4096) {    // Windows: программа снимка лежит здесь и включит страницы на ходу
        const u32 pde = phys_rd((c.cr3 & 0xFFFFF000) + (a >> 22) * 4, 4);
        if (!(pde & 1) || (phys_rd((pde & 0xFFFFF000) + (a >> 12) * 4, 4) & 0xFFFFF001) != (a | 1)) return false;
    }
    if (pit[0].high || pit[0].latched || kbc.q_r != kbc.q_w || (blk.status & 0x88) || sb.playing) return false;
    for (int i = 0; i < 6; i++) {
        const Seg &g = c.s[i]; Desc d;
        if (!(g.sel & 0xFFFC)) continue;
        if (!desc_get(g.sel, d)) return false;
        const Seg q = desc_seg(g.sel, d);
        if (q.base != g.base || q.limit != g.limit || (q.type | 1) != (g.type | 1) || q.big != g.big) return false;
    }
    return true;
}
// Физический адрес байта кода без отказов: false — страницы нет в памяти.
static bool peek_code(u32 l, u32 &a) {
    a = l;
    if (c.cr0 >> 31) {
        const u32 pde = phys_rd((c.cr3 & 0xFFFFF000) + (l >> 22) * 4, 4); if (!(pde & 1)) return false;
        const u32 pte = phys_rd((pde & 0xFFFFF000) + (l >> 12 & 1023) * 4, 4); if (!(pte & 1)) return false;
        a = (pte & 0xFFFFF000) | (l & 0xFFF);
    }
    return a < RAM_TOP;
}
static void put32(u32 a, u32 v) { memcpy(ram + 0xD0000 + a, &v, 4); }
static void put16(u32 a, u32 v) { memcpy(ram + 0xD0000 + a, &v, 2); }
static void snap_save(const std::string &path) {
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) { printf("не создать %s\n", path.c_str()); return; }
    static u8 keep[0x2000]; u8 vector[5]; memcpy(keep, ram + 0xD0000, sizeof keep); memcpy(vector, ram + 0xFFFF0, 5);
    memcpy(ram + 0xD0000, snap_code, sizeof snap_code);
    put16(0x400, 23); put32(0x402, 0xD0500);
    put16(0x408, c.gdt_lim); put32(0x40A, c.gdt_base);
    put16(0x410, c.idt_lim); put32(0x412, c.idt_base);
    put16(0x418, c.ldt.sel); put16(0x41A, c.tr.sel); put32(0x420, c.cr0); put32(0x424, c.cr3);
    put16(0x430, c.s[ES].sel); put16(0x432, c.s[FS].sel); put16(0x434, c.s[GS].sel); put16(0x436, c.s[DS].sel);
    const int order[8] = {EDI, ESI, EBP, ESP, EBX, EDX, ECX, EAX};
    for (int i = 0; i < 8; i++) put32(0x440 + 4 * i, c.r[order[i]].d);
    put32(0x460, c.eip); put32(0x464, c.s[CS].sel); put32(0x468, c.fl); put32(0x46C, c.r[ESP].d); put32(0x470, c.s[SS].sel);
    put32(0x500, 0); put32(0x504, 0); put32(0x508, 0x0000FFFF); put32(0x50C, 0x00009A0D); put32(0x510, 0x0000FFFF); put32(0x514, 0x0000920D);
    u32 at = 0x600;
    auto out = [&](u32 port, u32 v) { put16(at, port); ram[0xD0000 + at + 2] = (u8)v; at += 3; };
    out(0x92, fast_a20 ? 2 : 0);
    for (int i = 0; i < 2; i++) { const u32 p = i ? 0xA0 : 0x20; out(p, 0x11); out(p + 1, pic[i].base); out(p + 1, i ? 2 : 4); out(p + 1, 1); out(p + 1, pic[i].imr); out(p, pic[i].read_isr ? 0x0B : 0x0A); }
    out(0x43, 0x30 | pit[0].mode << 1); out(0x40, pit[0].reload & 255); out(0x40, pit[0].reload >> 8 & 255);
    out(0x70, cmos.index);
    out(0x3C2, vg.misc);
    for (int i = 0; i < 5; i++) { out(0x3C4, i); out(0x3C5, vg.seq[i]); }
    for (int i = 0; i < 9; i++) { out(0x3CE, i); out(0x3CF, vg.gc[i]); }
    for (int i = 0; i < 25; i++) { out(0x3D4, i); out(0x3D5, vg.crtc[i]); }
    out(0x83DA, 0);
    for (int i = 0; i < 21; i++) { out(0x3C0, i); out(0x3C0, vg.attr[i]); }
    out(0x3C0, 0x20);
    out(0x3C8, 0);
    for (int i = 0; i < 768; i++) out(0x3C9, dac[i]);
    out(0x3C4, vg.si); out(0x3CE, vg.gi); out(0x3D4, vg.ci);
    for (int i : {0, 4, 8, 12, 13}) out(0x540 + i, vbe[i]);
    put16(at, 0xFFFF);
    if (at + 2 > sizeof keep + 0) printf("снимок: список портов не поместился (%X)\n", at);
    ram[0xFFFF0] = 0xEA; ram[0xFFFF1] = 0; ram[0xFFFF2] = 0; ram[0xFFFF3] = 0; ram[0xFFFF4] = 0xD0;
    const u32 busy = xlat(c.gdt_base + (c.tr.sel & 0xFFF8) + 5, false, false); const u8 was = ram[busy];
    if (c.tr.sel & 0xFFFC) ram[busy] = was & ~2;            // LTR принимает только «незанятую» задачу
    const u32 head[8] = {0x50414E53, sizeof ide, sizeof kbc, sizeof cmos, (u32)dirty_list.size(), kbc_a20, blk.status, 0};
    fwrite(head, 4, 8, f); fwrite(ram, 1, 8 * 1024 * 1024, f);
    static u8 planes[4 * 65536];
    for (int a = 0; a < 65536; a++) for (int i = 0; i < 4; i++) planes[a * 4 + i] = vram[i][a];
    fwrite(planes, 1, sizeof planes, f); fwrite(tab, 4, 1024, f);
    fwrite(&ide, 1, sizeof ide, f); fwrite(&kbc, 1, sizeof kbc, f); fwrite(&cmos, 1, sizeof cmos, f);
    for (u32 lba : dirty_list) { fwrite(&lba, 4, 1, f); fwrite(hdd.data() + (size_t)lba * 512, 1, 512, f); }
    fclose(f);
    ram[busy] = was; memcpy(ram + 0xD0000, keep, sizeof keep); memcpy(ram + 0xFFFF0, vector, 5);
    printf("СНИМОК %s: %.3f мс, %04X:%08X, изменено секторов %zu\n", path.c_str(), cyc / MS, c.s[CS].sel, c.eip, dirty_list.size());
}
// Прочитать снимок: память, экран, таблица портов, устройства, диск. Процессор — после сброса, дальше работает snap.S.
static void snap_load(const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb"); u32 head[8];
    if (!f || fread(head, 4, 8, f) != 8 || head[0] != 0x50414E53 || head[1] != sizeof ide || head[2] != sizeof kbc || head[3] != sizeof cmos) { printf("снимок не читается\n"); exit(2); }
    static u8 planes[4 * 65536]; static pc_ide_t i2; pc_kbc_t k2; pc_cmos_t c2;
    bool ok = fread(ram, 1, 8 * 1024 * 1024, f) == 8 * 1024 * 1024 && fread(planes, 1, sizeof planes, f) == sizeof planes && fread(tab, 4, 1024, f) == 1024
        && fread(&i2, 1, sizeof i2, f) == sizeof i2 && fread(&k2, 1, sizeof k2, f) == sizeof k2 && fread(&c2, 1, sizeof c2, f) == sizeof c2;
    for (int a = 0; a < 65536; a++) for (int i = 0; i < 4; i++) vram[i][a] = planes[a * 4 + i];
    i2.hw = ide.hw; for (int i = 0; i < 2; i++) i2.unit[i].blk = ide.unit[i].blk;
    k2.hw = kbc.hw; c2.now = cmos.now; c2.ctx = cmos.ctx; ide = i2; kbc = k2; cmos = c2;
    for (u32 i = 0; i < head[4] && ok; i++) { u32 lba; ok = fread(&lba, 4, 1, f) == 1 && fread(hdd.data() + (size_t)lba * 512, 1, 512, f) == 512; if (!dirty[lba]) { dirty[lba] = true; dirty_list.push_back(lba); } }
    fclose(f);
    if (!ok) { printf("снимок оборван\n"); exit(2); }
    kbc_a20 = head[5]; blk.status = (u8)head[6]; a20_update();
}

// ------------------------------------------------------------------ управление на ходу (live=)
// Строки файла исполняются по одной; то, что требует времени ПК (клавиши, путь мыши), раскладывается в очередь
// мелких дел live_todo: одно дело — раз в 20 мс времени ПК.
static std::vector<u8> render();
static std::deque<std::vector<u8>> live_keys; static std::deque<std::array<int, 3>> live_mouse;
static u64 live_until = 0, live_next = 0; static size_t live_at = 0; static std::string live_text;
static bool live_wait_text = false;
static void live_type(const std::string &t) {
    static const struct { char c; u8 code; } map[] = {{'a',0x1C},{'b',0x32},{'c',0x21},{'d',0x23},{'e',0x24},{'f',0x2B},{'g',0x34},{'h',0x33},{'i',0x43},{'j',0x3B},{'k',0x42},{'l',0x4B},{'m',0x3A},{'n',0x31},{'o',0x44},{'p',0x4D},{'q',0x15},{'r',0x2D},{'s',0x1B},{'t',0x2C},{'u',0x3C},{'v',0x2A},{'w',0x1D},{'x',0x22},{'y',0x35},{'z',0x1A},
        {'0',0x45},{'1',0x16},{'2',0x1E},{'3',0x26},{'4',0x25},{'5',0x2E},{'6',0x36},{'7',0x3D},{'8',0x3E},{'9',0x46},{' ',0x29},{'.',0x49},{'-',0x4E},{'/',0x4A},{'\\',0x5D},{'=',0x55},{',',0x41},{';',0x4C}};
    for (char ch : t) {
        bool shift = false; char c = ch;
        if (c >= 'A' && c <= 'Z') { c += 32; shift = true; } else if (c == ':') { c = ';'; shift = true; } else if (c == '?') { c = '/'; shift = true; } else if (c == '_') { c = '-'; shift = true; }
        for (const auto &m : map) if (m.c == c) {
            if (shift) live_keys.push_back({0x12});
            live_keys.push_back({m.code}); live_keys.push_back({0xF0, m.code});
            if (shift) live_keys.push_back({0xF0, 0x12});
        }
    }
}
static void live_step(const std::string &path, const std::string &out) {
    if (cyc >= live_next) {
        live_next = cyc + 20 * 33000;
        if (!live_keys.empty()) { pc_kbc_key(&kbc, live_keys.front().data(), (int)live_keys.front().size()); live_keys.pop_front(); return; }
        if (!live_mouse.empty() && pc_kbc_mouse_ready(&kbc)) { const auto m = live_mouse.front(); live_mouse.pop_front(); pc_kbc_mouse(&kbc, m[0], m[1], (u8)m[2]); }
    }
    if (!live_keys.empty() || !live_mouse.empty() || cyc < live_until || (live_wait_text && screen_text().find(live_text) == std::string::npos)) return;
    live_wait_text = false;
    for (bool told = false;; win_sleep(20)) {
        std::string line;
        if (FILE *f = fopen(path.c_str(), "rb")) {
            _fseeki64(f, (long long)live_at, SEEK_SET);
            for (int ch; (ch = fgetc(f)) != EOF;) { if (ch == '\n') { live_at = (size_t)_ftelli64(f); goto have; } if (ch != '\r') line += (char)ch; }
            line.clear();
        have:
            fclose(f);
        }
        if (line.empty()) { if (!told) { printf("ждёт: %.1f с работы ПК, программа на %04X:%08X\n", cyc / 33e6, c.s[CS].sel, c.eip); fflush(stdout); told = true; } if (net_on == 1) pc_nat_poll(&nat); else if (net_on) esp_net_poll(); continue; }
        printf("> %s\n", line.c_str());
        const size_t sp = line.find(' '); const std::string what = line.substr(0, sp), arg = sp == std::string::npos ? "" : line.substr(sp + 1);
        if (what == "run") live_until = cyc + (u64)(atof(arg.c_str()) * 33e6);
        else if (what == "until") { live_text = arg; live_wait_text = true; }
        else if (what == "type") live_type(arg);
        else if (what == "key") {               // коды через точку: 5A.F0.5A
            std::vector<u8> k;
            for (size_t q = 0; q + 1 < arg.size(); q += 3) { k.push_back((u8)strtoul(arg.substr(q, 2).c_str(), nullptr, 16)); if (k.back() != 0xE0 && k.back() != 0xF0) { live_keys.push_back(k); k.clear(); } }
        } else if (what == "click" || what == "right" || what == "move") {
            int x = 0, y = 0, times = 1; sscanf(arg.c_str(), "%d %d %d", &x, &y, &times);
            for (int i = 0; i < 24; i++) live_mouse.push_back({-120, 120, 0});           // в левый верхний угол
            // Шаг в 3 единицы Windows ускоряет ровно вдвое — 6 точек экрана; остаток проходим по одной.
            while (x > 0 || y > 0) {
                const int sx = x >= 6 ? 3 : x > 0 ? 1 : 0, sy = y >= 6 ? 3 : y > 0 ? 1 : 0;
                if ((sx == 3) != (sy == 3) && sx && sy) { live_mouse.push_back({sx == 3 ? 3 : 0, sy == 3 ? -3 : 0, 0}); x -= sx == 3 ? 6 : 0; y -= sy == 3 ? 6 : 0; continue; }
                live_mouse.push_back({sx, -sy, 0}); x -= sx == 3 ? 6 : sx; y -= sy == 3 ? 6 : sy;
            }
            for (int i = 0; i < times && what != "move"; i++) { live_mouse.push_back({0, 0, what == "right" ? 2 : 1}); live_mouse.push_back({0, 0, 0}); }
        } else if (what == "shot") {
            const std::vector<u8> px = text_mode() ? std::vector<u8>() : render();
            if (px.empty()) printf("%s", screen_text().c_str());
            else if (FILE *f = fopen((out + "/" + arg).c_str(), "wb")) { fprintf(f, "P6\n640 480\n255\n"); fwrite(px.data(), 1, px.size(), f); fclose(f); }
        } else if (what == "save") { if (FILE *f = fopen(arg.c_str(), "wb")) { fwrite(hdd.data(), 1, hdd.size(), f); fclose(f); } }
        else if (what == "netlog") net_show = atoi(arg.c_str());
        else if (what == "netregs") net_regs = atoi(arg.c_str());
        else if (what == "net") { if (net_on) { net_state(); printf("  контроллер прерываний: маска %02X/%02X, запросы %02X/%02X, в работе %02X/%02X\n", pic[0].imr, pic[1].imr, pic[0].irr, pic[1].irr, pic[0].isr, pic[1].isr); } }
        else if (what == "quit") { stop_now = true; stop_why = "команда quit"; }
        else printf("незнакомая команда\n");
        return;
    }
}

int main(int argc, char **argv) {
    if (argc < 4) { printf("pc_fast ПАПКА СЕКУНД ДИСК [имя=значение…] — подробности в начале pc_fast.cpp\n"); return 2; }
    setvbuf(stdout, nullptr, _IOFBF, 1 << 16);
    const std::string out = argv[1];
    const u64 max_cyc = (u64)(atof(argv[2]) * 33e6);
    std::string bios, vga, cd, keys_text, until, save, dump, load, live, code_bytes, code_file; std::vector<std::pair<u64, std::string>> snaps; double shot_ms = 2000; int cpi = 5; double wiggle = 0; u32 seed = 1;
    for (int i = 4; i < argc; i++) {
        const std::string a = argv[i]; const size_t eq = a.find('=');
        const std::string k = a.substr(0, eq), v = eq == std::string::npos ? "" : a.substr(eq + 1);
        if (k == "bios") bios = v; else if (k == "vga") vga = v; else if (k == "cd") cd = v; else if (k == "keys") keys_text = v;
        else if (k == "until") until = v; else if (k == "save") save = v; else if (k == "dump") dump = v; else if (k == "load") load = v; else if (k == "post") stop_post = (int)strtol(v.c_str(), nullptr, 16);
        else if (k == "snap") { const size_t q = v.find(':'); snaps.push_back({(u64)(atof(v.c_str()) * 33e6), v.substr(q + 1)}); } else if (k == "shot") shot_ms = atof(v.c_str());
        else if (k == "snapcode") { const size_t q = v.find(':'); for (size_t z = 0; z + 1 < q; z += 2) code_bytes.push_back((char)strtoul(v.substr(z, 2).c_str(), nullptr, 16)); code_file = v.substr(q + 1); }
        else if (k == "faults") fault_print = atoi(v.c_str()); else if (k == "delay") esp_delay = strtoull(v.c_str(), nullptr, 10); else if (k == "cpi") cpi = atoi(v.c_str()); else if (k == "wiggle") wiggle = atof(v.c_str()); else if (k == "path") { path_a = (u64)(atof(v.c_str()) * MS); const size_t q = v.find(':'), w = v.find(':', q + 1); path_b = (u64)(atof(v.substr(q + 1).c_str()) * MS);
            path_file = fopen(v.substr(w + 1).c_str(), "w"); if (!path_file) { printf("не открыть файл пути\n"); return 2; } }
        else if (k == "iolog") { iolog_a = atof(v.c_str()); iolog_b = atof(v.substr(v.find(':') + 1).c_str()); } else if (k == "net") net_on = atoi(v.c_str()); else if (k == "netlog") net_show = atoi(v.c_str()); else if (k == "netregs") net_regs = atoi(v.c_str()); else if (k == "live") live = v; else if (k == "seed") seed = (u32)strtoul(v.c_str(), nullptr, 0);
        else if (k == "trap" || k == "watch") { unsigned s, e; if (sscanf(v.c_str(), "%x:%x", &s, &e) == 2) points.push_back({s, e, k == "trap", 0}); }
        else if (k == "mem") { unsigned s, e; if (sscanf(v.c_str(), "%x-%x", &s, &e) == 2) { watch_lo = s; watch_hi = e; } }
        else { printf("незнакомый параметр %s\n", k.c_str()); return 2; }
    }
    struct Key { u64 at; std::vector<u8> codes; };
    std::vector<Key> keys;
    for (size_t p = 0; p < keys_text.size() && keys_text != "-";) {
        size_t e = keys_text.find(',', p); if (e == std::string::npos) e = keys_text.size();
        const std::string one = keys_text.substr(p, e - p); const size_t col = one.find(':');
        Key k; k.at = (u64)(atof(one.c_str()) * MS);
        for (size_t q = col + 1; q < one.size(); q += 3) k.codes.push_back((u8)strtoul(one.substr(q, 2).c_str(), nullptr, 16));
        keys.push_back(k); p = e + 1;
    }
    hdd = load_file(argv[3]); dirty.assign(hdd.size() / 512 + 1, false);
    const auto rom = load_file(bios), vrom = load_file(vga);
    memcpy(ram + 0x100000 - rom.size(), rom.data(), rom.size());
    memcpy(ram + 0xC0000, vrom.data(), vrom.size());
    memcpy(tab, pc_iotab_default, sizeof tab);
    const pc_hw_t hw = {nullptr, hw_tab_set, hw_irq, hw_irq_drop, hw_status, hw_buf_put, hw_buf_get, hw_buf_start, hw_a20, hw_cpu_reset, hw_net_tab, hw_net_put, hw_net_get, hw_net_start};
    const pc_blk_t disk = {nullptr, (uint32_t)(hdd.size() / 512), hdd_read, hdd_write};
    pc_ide_init(&ide, &hw); pc_ide_attach(&ide, 0, PC_IDE_DISK, &disk);
    if (!cd.empty()) {
        pc_ide_attach(&ide, 1, PC_IDE_CDROM, nullptr);
        if (cd != "-") { cd_image = load_file(cd); const pc_blk_t b = {nullptr, (uint32_t)(cd_image.size() / 2048), cd_read, nullptr}; pc_ide_insert(&ide, 1, &b); }
    }
    pc_ide_reset(&ide); pc_kbc_init(&kbc, &hw); pc_kbc_reset(&kbc); pc_snd_init(&snd); pc_sb_init(&sb, &hw, &snd, sb_mem, nullptr); pc_sb_reset(&sb);
    pc_cmos_init(&cmos, hw_now, nullptr, RAM_TOP / 1024, 1);
    if (net_on == 2) netp = esp_net_start(&hw);
    if (net_on == 1) {
        static u8 net_mem[PC_NAT_TCP * (PC_NAT_OUT + PC_NAT_IN)];
        static const uint8_t mac[6] = {0x02, 0x56, 0x44, 0x34, 0x86, 0x01};
        const pc_nat_host_t host = win_net(net_ms, net_room, net_frame);
        pc_nat_init(&nat, &host, net_mem); pc_net_init(&net_own, &hw, mac, net_tx, nullptr);
    }
    vga_reset(); a20_update(); cpu_reset(); for (Pic &p : pic) p.imr = 0xFF;
    if (!load.empty()) snap_load(load);
    size_t snap_next = 0;

    size_t key_next = 0; u64 ms_next = 0, look = 0, shot_next = 0, commands = 0; int shots = 0; std::string text_prev; std::vector<u8> shot_prev;
    while (cyc < max_cyc && !stop_now) {
        if (cyc >= next_evt) {
            while (!ring.empty() && ring.front().first <= cyc) { const u32 ev = ring.front().second; ring.pop_front(); event(ev); }
            while (cyc >= pit_next) { irq_raise(0); pit[0].fired++; pit_plan(); }
            if (cyc >= ms_next) {
                ms_next = cyc + 33000;
                if (sb.playing) pc_sb_run(&sb, now8());
                snd.ev_r = snd.ev_w; snd.dac_r = snd.dac_w;
                if (net_on) {
                    if (net_on == 1) pc_nat_poll(&nat); else esp_net_poll();
                    while (!net_in.empty() && pc_net_room(netp, (int)net_in.front().size())) { pc_net_rx(netp, net_in.front().data(), (int)net_in.front().size()); net_in.pop_front(); }
                    // Сеть живёт по настоящим часам: пока есть соединения, ПК не идёт быстрее, чем вдвое против них.
                    static u64 base_cyc = 0; static unsigned base_real = 0;
                    if (!(net_on == 1 ? pc_nat_active(&nat) : esp_net_active())) { base_cyc = cyc; base_real = win_ticks(); }
                    else if ((cyc - base_cyc) / 66000 > win_ticks() - base_real) win_sleep(1);
                }
                if (!live.empty()) live_step(live, out);
                static u64 mouse_at = 0;
                if (wiggle > 0 && cyc >= mouse_at && pc_kbc_mouse_ready(&kbc)) {
                    seed = seed * 1103515245 + 12345;
                    pc_kbc_mouse(&kbc, (int)(seed >> 16 & 15) - 8, (int)(seed >> 20 & 15) - 7, 0);
                    mouse_at = cyc + (u64)(wiggle * MS * (0.5 + (seed >> 24 & 255) / 256.0));
                }
                if (key_next < keys.size() && cyc >= keys[key_next].at) { pc_kbc_key(&kbc, keys[key_next].codes.data(), (int)keys[key_next].codes.size()); key_next++; }
            }
            if (cyc >= look) {                          // экран — 8 раз в секунду
                look = cyc + 4125000;
                if (text_mode()) {
                    const std::string text = screen_text();
                    if (text != text_prev) {
                        text_prev = text; printf("экран, %.0f мс (программа на %04X:%08X):\n%s", cyc / MS, c.s[CS].sel, c.eip, text.c_str());
                        if (!until.empty() && text.find(until) != std::string::npos) { stop_now = true; stop_why = "искомый текст на экране"; }
                    }
                } else if (cyc >= shot_next) {
                    shot_next = cyc + (u64)(shot_ms * MS);
                    std::vector<u8> px = render();
                    if (px != shot_prev) {
                        char name[600]; snprintf(name, sizeof name, "%s/fast_%04d.ppm", out.c_str(), shots);
                        if (FILE *f = fopen(name, "wb")) { fprintf(f, "P6\n640 480\n255\n"); fwrite(px.data(), 1, px.size(), f); fclose(f); }
                        printf("кадр %d, %.0f мс (программа на %04X:%08X), секторов диска %u/%u, компакт-диска %u\n", shots++, cyc / MS, c.s[CS].sel, c.eip, disk_reads, disk_writes, cd_reads);
                        shot_prev.swap(px);
                    }
                }
                fflush(stdout);
            }
            next_evt = std::min({ms_next, pit_next, look, ring.empty() ? ~0ull : ring.front().first});
            irq_dirty = true;
        }
        if (want_reset) { want_reset = false; printf("  сброс процессора (%.3f мс), CMOS 0Fh = %02X\n", cyc / MS, cmos.ram[0x0F]);
            memcpy(ram + 0xFFFF0, rom.data() + rom.size() - 16, 16);       // снимок подменял первую команду BIOS своей заставкой
            cpu_reset(); a20_update(); }
        if (irq_dirty && (c.fl & IF) && !shadow) {
            if (irq_wait()) { halted = false; start_eip = c.eip; commit(); const int n = irq_take(); if (iolog_b > 0 && iolog_on(0)) iolog('P', 0, (u32)n); raise(n, false, false, 0, true); cyc += 40; }
            else irq_dirty = false;
        }
        if (halted) {
            if (!(c.fl & IF)) { stop_why = "процессор остановлен (HLT) с запретом прерываний"; break; }
            cyc = std::max(cyc + 1, next_evt); continue;
        }
        if (snap_next < snaps.size() && cyc >= snaps[snap_next].first && snap_ready()) snap_save(snaps[snap_next++].second);
        if (!code_file.empty()) {                               // искомая команда: сравнить байты по CS:EIP (страница кода в памяти, если есть)
            size_t z = 0;
            while (z < code_bytes.size()) { u32 a; if (!peek_code(c.s[CS].base + c.eip + (u32)z, a) || ram[a] != (u8)code_bytes[z]) break; z++; }
            if (z == code_bytes.size()) {
                const bool can = snap_ready(); printf("искомая команда: %.3f мс, %s\n", cyc / MS, can ? "снимок записан" : "снимок здесь невозможен"); dump_regs("перед ней:");
                if (can) { snap_save(code_file); code_file.clear(); }
            }
        }
        if (cyc >= path_a && cyc < path_b) fprintf(path_file, "%04X:%08X %08X %08X %08X %08X %08X %08X %08X %08X %08X\n", c.s[CS].sel, c.eip,
            c.r[EAX].d, c.r[ECX].d, c.r[EDX].d, c.r[EBX].d, c.r[ESP].d, c.r[EBP].d, c.r[ESI].d, c.r[EDI].d, c.fl);
        step(); commands++; cyc += cpi;
    }
    printf("ИТОГ: %.1f с работы ПК, команд %llu, отказов защиты %d; диск: прочитано %u, записано %u секторов, компакт-диск %u; %s\n", cyc / 33e6, (unsigned long long)commands,
           fault_count, disk_reads, disk_writes, cd_reads, stop_why.empty() ? "время вышло" : stop_why.c_str());
    dump_regs("в конце:");
    if (text_mode()) printf("%s", screen_text().c_str());
    if (!dump.empty()) if (FILE *f = fopen(dump.c_str(), "wb")) { fwrite(ram, 1, RAM_TOP, f); fclose(f); }
    if (!save.empty()) if (FILE *f = fopen(save.c_str(), "wb")) { fwrite(hdd.data(), 1, hdd.size(), f); fclose(f); }
    return 0;
}
