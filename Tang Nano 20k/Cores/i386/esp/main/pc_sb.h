// Sound Blaster 2.0 (цифровой звук) и контроллер DMA для ядра «ПК 386» (22.12.2026).
//
// КАК ЭТО РАБОТАЕТ НА НАСТОЯЩЕМ ПК. Программа кладёт кусок звука в память, говорит контроллеру DMA, где он
// лежит, а карте — с какой частотой его играть. Карта сама забирает байты через DMA и в конце блока даёт
// прерывание: «давай следующий». Процессор при этом занят своим делом.
// ЗДЕСЬ карту и DMA изображает ESP: команды приходят событиями портов, байты звука забираются из памяти ПК
// мостом ядра (в функции mem_read), прерывание — обычный импульс линии. Новое ядро ПЛИС для этого не нужно.
//
// Настройка карты: порт 220h, прерывание 5, DMA 1 — SET BLASTER=A220 I5 D1 T3.
// Не сделаны: сжатый звук ADPCM, запись с микрофона, MIDI и стереоформаты карт Pro и 16.
#ifndef PC_SB_H
#define PC_SB_H
#include "pc_hw.h"
#include "pc_sound.h"

typedef struct pc_dma {                 // один контроллер 8237 (каналы 0…3, пересылка байтами)
    uint16_t base_addr[4], base_count[4], addr[4], count[4];
    uint8_t  page[4], mode[4], mask, status, flip;      // flip: следующий байт — старший
} pc_dma_t;

typedef struct pc_sb {
    pc_hw_t hw;
    pc_dma_t dma;
    pc_sound_t *snd;
    int  (*mem_read)(void *ctx, uint32_t addr, uint8_t *data, uint32_t len);     // память ПК; 0 — успех
    void *mem_ctx;
    uint8_t  reset, test, speaker;
    uint8_t  cmd, need, got, arg[4];    // команда, сколько байтов ей нужно и сколько пришло
    uint8_t  q[16], q_w, q_r;           // ответы программе (порт 22Ah)
    uint8_t  tc;                        // постоянная времени: частота = 1 000 000 / (256 − tc)
    uint8_t  playing, automatic, paused, silence;
    uint32_t block, left;               // длина блока автоповтора; осталось байтов до прерывания
    uint64_t next;                      // когда звучит следующий байт: отсчёты x 65536
    uint64_t ran;                       // время прошлого вызова pc_sb_run, в тех же единицах
    uint32_t irqs, bytes;               // для журнала
} pc_sb_t;

void pc_sb_init(pc_sb_t *b, const pc_hw_t *hw, pc_sound_t *snd,
                int (*mem_read)(void *, uint32_t, uint8_t *, uint32_t), void *mem_ctx);
void pc_sb_reset(pc_sb_t *b);
// Порты: DMA 00h…0Fh и страницы 81h…83h, 87h; карта 226h, 22Ah, 22Ch. t8 — время записи.
void pc_sb_write(pc_sb_t *b, uint64_t t8, uint16_t port, uint8_t value);
uint8_t pc_sb_read(pc_sb_t *b, uint16_t port);                  // порты «с ожиданием»: 00h…0Fh и 22Ah
int  pc_sb_owns(uint16_t port);                                 // порт этого модуля
// Проиграть всё, что должно было прозвучать к моменту t8: забрать байты из памяти ПК, дать прерывание.
// Звать часто (раз в 1…4 мс). Возвращает 1, если карта играет.
int  pc_sb_run(pc_sb_t *b, uint64_t t8);
// До какого отсчёта звук карты уже готов: обычно это «сейчас», а если ESP отстала — раньше. Дальше этого места звуковая
// задача считать не должна (с её запасом в 30 мс), иначе на месте ещё не забранных байтов будет дыра.
uint64_t pc_sb_ready(const pc_sb_t *b, uint64_t t8);

#endif
