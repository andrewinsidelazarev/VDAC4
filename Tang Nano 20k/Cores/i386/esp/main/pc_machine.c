// Машина ПК со стороны ESP. Описание — в pc_machine.h.
//
// ПОРЯДОК В pc_machine_poll — главное правило схемы: сначала дочитать кольцо событий до конца, и только потом
// отвечать на «ожидание». Процессор ПК пишет в порты по порядку; запись «в кольцо» он не ждёт, а запись или
// чтение «с ожиданием» — ждёт. Если ответить на ожидание раньше, чем разобраны прежние записи, устройство
// ответит по устаревшему состоянию (например, CMOS — не из той ячейки).
#include "pc_machine.h"
#include "pc_iotab.h"
#include <string.h>

// Номера слов LINK (fpga/pc_link.sv)
#define L_CTRL    0x50
#define L_STATUS  0x51
#define L_WAIT    0x52
#define L_RESP    0x53
#define L_RING_RP 0x54
#define L_IRQ     0x55
#define L_BUF_CTL 0x56
#define L_BUF_ST  0x57
#define L_BR_ADDR 0x58
#define L_BR_CMD  0x59
#define L_BR_STAT 0x5A
#define L_TIME    0x5B
#define L_NET_CTL 0x5C
#define W_TABLE   0x1000
#define W_BRIDGE  0x1400
#define W_RING    0x1800
#define W_DISKBUF 0x1C00
#define W_NETBUF_PUT 0x2000             // буфер сетевой карты: пишется по одному адресу,
#define W_NETBUF_GET 0x1000             // читается по другому (почему — в fpga/pc_link.sv)

static void wr(pc_machine_t *m, uint32_t word, uint32_t value) {
    if (m->io.write(m->io.ctx, word * 4, &value, 1) != 0) m->error = 1;
}
static uint32_t rd(pc_machine_t *m, uint32_t word) {
    uint32_t value = 0;
    if (m->io.read(m->io.ctx, word * 4, &value, 1) != 0) m->error = 1;
    return value;
}

// Слово состояния ядро отдаёт из своего такта как есть: если чтение попало на смену счётчика, биты могут
// быть от разных значений. Читаем, пока два чтения подряд не совпадут.
static uint32_t rd_stable(pc_machine_t *m, uint32_t word) {
    uint32_t a = rd(m, word);
    for (int i = 0; i < 8; i++) {
        const uint32_t b = rd(m, word);
        if (a == b) break;
        a = b;
    }
    return a;
}

// ------------------------------------------------------------------ связь устройств с машиной
static void hw_tab_set(void *c, uint16_t port, uint8_t value) {
    pc_machine_t *m = c;
    wr(m, W_TABLE + (port & 0x3FF), (pc_iotab_default[port & 0x3FF] & 0x3FF00u) | value);
}
static void hw_irq(void *c, int line) { wr(c, L_IRQ, 1u << line); }
static void hw_irq_drop(void *c, int line) { wr(c, L_IRQ, 1u << (16 + line)); }
static void hw_disk_status(void *c, uint8_t st) { wr(c, L_BUF_ST, st); }
// Слова буфера блока (диска или сетевой карты): в слове LINK едет одно слово ПК, кусками по 64.
static void words_put(pc_machine_t *m, uint32_t window, const uint16_t *words, int count) {
    uint32_t part[64];
    for (int i = 0; i < count; ) {
        int n = count - i < 64 ? count - i : 64;
        for (int k = 0; k < n; k++) part[k] = words[i + k];
        if (m->io.write(m->io.ctx, (window + (uint32_t)i) * 4, part, (uint32_t)n) != 0) m->error = 1;
        i += n;
    }
}
static void words_get(pc_machine_t *m, uint32_t window, uint16_t *words, int count) {
    uint32_t part[64];
    for (int i = 0; i < count; ) {
        int n = count - i < 64 ? count - i : 64;
        if (m->io.read(m->io.ctx, (window + (uint32_t)i) * 4, part, (uint32_t)n) != 0) m->error = 1;
        for (int k = 0; k < n; k++) words[i + k] = (uint16_t)part[k];
        i += n;
    }
}
static void hw_buf_put(void *c, const uint16_t *words, int count) { words_put(c, W_DISKBUF, words, count); }
static void hw_buf_get(void *c, uint16_t *words, int count) { words_get(c, W_DISKBUF, words, count); }
static void hw_net_put(void *c, const uint16_t *words, int count) { words_put(c, W_NETBUF_PUT, words, count); }
static void hw_net_get(void *c, uint16_t *words, int count) { words_get(c, W_NETBUF_GET, words, count); }
static void hw_net_start(void *c, int words) { wr(c, L_NET_CTL, 1u << 24 | (uint32_t)words); }
static void hw_net_tab(void *c, uint16_t port, const uint32_t *entries, int count) {
    pc_machine_t *m = c;
    if (m->io.write(m->io.ctx, (W_TABLE + port) * 4u, entries, (uint32_t)count) != 0) m->error = 1;
}
static void hw_buf_start(void *c, int words, uint8_t end_status) {
    wr(c, L_BUF_CTL, 1u << 24 | (uint32_t)end_status << 16 | (uint32_t)words);
}
static void hw_a20(void *c, int on) {
    pc_machine_t *m = c;
    m->ctrl = (m->ctrl & ~2u) | (on ? 2u : 0);
    wr(m, L_CTRL, m->ctrl);
}
static void hw_cpu_reset(void *c) {
    pc_machine_t *m = c;
    wr(m, L_CTRL, m->ctrl | 0x100);                 // бит 8 — импульс сброса
}

