// Сетевая карта NE2000 для ПК 386. Как она устроена и почему выбрана — в pc_net.h.
#include "pc_net.h"
#include "pc_iotab.h"
#include <string.h>

// Регистр команд CR (порт база + 0)
#define CR_STP 0x01                     // стоп: карта не принимает
#define CR_TXP 0x04                     // отправить кадр
#define CR_RD  0x38                     // обмен через порт данных: 08 — чтение, 10 — запись, 18 — «прочитать кадр», 20 — бросить
// Регистр прерываний ISR: что случилось. Программа гасит бит, записав в него единицу.
#define ISR_PRX 0x01                    // кадр принят
#define ISR_PTX 0x02                    // кадр отправлен
#define ISR_OVW 0x10                    // в кольце нет места
#define ISR_RDC 0x40                    // обмен через порт данных закончен
#define ISR_RST 0x80                    // карта стоит (не вызывает прерывания)
#define DCR_WTS 0x01                    // порт данных читают словами (0 — байтами)
#define BUF_WORDS 1024                  // буфер в ПЛИС

// Ответы регистров — в таблицу портов. Шлём только то, что изменилось: подряд идущие слова — одним обменом.
// Режим записи тоже зависит от страницы. На странице 1 лежат адрес карты и маска: драйвер пишет байт и тут же
// читает его назад, проверяя карту, — поэтому записанное сразу становится ответом (W_RING_ECHO). На странице 0
// под одним номером два разных регистра — на запись и на чтение, там ответ меняет только ESP; исключение — BNRY.
static void show(pc_net_t *n) {
    const int page = n->cr >> 6;
    uint32_t now[16];
    now[0] = PC_IO_WORD(n->cr, PC_IO_R_TAB, PC_IO_W_WAIT, 0);
    for (int r = 1; r < 16; r++) {
        const int mode = page == 1 || (page == 0 && r == 3) ? PC_IO_W_RING_ECHO : page == 0 && r == 7 ? PC_IO_W_WAIT : PC_IO_W_RING;
        now[r] = PC_IO_WORD(pc_net_reg(n, (uint16_t)(PC_NET_BASE + r)), PC_IO_R_TAB, mode, 0);
    }
    int first = 0, last = 15;
    while (first < 16 && now[first] == n->shown[first]) first++;
    if (first == 16) return;
    while (now[last] == n->shown[last]) last--;
    memcpy(n->shown + first, now + first, (size_t)(last - first + 1) * sizeof now[0]);
    n->hw->net_tab(n->hw->ctx, (uint16_t)(PC_NET_BASE + first), now + first, last - first + 1);
}

// Линия прерывания поднята, пока есть незагашенное и разрешённое событие. Контроллер прерываний ПК замечает подъём
// линии, поэтому импульс нужен один — на переходе. Погасла линия — снимаем и ещё не обслуженный запрос.
static void irq_update(pc_net_t *n) {
    const int line = (n->isr & n->imr & 0x7F) != 0;
    show(n);                            // сначала ответы, потом прерывание: обработчик читает ISR первым делом
    if (line && !n->line) n->hw->irq(n->hw->ctx, PC_NET_IRQ);
    if (!line && n->line) n->hw->irq_drop(n->hw->ctx, PC_NET_IRQ);
    n->line = line;
}

// ------------------------------------------------------------------ память карты
// ПЗУ с адресом: 32 байта, каждый повторён дважды — так его видит карта на 16-битной шине. Два байта 57h в конце —
// метка «карта 16-битная», по ней NE2000 отличают от 8-битной NE1000.
static uint8_t prom(const pc_net_t *n, uint32_t a) {
    const uint32_t i = a >> 1;
    return i < 6 ? n->mac[i] : i >= 14 ? 0x57 : 0x00;
}
static uint8_t mem_get(const pc_net_t *n, uint32_t a) {
    a &= 0xFFFF;
    if (a < 0x20) return prom(n, a);
    return a >= 0x4000 && a < 0x8000 ? n->mem[a - 0x4000] : 0xFF;
}
static void mem_put(pc_net_t *n, uint32_t a, uint8_t v) {
    a &= 0xFFFF;
    if (a >= 0x4000 && a < 0x8000) n->mem[a - 0x4000] = v;
}
// Кольцо приёма замкнуто: после последней страницы идёт первая. Чтение через порт данных это учитывает.
static uint16_t dma_next(const pc_net_t *n, uint16_t a) {
    a++;
    return n->pstop && a == (uint16_t)(n->pstop << 8) ? (uint16_t)(n->pstart << 8) : a;
}

