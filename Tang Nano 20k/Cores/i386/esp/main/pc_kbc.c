// Контроллер клавиатуры ПК (8042). Описание — в pc_kbc.h.
//
// ВЫХОДНОЙ БУФЕР. У 8042 одна ячейка на байт к процессору и флаг «полон» (бит 0 статуса). Пока процессор
// байт не прочёл, следующий ждёт в очереди. Прочёл — кладём следующий и даём прерывание: IRQ 1 для
// клавиатуры, IRQ 12 для мыши (бит 5 статуса говорит, чей байт).
#include "pc_kbc.h"
#include <string.h>

#define ST_OBF  0x01        // в выходном буфере байт
#define ST_SYS  0x04        // самопроверка пройдена
#define ST_CMD  0x08        // последняя запись — команда (порт 64h)
#define ST_KEYL 0x10        // клавиатура не заперта
#define ST_AUX  0x20        // байт — от мыши

// Перевод кодов набора 2 в набор 1 — таблица настоящего 8042.
static const uint8_t xlat[128] = {
    0xff, 0x43, 0x41, 0x3f, 0x3d, 0x3b, 0x3c, 0x58, 0x64, 0x44, 0x42, 0x40, 0x3e, 0x0f, 0x29, 0x59,
    0x65, 0x38, 0x2a, 0x70, 0x1d, 0x10, 0x02, 0x5a, 0x66, 0x71, 0x2c, 0x1f, 0x1e, 0x11, 0x03, 0x5b,
    0x67, 0x2e, 0x2d, 0x20, 0x12, 0x05, 0x04, 0x5c, 0x68, 0x39, 0x2f, 0x21, 0x14, 0x13, 0x06, 0x5d,
    0x69, 0x31, 0x30, 0x23, 0x22, 0x15, 0x07, 0x5e, 0x6a, 0x72, 0x32, 0x24, 0x16, 0x08, 0x09, 0x5f,
    0x6b, 0x33, 0x25, 0x17, 0x18, 0x0b, 0x0a, 0x60, 0x6c, 0x34, 0x35, 0x26, 0x27, 0x19, 0x0c, 0x61,
    0x6d, 0x73, 0x28, 0x74, 0x1a, 0x0d, 0x62, 0x6e, 0x3a, 0x36, 0x1c, 0x1b, 0x75, 0x2b, 0x63, 0x76,
    0x55, 0x56, 0x77, 0x78, 0x79, 0x7a, 0x0e, 0x7b, 0x7c, 0x4f, 0x7d, 0x4b, 0x47, 0x7e, 0x7f, 0x6f,
    0x52, 0x53, 0x50, 0x4c, 0x4d, 0x48, 0x01, 0x45, 0x57, 0x4e, 0x51, 0x4a, 0x37, 0x49, 0x46, 0x54,
};

static void show_status(pc_kbc_t *k) { k->hw.tab_set(k->hw.ctx, 0x64, k->status); }

// Если выходной буфер пуст, а в очереди есть байт — выставить его и дать прерывание.
static void pump(pc_kbc_t *k) {
    if ((k->status & ST_OBF) || k->q_r == k->q_w) return;
    const int aux = k->q_aux[k->q_r];
    k->out = k->q[k->q_r];
    k->q_r = (uint8_t)((k->q_r + 1) & 63);
    k->status = (uint8_t)((k->status & ~ST_AUX) | ST_OBF | (aux ? ST_AUX : 0));
    show_status(k);
    if (aux) { if (k->config & 0x02) k->hw.irq(k->hw.ctx, 12); }
    else if (k->config & 0x01) k->hw.irq(k->hw.ctx, 1);
}
static void put(pc_kbc_t *k, uint8_t byte, int aux) {
    if (((k->q_w + 1) & 63) == k->q_r) return;          // очередь полна: байт теряется, как у настоящего
    k->q[k->q_w] = byte;
    k->q_aux[k->q_w] = (uint8_t)aux;
    k->q_w = (uint8_t)((k->q_w + 1) & 63);
    pump(k);
}
// Ответ самого контроллера идёт мимо очереди и вытесняет то, что стояло в буфере.
static void reply(pc_kbc_t *k, uint8_t byte) {
    k->out = byte;
    k->status = (uint8_t)((k->status & ~ST_AUX) | ST_OBF);
    show_status(k);
    if (k->config & 0x01) k->hw.irq(k->hw.ctx, 1);
}

