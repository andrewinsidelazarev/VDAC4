// Sound Blaster и DMA. Описание — в pc_sb.h.
#include "pc_sb.h"
#include <string.h>

#define SB_IRQ 5
#define SB_DMA 1
#define MS(n) (((uint64_t)PC_SND_RATE << 16) * (n) / 1000)      // столько миллисекунд в единицах next
#define SB_SEAM  MS(25)                 // блок начат не позже этого после конца прошлого — играем их без паузы
#define SB_LATE  MS(60)                 // опоздали больше — не догоняем: пусть лучше одна заминка
#define SB_CATCH MS(10)                 // догоняем не быстрее чем вдвое; дольше этого между вызовами не считаем

// ------------------------------------------------------------------ контроллер DMA 8237
static void dma_reset(pc_dma_t *d) { memset(d, 0, sizeof *d); d->mask = 15; }
static void dma_write(pc_dma_t *d, uint16_t port, uint8_t v) {
    if (port < 8) {                                             // адрес и счётчик канала — по байту, младший первым
        const int c = port >> 1;
        uint16_t *base = (port & 1) ? &d->base_count[c] : &d->base_addr[c], *cur = (port & 1) ? &d->count[c] : &d->addr[c];
        *base = d->flip ? (uint16_t)((*base & 0x00FF) | v << 8) : (uint16_t)((*base & 0xFF00) | v);
        *cur = *base;
        d->flip ^= 1;
        return;
    }
    switch (port) {
    case 0x0A: d->mask = (uint8_t)((v & 4) ? d->mask | 1u << (v & 3) : d->mask & ~(1u << (v & 3))); break;
    case 0x0B: d->mode[v & 3] = v; break;
    case 0x0C: d->flip = 0; break;
    case 0x0D: { const uint8_t m = 15; d->flip = 0; d->status = 0; d->mask = m; break; }
    case 0x0E: d->mask = 0; break;
    case 0x0F: d->mask = v & 15; break;
    case 0x87: d->page[0] = v; break;
    case 0x83: d->page[1] = v; break;
    case 0x81: d->page[2] = v; break;
    case 0x82: d->page[3] = v; break;
    default: break;                                             // 08h, 09h — управление и запрос программой: не нужны
    }
}
static uint8_t dma_read(pc_dma_t *d, uint16_t port) {
    if (port < 8) {
        const uint16_t v = (port & 1) ? d->count[port >> 1] : d->addr[port >> 1];
        const uint8_t r = d->flip ? (uint8_t)(v >> 8) : (uint8_t)v;
        d->flip ^= 1;
        return r;
    }
    if (port == 0x08) { const uint8_t r = d->status; d->status = 0; return r; }
    if (port == 0x0F) return d->mask;
    return 0;
}
// Передано n байтов канала c (n не больше count + 1): сдвинуть адрес, в конце — флаг и повтор сначала.
static void dma_advance(pc_dma_t *d, int c, uint32_t n) {
    d->addr[c] = (uint16_t)(d->addr[c] + n);
    if (n <= d->count[c]) { d->count[c] = (uint16_t)(d->count[c] - n); return; }
    d->status |= (uint8_t)(1u << c);
    if (d->mode[c] & 0x10) { d->addr[c] = d->base_addr[c]; d->count[c] = d->base_count[c]; }    // автоповтор
    else { d->count[c] = 0xFFFF; d->mask |= (uint8_t)(1u << c); }
}