// ------------------------------------------------------------------ мост памяти
// Команда моста: адрес, число слов, направление; ждём, пока ядро выполнит (номер команды сойдётся).
static int bridge(pc_machine_t *m, uint32_t addr, uint32_t words, int write) {
    m->bridge_seq = (m->bridge_seq + 1) & 0xFFFF;
    wr(m, L_BR_ADDR, addr);
    wr(m, L_BR_CMD, m->bridge_seq << 16 | (write ? 0x8000u : 0) | words);
    for (int i = 0; i < 2000; i++) {
        if ((rd(m, L_BR_CMD) & 0xFFFF) == m->bridge_seq && !(rd(m, L_BR_STAT) & 1)) return m->error ? -1 : 0;
    }
    m->error = 1;
    return -1;
}

int pc_machine_mem_write(pc_machine_t *m, uint32_t addr, const uint8_t *data, uint32_t len) {
    uint32_t words[64];
    while (len) {
        const uint32_t bytes = len < 2048 ? len : 2048, count = (bytes + 3) / 4;
        for (uint32_t i = 0; i < count; ) {         // буфер моста — по 64 слова за обмен
            const uint32_t n = count - i < 64 ? count - i : 64;
            for (uint32_t k = 0; k < n; k++) {
                uint32_t w = 0;
                for (int b = 3; b >= 0; b--) { const uint32_t at = (i + k) * 4 + (uint32_t)b; w = w << 8 | (at < bytes ? data[at] : 0xFF); }
                words[k] = w;
            }
            if (m->io.write(m->io.ctx, (W_BRIDGE + i) * 4, words, n) != 0) m->error = 1;
            i += n;
        }
        if (bridge(m, addr, count, 1) != 0) return -1;
        addr += bytes; data += bytes; len -= bytes;
    }
    return 0;
}

// Адрес и длина — любые. Ядро читает SDRAM пачками по 8 слов (32 байта), а пачка не переходит границу строки
// микросхемы (1 КБ): за ней счётчик столбца начинает строку сначала, и вместо нужных байтов приходят чужие. Поэтому
// каждую пачку начинаем с адреса, кратного 32, — тогда границу она не пересечёт никогда. До 22.12.2026 адрес шёл как
// есть: Sound Blaster берёт байты с произвольного места, и на каждой границе 1 КБ в звуке был щелчок.
int pc_machine_mem_read(pc_machine_t *m, uint32_t addr, uint8_t *data, uint32_t len) {
    uint32_t words[64];
    while (len) {
        const uint32_t skip = addr & 31;                              // лишние байты в начале первой пачки
        const uint32_t bytes = len < 2048 - skip ? len : 2048 - skip; // буфер моста — 512 слов
        if (bridge(m, addr - skip, (skip + bytes + 31) / 32 * 8, 0) != 0) return -1;
        const uint32_t end = (skip + bytes + 3) / 4;                  // слова буфера с нашими байтами: skip / 4 … end
        for (uint32_t i = skip / 4; i < end; ) {
            const uint32_t n = end - i < 64 ? end - i : 64;
            if (m->io.read(m->io.ctx, (W_BRIDGE + i) * 4, words, n) != 0) m->error = 1;
            for (uint32_t k = 0; k < n * 4; k++) {
                const uint32_t at = i * 4 + k;
                if (at >= skip && at < skip + bytes) data[at - skip] = (uint8_t)(words[k >> 2] >> (8 * (k & 3)));
            }
            i += n;
        }
        addr += bytes; data += bytes; len -= bytes;
    }
    return 0;
}