// ------------------------------------------------------------------ порт данных
static void dma_finish(pc_net_t *n) {
    n->dma = 0; n->block = 0; n->rbcr = 0;
    n->isr |= ISR_RDC;
    irq_update(n);
}
static uint8_t dma_get(pc_net_t *n) {
    const uint8_t v = mem_get(n, n->rsar);
    n->rsar = dma_next(n, n->rsar);
    if (n->rbcr) n->rbcr--;
    return v;
}
static void dma_put(pc_net_t *n, uint8_t v) {
    mem_put(n, n->rsar, v);
    n->rsar = dma_next(n, n->rsar);
    if (n->rbcr) n->rbcr--;
}
// Сколько слов буфера занимает остаток обмена. В режиме байтов каждый байт лежит в своём слове: процессор за одно
// обращение забирает слово буфера целиком, даже если просил байт.
static int block_words(const pc_net_t *n) {
    const int w = n->dcr & DCR_WTS ? (n->rbcr + 1) / 2 : n->rbcr;
    return w < BUF_WORDS ? w : BUF_WORDS;
}
static void dma_stop(pc_net_t *n) {
    if (n->block) n->hw->net_start(n->hw->ctx, 0);
    n->dma = 0; n->block = 0;
}
// Подать в буфер очередную часть обмена (kind: 1 — карту читают, 2 — в карту пишут).
static void dma_part(pc_net_t *n, int kind) {
    n->dma = kind;
    n->block = block_words(n);
    if (kind == 1) {
        static uint16_t words[BUF_WORDS];
        for (int i = 0; i < n->block; i++) {
            words[i] = dma_get(n);
            if (n->dcr & DCR_WTS) words[i] |= (uint16_t)(dma_get(n) << 8);
        }
        n->hw->net_put(n->hw->ctx, words, n->block);
    }
    n->hw->net_start(n->hw->ctx, n->block);
}
static void dma_start(pc_net_t *n, int kind) {
    dma_stop(n);
    if (n->rbcr == 0) { n->isr |= ISR_RDC; irq_update(n); return; }
    dma_part(n, kind);
}
void pc_net_block_done(pc_net_t *n, int written) {
    if (!n->block) return;
    if (n->dma == 2 && written) {
        static uint16_t words[BUF_WORDS];
        const int count = n->block;
        n->hw->net_get(n->hw->ctx, words, count);
        for (int i = 0; i < count; i++) {
            dma_put(n, (uint8_t)words[i]);
            if ((n->dcr & DCR_WTS) && n->rbcr) dma_put(n, (uint8_t)(words[i] >> 8));
        }
    }
    n->block = 0;
    if (n->rbcr) dma_part(n, n->dma);           // обмен длиннее буфера: следующая часть
    else dma_finish(n);
}

// ------------------------------------------------------------------ отправка и приём кадров
static void transmit(pc_net_t *n) {
    const int len = n->tbcr;
    const uint32_t a = (uint32_t)n->tpsr << 8;
    if (len > 0 && a >= 0x4000 && a + (uint32_t)len <= 0x8000 && len <= PC_NET_FRAME + 4) {
        if ((n->tcr & 0x06) == 0) {             // режим «сам себе» (проверка карты): в сеть кадр не идёт
            n->sent++;
            if (n->tx) n->tx(n->tx_ctx, n->mem + (a - 0x4000), len);
        }
    }
    n->cr &= (uint8_t)~CR_TXP;
    n->tsr = 0x01;                              // отправлено без ошибок
    n->isr |= ISR_PTX;
    irq_update(n);
}

static int ring_ok(const pc_net_t *n) {
    return n->pstart >= 0x40 && n->pstop <= 0x80 && n->pstart < n->pstop && n->curr >= n->pstart && n->curr < n->pstop;
}
static int free_pages(const pc_net_t *n) {
    const int size = n->pstop - n->pstart;
    const int f = n->bnry - n->curr;
    return f > 0 ? f : f + size;                // BNRY = CURR — кольцо пустое (так его оставляют драйверы)
}
int pc_net_room(const pc_net_t *n, int len) {
    if ((n->cr & CR_STP) || !ring_ok(n)) return 0;
    if (len < 60) len = 60;
    return (len + 4 + 4 + 255) / 256 < free_pages(n);
}