// ------------------------------------------------------------------ карта
static void show(pc_sb_t *b) { b->hw.tab_set(b->hw.ctx, 0x22E, b->q_r != b->q_w ? 0xFF : 0x7F); }   // бит 7 — есть ответ
static void answer(pc_sb_t *b, uint8_t v) {
    b->q[b->q_w] = v;
    b->q_w = (uint8_t)((b->q_w + 1) & 15);
    show(b);
}
static void raise_irq(pc_sb_t *b) { b->irqs++; b->hw.irq(b->hw.ctx, SB_IRQ); }
static void start(pc_sb_t *b, uint64_t t8, uint32_t len, int automatic, int silence) {
    b->playing = 1; b->paused = 0; b->automatic = (uint8_t)automatic; b->silence = (uint8_t)silence;
    b->left = len;
    // Программа, играющая одиночными блоками, начинает следующий по прерыванию о конце прошлого. У настоящей карты
    // между ними десятки микросекунд, а у нас — опрос ESP и ответ программы, до пары миллисекунд. Чтобы на каждом
    // стыке не было паузы (щелчок), новый блок продолжает время прошлого. Опоздание не копится: блок длится сколько
    // положено, а звук считается на 30 мс позже времени машины — сдвиг назад внутри этого запаса.
    const uint64_t now = pc_snd_sample(t8) << 16;
    if (now < b->next || now - b->next > SB_SEAM) b->next = now;
}
// Сколько байтов ждёт команда после себя.
static int args_of(uint8_t c) {
    switch (c) {
    case 0x10: case 0x40: case 0xE0: case 0xE2: case 0xE4: case 0x38: return 1;
    case 0x14: case 0x16: case 0x17: case 0x24: case 0x48: case 0x74: case 0x75: case 0x76: case 0x77: case 0x80: return 2;
    default: return 0;
    }
}
static void command(pc_sb_t *b, uint64_t t8) {
    const uint32_t len = (uint32_t)(b->arg[0] | b->arg[1] << 8) + 1;
    switch (b->cmd) {
    case 0x10: pc_snd_dac(b->snd, pc_snd_sample(t8), b->arg[0] - 128); break;     // отсчёт прямо из программы
    case 0x14: start(b, t8, len, 0, 0); break;                  // один блок
    case 0x91: start(b, t8, b->block, 0, 0); break;             // один блок, высокая частота
    case 0x1C: case 0x90: start(b, t8, b->block, 1, 0); break;  // блок за блоком
    case 0x80: start(b, t8, len, 0, 1); break;                  // тишина, в конце прерывание
    case 0x16: case 0x17: case 0x74: case 0x75: case 0x76: case 0x77:
        start(b, t8, len, 0, 1); break;                         // сжатый звук не умеем: тишина той же длины
    case 0x40: b->tc = b->arg[0]; break;
    case 0x48: b->block = len; break;
    case 0xD0: b->paused = 1; break;
    case 0xD4: if (b->paused) { b->paused = 0; b->next = pc_snd_sample(t8) << 16; } break;
    case 0xD1: b->speaker = 1; break;
    case 0xD3: b->speaker = 0; break;
    case 0xD8: answer(b, b->speaker ? 0xFF : 0x00); break;
    case 0xDA: b->automatic = 0; break;                         // доиграть блок и остановиться
    case 0xE0: answer(b, (uint8_t)~b->arg[0]); break;           // проверка связи
    case 0xE1: answer(b, 2); answer(b, 1); break;               // версия 2.01
    case 0xE4: b->test = b->arg[0]; break;
    case 0xE8: answer(b, b->test); break;
    case 0xF2: raise_irq(b); break;                             // «дай прерывание»: так программы ищут его номер
    default: break;
    }
}

