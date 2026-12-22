// Проверка кэша диска на ПК (22.12.2026): сотни тысяч случайных чтений и записей сверяются с простой копией
// образа, отказы карты, последовательное чтение с работой впрок. Запуск — python tests/run_host.py cache
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_cache.h"

static int checks = 0, errors = 0;
#define CHECK(what, ok) do { checks++; if (!(ok)) { errors++; printf("ОШИБКА: %s\n", what); } } while (0)
#define N 40003u                                 // секторов в образе (нарочно не кратно строке)
static uint8_t *card, *want;
static uint32_t ops, fail_in;                    // обращений к карте; через сколько обращений отказать (0 — никогда)
static int trouble(void) { ops++; return fail_in && --fail_in == 0; }
static int r_read(void *c, uint32_t at, uint32_t n, uint8_t *b) { (void)c; if (trouble()) { memset(b, 0xEE, n * 512); return -1; } if (at + n > N) return -1; memcpy(b, card + at * 512, n * 512); return 0; }
static int r_write(void *c, uint32_t at, uint32_t n, const uint8_t *b) { (void)c; if (at + n > N || trouble()) return -1; memcpy(card + at * 512, b, n * 512); return 0; }
static uint32_t seed = 1;
static uint32_t rnd(uint32_t m) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % m; }

int main(void) {
    static pc_cache_t c;
    static uint8_t buf[64 * 512];
    card = malloc(N * 512); want = malloc(N * 512);
    uint8_t *mem = malloc(PC_CACHE_LINES * PC_CACHE_LINE * 512);
    for (uint32_t i = 0; i < N * 512; i++) card[i] = (uint8_t)(i * 31 + (i >> 9));
    memcpy(want, card, N * 512);
    const pc_blk_t raw = {NULL, N, r_read, r_write};
    // случайная работа: чтения, записи, чтение впрок; полный и урезанный кэш и работа без кэша
    static const uint32_t size[3] = {PC_CACHE_LINES * PC_CACHE_LINE * 512, 5 * PC_CACHE_LINE * 512, 0};
    for (int k = 0; k < 3; k++) {
        pc_cache_init(&c, &raw, size[k] ? mem : NULL, size[k]);
        int bad = 0;
        uint32_t at = 0;
        for (int i = 0; i < 150000; i++) {
            const uint32_t n = 1 + rnd(rnd(8) ? 4 : 40);
            if (rnd(3) == 0) at = rnd(rnd(2) ? N - 64 : 3000);      // прыжок; иначе — дальше подряд
            if (at + n > N) at = 0;
            if (rnd(5) == 0) {
                for (uint32_t b = 0; b < n * 512; b += 64) buf[b] = (uint8_t)rnd(256);
                if (pc_cache_write(&c, at, n, buf) != 0) bad++;
                memcpy(want + at * 512, buf, n * 512);
            } else if (pc_cache_read(&c, at, n, buf) != 0 || memcmp(buf, want + at * 512, n * 512) != 0) bad++;
            at += n;
            if (rnd(2)) pc_cache_idle(&c);
        }
        CHECK("случайная работа: данные верны", bad == 0);
        CHECK("карта совпадает с копией (запись сквозная)", memcmp(card, want, N * 512) == 0);
    }
    // отказы карты: ошибка доходит до ПК, а испорченный кусок потом читается заново
    pc_cache_init(&c, &raw, mem, size[0]);
    int bad = 0, seen = 0;
    for (int i = 0; i < 20000; i++) {
        if (!fail_in && rnd(20) == 0) fail_in = 1 + rnd(5);
        const uint32_t at = rnd(N - 8), n = 1 + rnd(8);
        if (pc_cache_read(&c, at, n, buf) != 0) seen++; else if (memcmp(buf, want + at * 512, n * 512) != 0) bad++;
        pc_cache_idle(&c);
    }
    fail_in = 0;
    CHECK("отказы карты: ПК о них узнаёт", seen > 100); CHECK("отказы карты: неверных данных нет", bad == 0);
    // чтение файла по одному сектору: почти всё готово заранее, лишнего с карты не читаем
    pc_cache_init(&c, &raw, mem, size[0]);
    ops = 0;
    for (uint32_t i = 0; i < 4000; i++) { pc_cache_read(&c, 1000 + i, 1, buf); pc_cache_idle(&c); }
    printf("подряд 4000 секторов: обращений к карте %u, из кэша %u, ждали карту %u, впрок %u\n", ops, c.hits, c.misses, c.prefetched);
    CHECK("подряд: лишнего не читаем", ops <= 4000 + PC_CACHE_AHEAD); CHECK("подряд: карту почти не ждём", c.misses <= 4);
    CHECK("счёт секторов сходится", c.hits + c.misses == 4000);
    ops = 0; for (uint32_t i = 0; i < 2000; i++) pc_cache_read(&c, 1000 + i, 1, buf);
    CHECK("второй раз — целиком из памяти", ops == 0);
    // одиночные чтения вразброс впрок не читают
    ops = 0; const uint32_t p0 = c.prefetched, m0 = c.misses;
    for (uint32_t i = 0; i < 500; i++) { pc_cache_read(&c, (i * 7919) % (N - 1), 1, buf); while (pc_cache_idle(&c)) { } }
    CHECK("вразброс: впрок не читаем", c.prefetched == p0); CHECK("вразброс: на запрос — одно чтение", ops == c.misses - m0);
    // конец образа
    CHECK("последний сектор", pc_cache_read(&c, N - 1, 1, buf) == 0); CHECK("за концом — отказ", pc_cache_read(&c, N - 1, 2, buf) != 0);
    if (errors) printf("FAIL cache_host: ошибок %d из %d\n", errors, checks); else printf("PASS cache_host: %d проверок\n", checks);
    return errors ? 1 : 0;
}
