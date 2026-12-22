// Звук ПК: AdLib, динамик и поток Sound Blaster на одной шкале времени (22.12.2026).
//
// Программа ПК пишет в порты звука когда ей нужно, а ESP узнаёт об этом пачками, с опозданием. Поэтому у каждой
// записи есть метка времени машины (её ставит ядро, единица — 8 мкс), и звук считается с небольшой задержкой:
// к моменту, когда считается кусок, все его записи уже пришли, и каждая попадает на своё место с точностью
// до отсчёта.
//
// ДВЕ ЗАДАЧИ. Рабочая задача слоя кладёт записи (pc_snd_event, pc_snd_dac), звуковая их забирает
// (pc_snd_render). Обе очереди — «один пишет, один читает», замок им не нужен.
// Модуль не знает ни про прошивку, ни про LINK: проверяется на ПК (tests/snd_host.c).
#ifndef PC_SOUND_H
#define PC_SOUND_H
#include "pc_opl.h"

#define PC_SND_RATE PC_OPL_RATE         // отсчётов в секунду: родная частота AdLib, и ровно 24 такта таймера ПК
#define PC_SND_EVQ  2048                // записей портов в очереди (степень двойки)
#define PC_SND_DACQ 8192                // отсчётов Sound Blaster в очереди (степень двойки)

typedef struct pc_sound {
    pc_opl_t opl;
    uint64_t pos;                       // сколько отсчётов уже посчитано (шкала — от нуля времени машины)
    // динамик: канал 2 таймера и порт 61h
    uint32_t spk_reload, spk_left;      // делитель и тактов таймера до следующего перепада
    uint8_t  spk_mode, spk_access, spk_low, spk_high_next, spk_out, spk_ctl;   // spk_ctl — биты 0 и 1 порта 61h
    float    spk_dc;                    // постоянная составляющая: её вычитаем
    // поток Sound Blaster
    int      dac;                       // текущее значение, −128…127
    float    dac_lp, dac_lp2;           // сглаживание ступенек
    // очереди
    volatile uint32_t ev_w, ev_r, dac_w, dac_r;
    struct { uint64_t at; uint16_t port; uint8_t data, reg; } ev[PC_SND_EVQ];   // reg — регистр AdLib для записи в 389h
    struct { uint64_t at; int8_t value; } dacq[PC_SND_DACQ];
    uint32_t lost;                      // записей не поместилось
    uint32_t lost_seen;                 // сколько потерь звуковая задача уже учла
    uint8_t  reg_in, ctl_in;            // у рабочей задачи: выбранный регистр AdLib и последняя запись в порт 61h
    int32_t  mix[256];
} pc_sound_t;

void pc_snd_init(pc_sound_t *s);
// Время машины (единицы 8 мкс) → номер отсчёта.
uint64_t pc_snd_sample(uint64_t t8);
// Запись в порт звука в момент t8. Порты, которых модуль не знает, пропускает. Из рабочей задачи.
void pc_snd_event(pc_sound_t *s, uint64_t t8, uint16_t port, uint8_t data);
// Отсчёт цифрового звука (−128…127), который должен зазвучать в отсчёт номер at. Из рабочей задачи.
void pc_snd_dac(pc_sound_t *s, uint64_t at, int value);
// Посчитать n следующих отсчётов (моно, примерно −1…1): card — AdLib и Sound Blaster, spk — динамик ПК. Порознь потому,
// что громкость карты выравнивает нормализатор, а динамика — нет (pc_level.h). Из звуковой задачи.
void pc_snd_render(pc_sound_t *s, float *card, float *spk, int n);
// Перескочить к отсчёту to без звука: записи применяются, время идёт (если ESP сильно отстала).
void pc_snd_skip(pc_sound_t *s, uint64_t to);

#endif