void pc_sb_init(pc_sb_t *b, const pc_hw_t *hw, pc_sound_t *snd,
                int (*mem_read)(void *, uint32_t, uint8_t *, uint32_t), void *mem_ctx) {
    memset(b, 0, sizeof *b);
    b->hw = *hw; b->snd = snd; b->mem_read = mem_read; b->mem_ctx = mem_ctx;
}
void pc_sb_reset(pc_sb_t *b) {
    dma_reset(&b->dma);
    b->reset = b->need = b->got = b->q_w = b->q_r = 0;
    b->playing = b->automatic = b->paused = b->speaker = 0;
    b->tc = 165; b->block = 2048;                               // 11 кГц
    show(b);
}
int pc_sb_owns(uint16_t p) {
    return p <= 0x0F || (p >= 0x81 && p <= 0x83) || p == 0x87 || p == 0x226 || p == 0x22A || p == 0x22C;
}
void pc_sb_write(pc_sb_t *b, uint64_t t8, uint16_t port, uint8_t v) {
    if (port < 0x200) { dma_write(&b->dma, port, v); return; }
    if (port == 0x226) {                                        // сброс карты: записать 1, потом 0 — ответ AAh
        if (b->reset && !(v & 1)) {
            b->playing = b->automatic = b->paused = b->need = b->got = 0;
            b->q_w = b->q_r = 0;
            pc_snd_dac(b->snd, pc_snd_sample(t8), 0);
            answer(b, 0xAA);
        }
        b->reset = v & 1;
        return;
    }
    if (port != 0x22C) return;
    if (b->got < b->need) { b->arg[b->got++] = v; if (b->got == b->need) { b->need = b->got = 0; command(b, t8); } return; }
    b->cmd = v;
    b->arg[0] = b->arg[1] = 0;
    b->need = (uint8_t)args_of(v); b->got = 0;
    if (!b->need) command(b, t8);
}
uint8_t pc_sb_read(pc_sb_t *b, uint16_t port) {
    if (port <= 0x0F) return dma_read(&b->dma, port);
    if (port != 0x22A) return 0xFF;
    const uint8_t v = b->q[(b->q_r != b->q_w) ? b->q_r : (b->q_r + 15) & 15];    // пусто — повторить последний ответ
    if (b->q_r != b->q_w) b->q_r = (uint8_t)((b->q_r + 1) & 15);
    show(b);
    return v;
}

int pc_sb_run(pc_sb_t *b, uint64_t t8) {
    const uint64_t now = pc_snd_sample(t8) << 16;
    uint64_t passed = now - b->ran;                             // сколько прошло с прошлого вызова
    b->ran = now;
    if (!b->playing || b->paused) return b->playing;
    if (now < b->next) return 1;
    if (now - b->next > SB_LATE) b->next = now;
    if (passed > SB_CATCH) passed = SB_CATCH;
    const uint32_t step = (uint32_t)(((uint64_t)PC_SND_RATE << 16) * (256u - b->tc) / 1000000u);     // отсчётов на байт x 65536
    uint64_t want = (now - b->next) / step + 1;
    // За раз — не дальше конца блока: следующий программа положит только после прерывания. Если ESP была занята
    // (читала карту памяти) и отстала, догоняем не быстрее чем вдвое против обычного: программе тоже нужно время
    // приготовить следующие куски. Звуковая задача всё это время ждёт карту (pc_sb_ready), и дыры в звуке нет.
    if (want > b->left) want = b->left;
    if (want > passed * 2 / step + 1) want = passed * 2 / step + 1;
    pc_dma_t *d = &b->dma;
    uint8_t data[256];
    while (want) {
        uint32_t n = want > sizeof data ? sizeof data : (uint32_t)want;
        if (b->silence) memset(data, 128, n);
        else {
            if (d->mask & (1u << SB_DMA)) { b->next = now; return 1; }  // канал закрыт: карта ждёт, пока его откроют
            if (n > (uint32_t)d->count[SB_DMA] + 1) n = (uint32_t)d->count[SB_DMA] + 1;
            const uint32_t to_wrap = 0x10000u - d->addr[SB_DMA];        // DMA не выходит за свои 64 КБ
            if (n > to_wrap) n = to_wrap;
            const uint32_t at = (uint32_t)d->page[SB_DMA] << 16 | d->addr[SB_DMA];
            if (b->mem_read(b->mem_ctx, at, data, n) != 0) return 1;
            dma_advance(d, SB_DMA, n);
        }
        for (uint32_t i = 0; i < n; i++) { pc_snd_dac(b->snd, b->next >> 16, data[i] - 128); b->next += step; }
        b->bytes += n;
        b->left -= n;
        want -= n;
    }
    if (b->left == 0) {
        if (b->automatic) b->left = b->block;
        else b->playing = 0;
        raise_irq(b);
    }
    return b->playing;
}
uint64_t pc_sb_ready(const pc_sb_t *b, uint64_t t8) {
    const uint64_t now = pc_snd_sample(t8);
    return b->playing && !b->paused && (b->next >> 16) < now ? b->next >> 16 : now;
}
