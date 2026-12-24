// Часы и память настроек ПК (CMOS). Описание — в pc_cmos.h.
// Ячейки 00h…09h — время и дата, 0Ah…0Dh — состояние часов, дальше — настройки, которые читает BIOS:
// сколько памяти, какие диски, с чего грузиться.
#include "pc_cmos.h"
#include <string.h>

static uint8_t bcd(int v) { return (uint8_t)((v / 10) << 4 | (v % 10)); }

void pc_cmos_init(pc_cmos_t *c, void (*now)(void *, pc_time_t *), void *ctx, uint32_t ram_kb, int hdd) {
    memset(c, 0, sizeof(*c));
    c->now = now;
    c->ctx = ctx;
    const uint32_t ext = ram_kb > 1024 ? ram_kb - 1024 : 0;     // память выше 1 МБ
    c->ram[0x0A] = 0x26;                // делитель 32768 Гц, такт 1024 Гц
    c->ram[0x0B] = 0x02;                // 24 часа, числа в двоично-десятичном виде
    c->ram[0x0D] = 0x80;                // батарея в порядке
    c->ram[0x10] = 0x00;                // дисководов нет
    c->ram[0x12] = hdd ? 0xF0 : 0x00;   // первый жёсткий диск — тип «в ячейке 19h»
    c->ram[0x19] = hdd ? 47 : 0;
    // Ячейка 39h, биты 1:0 — как BIOS пересчитывает первый диск для программ: 1 — «LBA». Диску больше 504 МБ BIOS
    // тогда даёт 32 головки вместо 16, и DOS видит его целиком (до 1008 МБ). Диски до 504 МБ от этого не меняются:
    // им BIOS оставляет 16 головок.
    c->ram[0x39] = 0x01;
    c->ram[0x14] = 0x04;                // оборудование: мышь PS/2; сопроцессора нет; видео — VGA
    c->ram[0x15] = 0x80; c->ram[0x16] = 0x02;                       // 640 КБ основной памяти
    c->ram[0x17] = (uint8_t)ext; c->ram[0x18] = (uint8_t)(ext >> 8);
    c->ram[0x30] = (uint8_t)ext; c->ram[0x31] = (uint8_t)(ext >> 8);
    c->ram[0x32] = 0x20;                // век
    c->ram[0x3D] = 0x23;                // порядок загрузки (BIOS Bochs и SeaBIOS): CD-ROM, затем жёсткий диск
}

// Байт 0Fh — «что делать BIOS после сброса». На процессоре 286 сброс был единственным выходом из защищённого режима, и
// программы оставляли здесь записку «это не включение, верни управление мне». Расширитель DOS/4GW (с ним идёт Doom)
// держит тут 09, пока программа работает в защищённом режиме, и стирает при каждом выходе в DOS. Наш BIOS числа 09 не
// знает: пишет «Unimplemented shutdown status» и останавливается. Байт он при этом уже обнулил, поэтому RESET PC после
// Doom срабатывал со второго раза. Кнопка RESET — это «начать заново», записка ей не нужна.
void pc_cmos_reset(pc_cmos_t *c) {
    c->ram[0x0F] = 0;
    c->index = 0;
}

void pc_cmos_index(pc_cmos_t *c, uint8_t value) { c->index = value & 0x7F; }

uint8_t pc_cmos_read(pc_cmos_t *c) {
    pc_time_t t = {2026, 1, 1, 0, 0, 0, 5};
    if (c->index < 0x0A || c->index == 0x32) {
        if (c->now) c->now(c->ctx, &t);
        switch (c->index) {
        case 0x00: return bcd(t.second);
        case 0x02: return bcd(t.minute);
        case 0x04: return bcd(t.hour);
        case 0x06: return bcd(t.weekday);
        case 0x07: return bcd(t.day);
        case 0x08: return bcd(t.month);
        case 0x09: return bcd(t.year % 100);
        case 0x32: return bcd(t.year / 100);
        default: break;                 // будильник — из памяти
        }
    }
    if (c->index == 0x0C) { const uint8_t v = c->ram[0x0C]; c->ram[0x0C] = 0; return v; }   // чтение снимает флаги
    return c->ram[c->index];
}

void pc_cmos_write(pc_cmos_t *c, uint8_t value) {
    if (c->index == 0x0C || c->index == 0x0D) return;    // только чтение
    c->ram[c->index] = value;
}