static void set_outport(pc_kbc_t *k, uint8_t value) {
    const uint8_t old = k->outport;
    k->outport = value;
    if ((old ^ value) & 0x02) k->hw.a20(k->hw.ctx, (value >> 1) & 1);
    if (!(value & 0x01)) { k->outport |= 0x01; k->hw.cpu_reset(k->hw.ctx); }    // линия сброса — импульс
}

// Команда клавиатуре (байт в порт 60h без команды контроллера). ACK — FAh.
static void keyboard_command(pc_kbc_t *k, uint8_t v) {
    if (k->kbd_cmd) {                                   // это байт к прошлой команде
        const uint8_t cmd = k->kbd_cmd;
        k->kbd_cmd = 0;
        put(k, 0xFA, 0);
        if (cmd == 0xF0 && v == 0) put(k, (k->config & 0x40) ? 0x41 : 0x02, 0);    // какой набор: второй
        return;
    }
    switch (v) {
    case 0xED: case 0xF0: case 0xF3: k->kbd_cmd = v; put(k, 0xFA, 0); break;     // светодиоды, набор, автоповтор
    case 0xEE: put(k, 0xEE, 0); break;                                             // эхо
    case 0xF2: put(k, 0xFA, 0); put(k, 0xAB, 0); put(k, (k->config & 0x40) ? 0x41 : 0x83, 0); break;   // кто ты
    case 0xF4: k->kbd_enabled = 1; put(k, 0xFA, 0); break;
    case 0xF5: k->kbd_enabled = 0; put(k, 0xFA, 0); break;
    case 0xF6: k->kbd_enabled = 1; put(k, 0xFA, 0); break;
    case 0xFF: k->kbd_enabled = 1; put(k, 0xFA, 0); put(k, 0xAA, 0); break;        // сброс: самопроверка прошла
    default: put(k, 0xFA, 0); break;
    }
}

// Команда мыши (после команды контроллера D4h).
static void mouse_command(pc_kbc_t *k, uint8_t v) {
    if (k->mouse_cmd) {
        if (k->mouse_cmd == 0xF3) k->mouse_rate = v; else k->mouse_res = v;
        k->mouse_cmd = 0;
        put(k, 0xFA, 1);
        return;
    }
    switch (v) {
    case 0xE8: case 0xF3: k->mouse_cmd = v; put(k, 0xFA, 1); break;               // разрешение, частота
    case 0xE9:                                                                     // состояние
        put(k, 0xFA, 1); put(k, k->mouse_stream ? 0x20 : 0x00, 1); put(k, k->mouse_res, 1); put(k, k->mouse_rate, 1);
        break;
    case 0xEB: put(k, 0xFA, 1); put(k, 0x08, 1); put(k, 0, 1); put(k, 0, 1); break;   // пакет по запросу
    case 0xF2: put(k, 0xFA, 1); put(k, 0x00, 1); break;                           // кто ты: обычная мышь
    case 0xF4: k->mouse_stream = 1; put(k, 0xFA, 1); break;
    case 0xF5: k->mouse_stream = 0; put(k, 0xFA, 1); break;
    case 0xF6: k->mouse_stream = 0; k->mouse_rate = 100; k->mouse_res = 2; put(k, 0xFA, 1); break;
    case 0xFF:                                                                     // сброс
        k->mouse_stream = 0; k->mouse_rate = 100; k->mouse_res = 2;
        put(k, 0xFA, 1); put(k, 0xAA, 1); put(k, 0x00, 1);
        break;
    default: put(k, 0xFA, 1); break;
    }
}

void pc_kbc_init(pc_kbc_t *k, const pc_hw_t *hw) {
    memset(k, 0, sizeof(*k));
    k->hw = *hw;
}

void pc_kbc_reset(pc_kbc_t *k) {
    k->status = ST_KEYL | ST_SYS;
    k->config = 0x45;                   // перевод в набор 1, прерывание клавиатуры
    k->outport = 0x01;                  // сброс не тянем, A20 закрыта: её открывает BIOS или HIMEM
    k->pending = k->kbd_cmd = k->mouse_cmd = 0;
    k->kbd_enabled = 1;
    k->mouse_stream = 0; k->mouse_rate = 100; k->mouse_res = 2;
    k->break_next = 0;
    k->q_w = k->q_r = 0;
    show_status(k);
    k->hw.a20(k->hw.ctx, 0);
}

uint8_t pc_kbc_read(pc_kbc_t *k) {
    const uint8_t byte = k->out;
    // байт забрали — линия прерывания падает: запрос, который ещё не обслужен, снимается
    if (k->status & ST_OBF) k->hw.irq_drop(k->hw.ctx, (k->status & ST_AUX) ? 12 : 1);
    k->status &= (uint8_t)~(ST_OBF | ST_AUX);
    show_status(k);
    pump(k);
    return byte;
}