// ------------------------------------------------------------------ пуск
int pc_machine_init(pc_machine_t *m, const pc_link_io_t *io, uint32_t ram_kb,
                    void (*now)(void *, pc_time_t *), void *now_ctx) {
    memset(m, 0, sizeof(*m));
    m->io = *io;
    m->hw.ctx = m;
    m->hw.tab_set = hw_tab_set; m->hw.irq = hw_irq; m->hw.irq_drop = hw_irq_drop;
    m->hw.disk_status = hw_disk_status; m->hw.buf_put = hw_buf_put; m->hw.buf_get = hw_buf_get;
    m->hw.buf_start = hw_buf_start; m->hw.a20 = hw_a20; m->hw.cpu_reset = hw_cpu_reset;
    m->hw.net_tab = hw_net_tab; m->hw.net_put = hw_net_put; m->hw.net_get = hw_net_get; m->hw.net_start = hw_net_start;
    m->ctrl = 0x04;                                 // процессор стоит, видео включено
    wr(m, L_CTRL, m->ctrl);
    // Таблица портов: та же, что зашита в ПЛИС, — пишем заново, чтобы состояние не зависело от прошлого запуска.
    for (uint32_t p = 0; p < 1024; p += 64)
        if (m->io.write(m->io.ctx, (W_TABLE + p) * 4, pc_iotab_default + p, 64) != 0) m->error = 1;
    // кольцо событий: начать с текущего места
    m->ring_rp = (rd_stable(m, L_STATUS) >> 16) & 0x1FF;
    wr(m, L_RING_RP, m->ring_rp);
    m->bridge_seq = rd(m, L_BR_CMD) & 0xFFFF;
    pc_ide_init(&m->ide, &m->hw);
    pc_kbc_init(&m->kbc, &m->hw);
    pc_kbc_reset(&m->kbc);
    pc_cmos_init(&m->cmos, now, now_ctx, ram_kb, 0);
    return m->error ? -1 : 0;
}

int pc_machine_ram_ready(pc_machine_t *m) { return (rd(m, L_STATUS) >> 30) & 1; }

void pc_machine_run(pc_machine_t *m, int run) {
    m->ctrl = (m->ctrl & ~1u) | (run ? 1u : 0);
    wr(m, L_CTRL, m->ctrl);
}

// ------------------------------------------------------------------ время и звук
uint64_t pc_machine_time(pc_machine_t *m) {
    const uint32_t t = rd_stable(m, L_TIME) & 0xFFFFFFu;
    m->now8 += (t - (uint32_t)m->now8) & 0xFFFFFFu;
    return m->now8;
}
// Память ПК для Sound Blaster.
static int sb_mem(void *c, uint32_t addr, uint8_t *data, uint32_t len) { return pc_machine_mem_read(c, addr, data, len); }
void pc_machine_sound(pc_machine_t *m, pc_sound_t *snd) {
    m->snd = snd;
    pc_sb_init(&m->sb, &m->hw, snd, sb_mem, m);
    pc_sb_reset(&m->sb);
    m->last_event = pc_machine_time(m);
}
void pc_machine_net(pc_machine_t *m, pc_net_t *net, const uint8_t mac[6], void (*tx)(void *, const uint8_t *, int), void *tx_ctx) {
    pc_net_init(net, &m->hw, mac, tx, tx_ctx);
    m->net = net;
}
static int timed(uint32_t port) {                   // порты, которым важно время записи
    return port == 0x42 || port == 0x43 || port == 0x61 || (port >= 0x220 && port <= 0x22C) || port == 0x388 || port == 0x389 ||
           pc_sb_owns((uint16_t)port);
}

// ------------------------------------------------------------------ обслуживание
static void event(pc_machine_t *m, uint32_t ev, uint64_t at) {
    const uint32_t kind = ev >> 30, port = (ev >> 20) & 0x3FF;
    const uint8_t data = (uint8_t)ev;
    m->events++;
    if (kind == 2) {                                // блок буфера закончен: чей — видно по порту данных
        if (port == 0x1F0) pc_ide_block_done(&m->ide, data & 1);
        else if (m->net) pc_net_block_done(m->net, data & 1);
        return;
    }
    if (kind != 0) return;                          // «порт прочитан» — пока никому не нужно
    if (port == 0x80) { m->post = data; if (m->on_post) m->on_post(m->post_ctx, data); }
    else if (port == 0x70) pc_cmos_index(&m->cmos, data);
    else if (port == 0x71) pc_cmos_write(&m->cmos, data);
    else if ((port >= 0x1F1 && port <= 0x1F7) || port == 0x3F6) pc_ide_write(&m->ide, (uint16_t)port, data);
    else if (m->net && pc_net_owns((uint16_t)port)) pc_net_write(m->net, (uint16_t)port, data);
    else if (m->snd && pc_sb_owns((uint16_t)port)) pc_sb_write(&m->sb, at, (uint16_t)port, data);
    else if (m->snd) pc_snd_event(m->snd, at, (uint16_t)port, data);        // чужие порты модуль пропустит
}

