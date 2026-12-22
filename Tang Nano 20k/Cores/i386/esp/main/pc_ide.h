// Контроллер IDE ПК: жёсткий диск (ATA) и привод компакт-дисков (ATAPI) на одном канале (22.12.2026).
//
// В ПЛИС от контроллера есть только буфер данных и регистр статуса (pc_blkbuf); всё остальное здесь.
// Как это связано с портами (карта — tools/make_iotab.py):
//   1F0h        данные — буфер в ПЛИС: слова блока процессор берёт сам, на полной скорости;
//   1F1h        запись (свойства) приходит событием; чтение (ошибка) — из таблицы, её пишем мы;
//   1F2h…1F5h   счётчик и адрес: запись приходит событием и сразу читается обратно (делает ПЛИС);
//   1F6h        выбор устройства — «с ожиданием»: процессор стоит, пока pc_ide_select не ответит;
//   1F7h        запись команды: ПЛИС сама ставит «занят» и шлёт событие; чтение — живой статус;
//   3F6h        запись — управление (сброс, запрет прерываний), чтение — тот же статус.
// Когда процессор выбрал блок до конца, ПЛИС сама меняет статус на заданный заранее и шлёт событие
// «блок закончен» — мы кладём следующий блок или завершаем команду.
#ifndef PC_IDE_H
#define PC_IDE_H
#include "pc_hw.h"

enum { PC_IDE_NONE = 0, PC_IDE_DISK = 1, PC_IDE_CDROM = 2 };

typedef struct pc_ide_unit {
    uint8_t  type;              // PC_IDE_…
    uint8_t  has_media;         // носитель вставлен (у диска — всегда)
    uint8_t  attention;         // компакт-диск сменили: первая команда узнает об этом
    uint8_t  multiple;          // секторов в блоке READ/WRITE MULTIPLE (0 — не задано)
    uint8_t  idle_status;       // статус в покое (у ATAPI после сброса — 0)
    uint8_t  signature;         // после сброса регистры адреса ещё хранят подпись устройства
    uint8_t  sense_key, asc, ascq;   // последняя ошибка ATAPI (для REQUEST SENSE)
    uint16_t cyls, heads, spt;  // текущая геометрия CHS
    pc_blk_t blk;
} pc_ide_unit_t;

typedef struct pc_ide {
    pc_hw_t hw;
    pc_ide_unit_t unit[2];      // 0 — ведущее устройство, 1 — ведомое
    int      sel;               // выбранное устройство
    uint8_t  features, count, lba0, lba1, lba2, device, control;   // что записал процессор
    uint8_t  reset_seen;        // бит сброса в 3F6h стоял
    uint8_t  phase;             // чем заняты (см. pc_ide.c)
    uint8_t  cmd;
    uint32_t lba;               // ATA: следующий сектор
    uint32_t left;              // ATA: секторов осталось; ATAPI: секторов компакт-диска осталось
    uint32_t block;             // секторов в текущем блоке
    uint32_t data_len, data_pos;    // ATAPI: ответ и сколько из него уже отдано
    uint16_t limit;             // ATAPI: сколько байт процессор берёт за блок
    uint8_t  data[2048];        // ответ ATAPI или сектор компакт-диска
    uint16_t words[1024];       // блок для буфера ПЛИС
} pc_ide_t;

void pc_ide_init(pc_ide_t *ide, const pc_hw_t *hw);
// Что стоит на канале. blk — носитель; у привода NULL — диска в приводе нет.
void pc_ide_attach(pc_ide_t *ide, int unit, int type, const pc_blk_t *blk);
// Вставить (blk) или вынуть (NULL) компакт-диск на ходу.
void pc_ide_insert(pc_ide_t *ide, int unit, const pc_blk_t *blk);
// Сброс машины.
void pc_ide_reset(pc_ide_t *ide);
// Событие кольца: запись в порт канала.
void pc_ide_write(pc_ide_t *ide, uint16_t port, uint8_t value);
// Запись в порт 1F6h (процессор ждёт ответа).
void pc_ide_select(pc_ide_t *ide, uint8_t value);
// Событие кольца: блок буфера закончен; host_wrote — процессор писал (иначе читал).
void pc_ide_block_done(pc_ide_t *ide, int host_wrote);

#endif