void pc_kbc_write(pc_kbc_t *k, uint16_t port, uint8_t v) {
    if (port == 0x64) {                                  // команда контроллеру
        k->status |= ST_CMD;
        k->pending = 0;
        switch (v) {
        case 0x20: reply(k, k->config); break;
        case 0x60: case 0xD1: case 0xD2: case 0xD3: case 0xD4: k->pending = v; break;   // ждут байт данных
        case 0xA7: k->config |= 0x20; break;
        case 0xA8: k->config &= (uint8_t)~0x20; break;
        case 0xA9: reply(k, 0x00); break;               // проверка линии мыши
        case 0xAA: reply(k, 0x55); k->status |= ST_SYS; break;     // самопроверка
        case 0xAB: reply(k, 0x00); break;               // проверка линии клавиатуры
        case 0xAD: k->config |= 0x10; break;
        case 0xAE: k->config &= (uint8_t)~0x10; break;
        case 0xC0: reply(k, 0x80); break;               // входной порт: клавиатура не заперта
        case 0xD0: reply(k, k->outport); break;
        default:
            if (v >= 0xF0 && !(v & 0x01)) k->hw.cpu_reset(k->hw.ctx);    // импульс на линии сброса (FEh)
            break;
        }
        show_status(k);
        return;
    }
    // порт 60h: байт данных
    k->status &= (uint8_t)~ST_CMD;
    const uint8_t cmd = k->pending;
    k->pending = 0;
    switch (cmd) {
    case 0x60: k->config = v; pump(k); break;
    case 0xD1: set_outport(k, v); break;
    case 0xD2: put(k, v, 0); break;
    case 0xD3: put(k, v, 1); break;
    case 0xD4: mouse_command(k, v); break;
    default:   keyboard_command(k, v); break;
    }
    show_status(k);
}

void pc_kbc_key(pc_kbc_t *k, const uint8_t *set2, int count) {
    for (int i = 0; i < count; i++) {
        const uint8_t c = set2[i];
        if (!k->kbd_enabled || (k->config & 0x10)) continue;
        if (!(k->config & 0x40)) { put(k, c, 0); continue; }        // без перевода — как есть
        if (c == 0xF0) { k->break_next = 1; continue; }             // отпускание: в наборе 1 это бит 7 кода
        if (c >= 0x80) { put(k, c, 0); continue; }                  // E0h, E1h и ответы — без изменений
        put(k, (uint8_t)(xlat[c] | (k->break_next ? 0x80 : 0)), 0);
        k->break_next = 0;
    }
}

int pc_kbc_ctrl_alt_del(pc_kbc_t *k) {
    // Set 2, левый Ctrl, левый Alt, расширенный Delete. Отпускаем в обратном порядке.
    static const uint8_t keys[] = {0x14, 0x11, 0xE0, 0x71, 0xE0, 0xF0, 0x71, 0xF0, 0x11, 0xF0, 0x14};
    const int bytes = (k->config & 0x40) ? 8 : (int)sizeof keys;
    if (!k->kbd_enabled || (k->config & 0x10) || k->break_next ||
        ((k->q_r - k->q_w - 1) & 63) < bytes) return -1;
    pc_kbc_key(k, keys, (int)sizeof keys);
    return 0;
}

int pc_kbc_mouse_ready(const pc_kbc_t *k) {
    if (!k->mouse_stream || (k->config & 0x20)) return 0;
    if ((k->status & (ST_OBF | ST_AUX)) == (ST_OBF | ST_AUX)) return 0;
    for (uint8_t i = k->q_r; i != k->q_w; i = (uint8_t)((i + 1) & 63)) if (k->q_aux[i]) return 0;
    return ((k->q_r - k->q_w - 1) & 63) >= 3;           // есть место на весь пакет
}

void pc_kbc_mouse(pc_kbc_t *k, int dx, int dy, int buttons) {
    if (!k->mouse_stream || (k->config & 0x20)) return;
    if (dx > 255) dx = 255;
    if (dx < -255) dx = -255;
    if (dy > 255) dy = 255;
    if (dy < -255) dy = -255;
    // байт 0: кнопки, бит 3 всегда 1, знаки сдвигов
    put(k, (uint8_t)(0x08 | (buttons & 7) | (dx < 0 ? 0x10 : 0) | (dy < 0 ? 0x20 : 0)), 1);
    put(k, (uint8_t)dx, 1);
    put(k, (uint8_t)dy, 1);
}