/* Сколько раз подряд один вызов забирает кольцо. Пока слой разбирает события, ПК кладёт новые, и раньше вызов ждал
 * пустого кольца. Но если программа читает порт с событием без остановки (установщик Windows 95 читает 22Eh тысячу раз
 * подряд), кольцо не пустеет никогда: вызов не возвращался, рабочая задача не видела ни F12, ни сброса ZX Evolution
 * (23.12.2026). Теперь остаток заберёт следующий вызов. Ожидающему ПК это не мешает: пока он ждёт, кольцо не растёт. */
#define POLL_ROUNDS 4

int pc_machine_poll(pc_machine_t *m) {
    static uint32_t words[512];
    static uint64_t at[512];
    int done = 0;
    uint32_t st = rd_stable(m, L_STATUS);
    uint32_t wp = (st >> 16) & 0x1FF;
    for (int round = 0; m->ring_rp != wp; round++) {
        if (round == POLL_ROUNDS) return done;      // ответ ждущему порту — только при пустом кольце, см. ниже
        // забрать всё, что накопилось (кусками: до конца окна или до указателя записи), и сразу освободить место
        uint32_t total = 0;
        int sound = 0;
        while (m->ring_rp != wp) {
            uint32_t n = wp > m->ring_rp ? wp - m->ring_rp : 512 - m->ring_rp;
            if (n > 64) n = 64;
            if (m->io.read(m->io.ctx, (W_RING + m->ring_rp) * 4, words + total, n) != 0) { m->error = 1; return done; }
            m->ring_rp = (m->ring_rp + n) & 0x1FF;
            total += n;
        }
        wr(m, L_RING_RP, m->ring_rp);
        for (uint32_t i = 0; i < total && !sound; i++) sound = m->snd && (words[i] >> 30) == 0 && timed((words[i] >> 20) & 0x3FF);
        // Метка события — младшие 12 бит времени, круг 32 мс. Полное время — от конца к началу: последнее событие
        // было не больше круга назад, каждое предыдущее — не больше круга до следующего.
        if (sound) {
            uint64_t t = pc_machine_time(m);
            for (uint32_t i = total; i-- > 0; ) {
                t -= ((uint32_t)t - (words[i] >> 8)) & 0xFFF;
                at[i] = t < m->last_event ? m->last_event : t;
            }
            m->last_event = at[total - 1];
        }
        for (uint32_t i = 0; i < total; i++) event(m, words[i], sound ? at[i] : m->now8);
        done += (int)total;
        st = rd_stable(m, L_STATUS);
        wp = (st >> 16) & 0x1FF;
    }
    if (st >> 31) {                                 // процессор ПК ждёт ответа порта
        const uint32_t w = rd(m, L_WAIT);
        const uint32_t port = (w >> 16) & 0x3FF;
        const int write = (w >> 30) & 1;
        uint8_t resp = 0xFF;
        if (!(w >> 31)) return done;
        if (!write && port == 0x71) resp = pc_cmos_read(&m->cmos);
        else if (!write && port == 0x60) resp = pc_kbc_read(&m->kbc);
        else if (write && (port == 0x60 || port == 0x64)) pc_kbc_write(&m->kbc, (uint16_t)port, (uint8_t)w);
        else if (write && port == 0x1F6) pc_ide_select(&m->ide, (uint8_t)w);
        else if (m->net && pc_net_owns((uint16_t)port)) {
            if (write) pc_net_write(m->net, (uint16_t)port, (uint8_t)w);
            else resp = pc_net_read(m->net, (uint16_t)port);
        }
        else if (m->snd && pc_sb_owns((uint16_t)port)) {
            if (write) pc_sb_write(&m->sb, pc_machine_time(m), (uint16_t)port, (uint8_t)w);
            else resp = pc_sb_read(&m->sb, (uint16_t)port);
        }
        else m->unknown_waits++;                    // устройства нет: чтение даёт FFh, запись пропадает
        wr(m, L_RESP, resp);
        m->waits++;
        done++;
    }
    return done;
}
