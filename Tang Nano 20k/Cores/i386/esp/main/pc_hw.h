// Связь устройств ПК с машиной в ПЛИС (22.12.2026).
//
// Устройства ПК (диск, клавиатура, часы, звук…) — обычные модули на C: они не знают ни про LINK, ни про ESP.
// Всё, что им нужно от машины, собрано в этой таблице функций. В слое ESP её заполняют функции обмена по
// LINK, в проверках на ПК — модель машины (tests/ide_host.c). Поэтому один и тот же код устройства идёт
// и на плате, и на ПК.
#ifndef PC_HW_H
#define PC_HW_H
#include <stdint.h>

typedef struct pc_hw {
    void *ctx;
    // Ответ порта «из таблицы»: что процессор ПК прочтёт из порта port, пока устройство не скажет иное.
    void (*tab_set)(void *ctx, uint16_t port, uint8_t value);
    // Импульс запроса прерывания (линия IRQ 0…15).
    void (*irq)(void *ctx, int line);
    // Снять запрос: программа уже забрала то, о чём он сообщал (у настоящего устройства линия падает).
    void (*irq_drop)(void *ctx, int line);
    // Буфер диска в ПЛИС (pc_blkbuf): статус, слова блока, начало блока.
    void (*disk_status)(void *ctx, uint8_t status);
    void (*buf_put)(void *ctx, const uint16_t *words, int count);    // положить слова с начала буфера
    void (*buf_get)(void *ctx, uint16_t *words, int count);          // взять слова с начала буфера
    void (*buf_start)(void *ctx, int words, uint8_t end_status);     // блок из words слов; статус в его конце
    // Линия A20 от контроллера клавиатуры и сброс процессора ПК.
    void (*a20)(void *ctx, int on);
    void (*cpu_reset)(void *ctx);
    // Сетевая карта. net_tab — слова таблицы портов целиком, вместе с режимами (PC_IO_WORD из pc_iotab.h), с порта port
    // подряд. Остальное — её буфер порта данных, как у диска: положить слова, взять слова, начать блок (0 — бросить).
    void (*net_tab)(void *ctx, uint16_t port, const uint32_t *entries, int count);
    void (*net_put)(void *ctx, const uint16_t *words, int count);
    void (*net_get)(void *ctx, uint16_t *words, int count);
    void (*net_start)(void *ctx, int words);
} pc_hw_t;

// Носитель: образ жёсткого диска (секторы по 512 байт) или компакт-диска (по 2048). 0 — успех.
typedef struct pc_blk {
    void *ctx;
    uint32_t sectors;
    int (*read)(void *ctx, uint32_t lba, uint32_t count, uint8_t *data);
    int (*write)(void *ctx, uint32_t lba, uint32_t count, const uint8_t *data);
} pc_blk_t;

#endif
