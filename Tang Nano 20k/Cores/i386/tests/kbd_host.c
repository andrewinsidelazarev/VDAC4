// Проверка контроллера клавиатуры и часов CMOS на ПК (22.12.2026): те же pc_kbc.c и pc_cmos.c, что пойдут
// в слой ESP. «Программа ПК» — функции out64/out60/in60/in64: порты 60h и 64h устроены «с ожиданием»,
// поэтому обращение сразу попадает в устройство; статус читается из таблицы портов, как в ПЛИС.
#include <stdio.h>
#include <string.h>
#include "pc_kbc.h"
#include "pc_cmos.h"

static int checks = 0, errors = 0;
#define CHECK(what, got, want) do { checks++; if ((long long)(got) != (long long)(want)) { errors++; \
    printf("ОШИБКА %s: получено %llX, ждали %llX (строка %d)\n", what, (unsigned long long)(got), (unsigned long long)(want), __LINE__); } } while (0)

static uint8_t tab64;                   // ответ порта 64h в таблице портов
static int irq1, irq12, drop1, drop12, a20_line = -1, resets;
static pc_kbc_t kbc;
static void hw_tab_set(void *c, uint16_t port, uint8_t v) { (void)c; if (port == 0x64) tab64 = v; }
static void hw_irq(void *c, int line) { (void)c; if (line == 1) irq1++; if (line == 12) irq12++; }
static void hw_irq_drop(void *c, int line) { (void)c; if (line == 1) drop1++; if (line == 12) drop12++; }
static void hw_a20(void *c, int on) { (void)c; a20_line = on; }
static void hw_reset(void *c) { (void)c; resets++; }
static void out64(uint8_t v) { pc_kbc_write(&kbc, 0x64, v); }
static void out60(uint8_t v) { pc_kbc_write(&kbc, 0x60, v); }
static uint8_t in60(void) { return pc_kbc_read(&kbc); }
static uint8_t in64(void) { return tab64; }
static void now(void *c, pc_time_t *t) { (void)c; t->year = 2026; t->month = 12; t->day = 22; t->hour = 3; t->minute = 45; t->second = 59; t->weekday = 3; }

