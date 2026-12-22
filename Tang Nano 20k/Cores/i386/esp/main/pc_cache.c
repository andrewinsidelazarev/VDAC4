// Кэш образа диска. Описание — в pc_cache.h.
#include "pc_cache.h"
#include <string.h>

void pc_cache_init(pc_cache_t *c, const pc_blk_t *raw, uint8_t *mem, uint32_t bytes) {
    memset(c, 0, sizeof *c);
    c->raw = *raw;
    uint32_t lines = bytes / (PC_CACHE_LINE * 512);
    if (lines > PC_CACHE_LINES) lines = PC_CACHE_LINES;
    c->sets = lines / PC_CACHE_WAYS;
    c->mem = c->sets ? mem : NULL;
}

static uint8_t *place(pc_cache_t *c, uint32_t i, uint32_t sector) { return c->mem + (i * PC_CACHE_LINE + sector % PC_CACHE_LINE) * 512; }
// Строка кэша с этим сектором или −1. make — занять под неё самую давнюю.
static int line_of(pc_cache_t *c, uint32_t lba, int make) {
    const uint32_t tag = lba / PC_CACHE_LINE, first = tag % c->sets * PC_CACHE_WAYS;
    uint32_t old = first;
    for (uint32_t i = first; i < first + PC_CACHE_WAYS; i++) {
        if (c->valid[i] && c->tag[i] == tag) { c->used[i] = ++c->tick; return (int)i; }
        if (!c->valid[i]) { if (c->valid[old]) old = i; }
        else if (c->valid[old] && (int32_t)(c->used[i] - c->used[old]) < 0) old = i;
    }
    if (!make) return -1;
    c->tag[old] = tag; c->valid[old] = 0; c->used[old] = ++c->tick;
    return (int)old;
}
static int present(pc_cache_t *c, uint32_t lba) {
    const int i = line_of(c, lba, 0);
    return i >= 0 && (c->valid[i] >> (lba % PC_CACHE_LINE) & 1);
}
// Прочитать с карты n секторов с номера at; все они — из одной строки.
static int fill(pc_cache_t *c, uint32_t at, uint32_t n) {
    const int i = line_of(c, at, 1);
    if (c->raw.read(c->raw.ctx, at, n, place(c, (uint32_t)i, at)) != 0) {
        c->valid[i] &= (uint16_t)~(((1u << n) - 1) << (at % PC_CACHE_LINE));     // содержимое куска неизвестно
        return -1;
    }
    c->valid[i] |= (uint16_t)(((1u << n) - 1) << (at % PC_CACHE_LINE));
    return 0;
}

int pc_cache_read(void *ctx, uint32_t lba, uint32_t count, uint8_t *data) {
    pc_cache_t *c = ctx;
    if (lba >= c->raw.sectors || count > c->raw.sectors - lba) return -1;
    if (!c->mem) return c->raw.read(c->raw.ctx, lba, count, data);
    // читают подряд? тогда есть смысл читать впрок
    if (lba == c->next) c->streak++;
    else { c->streak = 0; c->ahead = lba + count; }
    c->next = lba + count;
    if ((int32_t)(c->ahead - c->next) < 0) c->ahead = c->next;
    for (uint32_t k = 0; k < count; k++, data += 512) {
        if (present(c, lba + k)) c->hits++;
        else {                                                  // нет: взять разом все недостающие подряд в этой строке
            uint32_t n = 1;
            while (k + n < count && (lba + k + n) % PC_CACHE_LINE && !present(c, lba + k + n)) n++;
            if (fill(c, lba + k, n) != 0) return -1;
            c->misses += n; c->hits -= n - 1;                   // остальные из этих n сейчас пройдут как «есть»
        }
        memcpy(data, place(c, (uint32_t)line_of(c, lba + k, 0), lba + k), 512);
    }
    return 0;
}

int pc_cache_write(void *ctx, uint32_t lba, uint32_t count, const uint8_t *data) {
    pc_cache_t *c = ctx;
    if (!c->raw.write || lba >= c->raw.sectors || count > c->raw.sectors - lba) return -1;
    const int bad = c->raw.write(c->raw.ctx, lba, count, data) != 0;
    if (c->mem) for (uint32_t k = 0; k < count; k++) {
        const int i = line_of(c, lba + k, 0);
        if (i < 0) continue;                                    // чего в кэше не было, того и не заводим
        const uint16_t bit = (uint16_t)(1u << ((lba + k) % PC_CACHE_LINE));
        if (bad) c->valid[i] &= (uint16_t)~bit;                 // запись не удалась: что на карте — неизвестно
        else { memcpy(place(c, (uint32_t)i, lba + k), data + k * 512, 512); c->valid[i] |= bit; }
    }
    return bad ? -1 : 0;
}

int pc_cache_idle(pc_cache_t *c) {
    if (!c->mem || c->streak < 2) return 0;                     // два чтения подряд — ещё случайность
    while (c->ahead < c->raw.sectors && c->ahead - c->next < PC_CACHE_AHEAD) {
        const uint32_t at = c->ahead++;
        if (present(c, at)) continue;
        if (fill(c, at, 1) != 0) { c->streak = 0; return 1; }
        c->prefetched++;
        return 1;
    }
    return 0;
}