// Групповой адрес: карта считает контрольную сумму CRC-32 от адреса, старшие 6 бит — номер бита в маске MAR.
static int multicast_ok(const pc_net_t *n, const uint8_t *a) {
    uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < 6; i++)
        for (int b = 0; b < 8; b++) {
            const uint32_t x = (crc >> 31) ^ ((a[i] >> b) & 1u);
            crc = (crc << 1) ^ (x ? 0x04C11DB7u : 0);
        }
    const uint32_t bit = crc >> 26;
    return (n->mar[bit >> 3] >> (bit & 7)) & 1;
}

int pc_net_rx(pc_net_t *n, const uint8_t *frame, int len) {
    static const uint8_t all[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if ((n->cr & CR_STP) || !ring_ok(n) || (n->tcr & 0x06) || len < 14 || len > PC_NET_FRAME) { n->dropped++; return 0; }
    // чей кадр: наш, для всех или групповой
    uint8_t status = 0x01;
    if (memcmp(frame, all, 6) == 0) { if (!(n->rcr & 0x14)) return 0; status |= 0x20; }
    else if (frame[0] & 1) { if (!(n->rcr & 0x10) && !((n->rcr & 0x08) && multicast_ok(n, frame))) return 0; status |= 0x20; }
    else if (memcmp(frame, n->par, 6) != 0 && !(n->rcr & 0x10)) return 0;
    if (n->rcr & 0x20) return 0;                // «монитор»: только считать кадры
    if (!pc_net_room(n, len)) {
        if (n->missed < 0xFF) n->missed++;
        n->dropped++;
        n->isr |= ISR_OVW;
        irq_update(n);
        return 0;
    }
    const int body = len < 60 ? 60 : len;       // короче 60 байт кадров в Ethernet не бывает: дополняем нулями
    const int total = body + 4;                 // длина в заголовке — вместе с контрольной суммой
    int next = n->curr + (total + 4 + 255) / 256;
    if (next >= n->pstop) next -= n->pstop - n->pstart;
    const uint8_t head[4] = {status, (uint8_t)next, (uint8_t)(total & 0xFF), (uint8_t)(total >> 8)};
    uint32_t a = (uint32_t)n->curr << 8;
    for (int i = 0; i < 4 + total; i++) {
        const int k = i - 4;
        mem_put(n, a, i < 4 ? head[i] : k < len ? frame[k] : 0);
        if (++a == (uint32_t)n->pstop << 8) a = (uint32_t)n->pstart << 8;
    }
    n->curr = (uint8_t)next;
    n->rsr = status;
    n->received++;
    n->isr |= ISR_PRX;
    irq_update(n);
    return 1;
}

// ------------------------------------------------------------------ регистры
void pc_net_reset(pc_net_t *n) {
    dma_stop(n);
    n->cr = 0x21; n->isr = ISR_RST; n->imr = 0; n->dcr = 0; n->rcr = 0; n->tcr = 0; n->tsr = 0; n->rsr = 0;
    n->tbcr = n->rsar = n->rbcr = 0; n->missed = 0;
    irq_update(n);
}
void pc_net_init(pc_net_t *n, const pc_hw_t *hw, const uint8_t mac[6], void (*tx)(void *, const uint8_t *, int), void *tx_ctx) {
    memset(n, 0, sizeof *n);
    n->hw = hw; n->tx = tx; n->tx_ctx = tx_ctx;
    memcpy(n->mac, mac, 6);
    memcpy(n->par, mac, 6);
    // Порты карты: регистры впишет pc_net_reset, здесь — порт данных (буфер ПЛИС) и порты сброса.
    static const uint32_t none = PC_IO_WORD(0xFF, PC_IO_R_NONE, PC_IO_W_NONE, 0);
    uint32_t ports[16];
    for (int i = 0; i < 16; i++) ports[i] = i == 0 ? PC_IO_WORD(0xFF, PC_IO_R_BUF, PC_IO_W_BUF, 0) : i < 8 ? none : PC_IO_WORD(0xFF, PC_IO_R_WAIT, PC_IO_W_NONE, 0);
    hw->net_tab(hw->ctx, PC_NET_BASE + 0x10, ports, 16);
    pc_net_reset(n);
}

uint8_t pc_net_read(pc_net_t *n, uint16_t port) {
    // Порты сброса 318h…31Fh: сбрасывает чтение. Порт данных спрашивает нас только на стыке частей, и ответ там
    // не байт, а сам факт: следующая часть уже в буфере (её подал pc_net_block_done), обращение повторится.
    if (port - PC_NET_BASE >= 0x18) pc_net_reset(n);
    return 0xFF;
}
uint8_t pc_net_reg(const pc_net_t *n, uint16_t port) {
    const int r = port - PC_NET_BASE;
    if (r == 0) return n->cr;
    switch (n->cr >> 6) {
    case 0:
        switch (r) {
        case 0x01: return (uint8_t)n->rsar;
        case 0x02: return (uint8_t)(n->rsar >> 8);
        case 0x03: return n->bnry;
        case 0x04: return n->tsr;
        case 0x07: return n->isr;
        case 0x08: return (uint8_t)n->rsar;
        case 0x09: return (uint8_t)(n->rsar >> 8);
        case 0x0C: return n->rsr;
        case 0x0F: return n->missed;                        // настоящая карта гасит счётчик чтением; наш растёт до сброса
        case 0x05: case 0x06: case 0x0D: case 0x0E: return 0;
        default: return 0xFF;
        }
    case 1:
        if (r <= 6) return n->par[r - 1];
        return r == 7 ? n->curr : n->mar[r - 8];
    case 2:
        switch (r) {
        case 0x01: return n->pstart;
        case 0x02: return n->pstop;
        case 0x04: return n->tpsr;
        case 0x0C: return n->rcr | 0xC0;
        case 0x0D: return n->tcr | 0xE0;
        case 0x0E: return n->dcr | 0x80;
        case 0x0F: return n->imr | 0x80;
        default: return 0xFF;
        }
    default: return 0xFF;
    }
}

static void command(pc_net_t *n, uint8_t v) {
    n->cr = v;
    if (v & CR_STP) n->isr |= ISR_RST; else n->isr &= (uint8_t)~ISR_RST;
    switch (v & CR_RD) {
    case 0x08: dma_start(n, 1); break;
    case 0x10: dma_start(n, 2); break;
    case 0x18:                                                  // «прочитать кадр»: адрес и длину карта берёт из кольца сама
        n->rsar = (uint16_t)(n->bnry << 8);
        n->rbcr = (uint16_t)(mem_get(n, n->rsar + 2u) | mem_get(n, n->rsar + 3u) << 8);
        dma_start(n, 1);
        break;
    case 0x20: case 0x28: case 0x30: case 0x38: dma_stop(n); break;
    default: break;                                             // 00 — обмен через порт данных не трогать
    }
    if ((v & CR_TXP) && !(v & CR_STP)) transmit(n);
    irq_update(n);
}

void pc_net_write(pc_net_t *n, uint16_t port, uint8_t v) {
    const int r = port - PC_NET_BASE;
    if (r >= 0x10) return;                      // порт данных пишет в буфер ПЛИС сам; запись в порты сброса не действует
    if (r == 0) { command(n, v); return; }
    if (n->cr >> 6 == 1) {
        if (r <= 6) n->par[r - 1] = v;
        else if (r == 7) n->curr = v;
        else n->mar[r - 8] = v;
        n->shown[r] = (n->shown[r] & ~0xFFu) | v;       // этот байт в таблицу положила сама ПЛИС
        return;
    }
    if (n->cr >> 6 != 0) return;
    switch (r) {
    case 0x01: n->pstart = v; break;
    case 0x02: n->pstop = v; break;
    case 0x03: n->bnry = v; n->shown[3] = (n->shown[3] & ~0xFFu) | v; break;      // и этот
    case 0x04: n->tpsr = v; break;
    case 0x05: n->tbcr = (uint16_t)((n->tbcr & 0xFF00) | v); break;
    case 0x06: n->tbcr = (uint16_t)((n->tbcr & 0x00FF) | v << 8); break;
    case 0x07: n->isr &= (uint8_t)~(v & 0x7F); irq_update(n); break;
    case 0x08: n->rsar = (uint16_t)((n->rsar & 0xFF00) | v); break;             // чтение отвечает прежним, пока
    case 0x09: n->rsar = (uint16_t)((n->rsar & 0x00FF) | v << 8); break;         // команда не обновит таблицу
    case 0x0A: n->rbcr = (uint16_t)((n->rbcr & 0xFF00) | v); break;
    case 0x0B: n->rbcr = (uint16_t)((n->rbcr & 0x00FF) | v << 8); break;
    case 0x0C: n->rcr = v & 0x3F; break;
    case 0x0D: n->tcr = v & 0x1F; break;
    case 0x0E: n->dcr = v & 0x7F; break;
    case 0x0F: n->imr = v & 0x7F; irq_update(n); break;
    default: break;
    }
}