int main(void) {
    pc_hw_t hw;
    memset(&hw, 0, sizeof hw);
    hw.tab_set = hw_tab_set; hw.irq = hw_irq; hw.irq_drop = hw_irq_drop; hw.a20 = hw_a20; hw.cpu_reset = hw_reset;
    pc_kbc_init(&kbc, &hw);
    pc_kbc_reset(&kbc);
    CHECK("сброс: статус", in64(), 0x14);
    CHECK("сброс: A20 закрыта", a20_line, 0);

    // --- команды контроллера
    out64(0xAA);
    CHECK("самопроверка: байт готов", in64() & 0x01, 1);
    CHECK("самопроверка: 55h", in60(), 0x55);
    CHECK("после чтения буфер пуст", in64() & 0x01, 0);
    out64(0x20);
    CHECK("байт команд", in60(), 0x45);
    out64(0xAB); CHECK("линия клавиатуры", in60(), 0x00);
    out64(0xA9); CHECK("линия мыши", in60(), 0x00);

    // --- клавиши: нажатие и отпускание «A», стрелка вверх (с приставкой E0h)
    irq1 = 0;
    const uint8_t a_down[] = {0x1C}, a_up[] = {0xF0, 0x1C}, up_down[] = {0xE0, 0x75}, up_up[] = {0xE0, 0xF0, 0x75};
    pc_kbc_key(&kbc, a_down, 1);
    CHECK("клавиша: прерывание", irq1, 1);
    CHECK("клавиша: статус «байт от клавиатуры»", in64() & 0x21, 0x01);
    drop1 = 0;
    CHECK("клавиша A: код набора 1", in60(), 0x1E);
    CHECK("байт прочитан — запрос прерывания снят", drop1, 1);
    pc_kbc_key(&kbc, a_up, 2);
    CHECK("отпускание A", in60(), 0x9E);
    pc_kbc_key(&kbc, up_down, 2);
    pc_kbc_key(&kbc, up_up, 3);
    CHECK("очередь: пока байт не прочитан, прерывание одно", irq1, 3);
    CHECK("стрелка: приставка", in60(), 0xE0);
    CHECK("очередь: следующий байт — новое прерывание", irq1, 4);
    CHECK("стрелка: код", in60(), 0x48);
    CHECK("стрелка, отпускание: приставка", in60(), 0xE0);
    CHECK("стрелка, отпускание: код", in60(), 0xC8);
    CHECK("очередь пуста", in64() & 0x01, 0);
    const uint8_t keys[] = {0x76, 0x5A, 0x29, 0x16, 0x05};          // Esc, Enter, пробел, 1, F1
    pc_kbc_key(&kbc, keys, 5);
    CHECK("Esc", in60(), 0x01); CHECK("Enter", in60(), 0x1C); CHECK("пробел", in60(), 0x39);
    CHECK("клавиша 1", in60(), 0x02); CHECK("F1", in60(), 0x3B);

    // --- команды клавиатуре
    out60(0xF2);
    CHECK("кто ты: подтверждение", in60(), 0xFA); CHECK("кто ты: ABh", in60(), 0xAB); CHECK("кто ты: 41h", in60(), 0x41);
    out60(0xED); CHECK("светодиоды: подтверждение", in60(), 0xFA);
    out60(0x07); CHECK("светодиоды: байт принят", in60(), 0xFA);
    out60(0xFF); CHECK("сброс клавиатуры: подтверждение", in60(), 0xFA); CHECK("сброс клавиатуры: AAh", in60(), 0xAA);
    out60(0xEE); CHECK("эхо", in60(), 0xEE);
    out60(0xF5);  in60();
    pc_kbc_key(&kbc, a_down, 1);
    CHECK("клавиатура выключена: кодов нет", in64() & 0x01, 0);
    out60(0xF4); in60();

    // --- без перевода: коды набора 2 как есть
    out64(0x60); out60(0x05);
    pc_kbc_key(&kbc, a_up, 2);
    CHECK("без перевода: F0h", in60(), 0xF0); CHECK("без перевода: 1Ch", in60(), 0x1C);
    out64(0x60); out60(0x47);                                       // перевод и оба прерывания

    // --- линия A20 и сброс процессора
    out64(0xD1); out60(0xDF);
    CHECK("A20 открыта", a20_line, 1);
    out64(0xD0); CHECK("выходной порт", in60(), 0xDF);
    out64(0xD1); out60(0xDD);
    CHECK("A20 закрыта", a20_line, 0);
    resets = 0;
    out64(0xFE);
    CHECK("сброс процессора командой FEh", resets, 1);
    out64(0xD1); out60(0xDC);
    CHECK("сброс процессора линией порта", resets, 2);
    out64(0xFF);
    CHECK("FFh линий не трогает", resets, 2);

    // --- мышь
    irq12 = 0;
    out64(0xA8);
    out64(0xD4); out60(0xFF);
    CHECK("мышь: байт помечен «от мыши»", in64() & 0x21, 0x21);
    CHECK("мышь: прерывание 12", irq12, 1);
    drop12 = 0;
    CHECK("мышь, сброс: подтверждение", in60(), 0xFA);
    CHECK("байт мыши прочитан — запрос 12 снят", drop12, 1);
    CHECK("мышь, сброс: AAh", in60(), 0xAA); CHECK("мышь, сброс: 00h", in60(), 0x00);
    out64(0xD4); out60(0xF2);
    CHECK("мышь, кто ты: подтверждение", in60(), 0xFA); CHECK("мышь, кто ты: 00h", in60(), 0x00);
    pc_kbc_mouse(&kbc, 5, -3, 1);
    CHECK("мышь молчит, пока не включена", in64() & 0x01, 0);
    out64(0xD4); out60(0xF4); in60();
    pc_kbc_mouse(&kbc, 5, -3, 1);
    CHECK("мышь: кнопка и знаки", in60(), 0x29); CHECK("мышь: сдвиг по X", in60(), 0x05); CHECK("мышь: сдвиг по Y", in60(), 0xFD);
    pc_kbc_key(&kbc, a_down, 1);
    pc_kbc_mouse(&kbc, -1, 2, 0);
    CHECK("вперемешку: клавиша", in64() & 0x21, 0x01); in60();
    CHECK("вперемешку: мышь", in64() & 0x21, 0x21);
    CHECK("мышь: знак X", in60(), 0x18); CHECK("мышь: −1", in60(), 0xFF); CHECK("мышь: +2", in60(), 0x02);

    // --- часы и настройки
    pc_cmos_t cmos;
    pc_cmos_init(&cmos, now, NULL, 7680, 1);
    pc_cmos_index(&cmos, 0x00); CHECK("секунды", pc_cmos_read(&cmos), 0x59);
    pc_cmos_index(&cmos, 0x02); CHECK("минуты", pc_cmos_read(&cmos), 0x45);
    pc_cmos_index(&cmos, 0x04); CHECK("часы", pc_cmos_read(&cmos), 0x03);
    pc_cmos_index(&cmos, 0x07); CHECK("день", pc_cmos_read(&cmos), 0x22);
    pc_cmos_index(&cmos, 0x08); CHECK("месяц", pc_cmos_read(&cmos), 0x12);
    pc_cmos_index(&cmos, 0x09); CHECK("год", pc_cmos_read(&cmos), 0x26);
    pc_cmos_index(&cmos, 0x32); CHECK("век", pc_cmos_read(&cmos), 0x20);
    pc_cmos_index(&cmos, 0x8D); CHECK("батарея (бит 7 номера не считается)", pc_cmos_read(&cmos), 0x80);
    pc_cmos_index(&cmos, 0x17); const int lo = pc_cmos_read(&cmos);
    pc_cmos_index(&cmos, 0x18); CHECK("память выше 1 МБ, КБ", lo | pc_cmos_read(&cmos) << 8, 7680 - 1024);
    pc_cmos_index(&cmos, 0x15); CHECK("основная память, младший байт", pc_cmos_read(&cmos), 0x80);
    pc_cmos_index(&cmos, 0x12); CHECK("жёсткий диск есть", pc_cmos_read(&cmos), 0xF0);
    pc_cmos_index(&cmos, 0x40); pc_cmos_write(&cmos, 0xA7); CHECK("ячейка настроек", pc_cmos_read(&cmos), 0xA7);
    pc_cmos_index(&cmos, 0x0F); pc_cmos_write(&cmos, 0x0A); CHECK("байт 0Fh: программа велела вернуться к ней", pc_cmos_read(&cmos), 0x0A);
    pc_cmos_reset(&cmos);
    pc_cmos_index(&cmos, 0x0F); CHECK("после RESET байт 0Fh чист", pc_cmos_read(&cmos), 0x00);
    pc_cmos_index(&cmos, 0x40); CHECK("прочие настройки RESET не трогает", pc_cmos_read(&cmos), 0xA7);
    pc_cmos_index(&cmos, 0x0D); pc_cmos_write(&cmos, 0x00); CHECK("ячейка 0Dh только для чтения", pc_cmos_read(&cmos), 0x80);

    const int before = resets;
    const uint8_t cad1[] = {0x1d,0x38,0xe0,0x53,0xe0,0xd3,0xb8,0x9d};
    const uint8_t cad2[] = {0x14,0x11,0xe0,0x71,0xe0,0xf0,0x71,0xf0,0x11,0xf0,0x14};
    for (int x = 0; x < 2; x++) {
        pc_kbc_reset(&kbc);
        out64(0x60); out60(x ? 0x45 : 0x05);
        out64(0xad);
        CHECK("CAD disabled", pc_kbc_ctrl_alt_del(&kbc), -1);
        out64(0xae);
        const int size = x ? (int)sizeof cad1 : (int)sizeof cad2;
        for (int n = 0; n < 65 - size; n++) pc_kbc_key(&kbc, a_down, 1);
        CHECK("CAD отказ целиком", pc_kbc_ctrl_alt_del(&kbc), -1);
        CHECK("первый байт на месте", in60(), x ? 0x1e : 0x1c);
        CHECK("CAD помещается точно", pc_kbc_ctrl_alt_del(&kbc), 0);
        for (int n = 0; n < 64 - size; n++) CHECK("очередь до CAD", in60(), x ? 0x1e : 0x1c);
        for (int n = 0; n < size; n++) CHECK("CAD байт", in60(), x ? cad1[n] : cad2[n]);
        CHECK("CAD очередь пуста", in64() & 1, 0);
        CHECK("CAD без зависшего F0", kbc.break_next, 0);
    }
    CHECK("CAD без reset", resets, before);

    if (errors == 0) printf("PASS kbd_host: %d проверок\n", checks);
    else printf("FAIL kbd_host: ошибок %d из %d\n", errors, checks);
    return errors != 0;
}
