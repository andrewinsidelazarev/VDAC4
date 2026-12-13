/* MIDI.ELF — декодер MIDI (SMF 0 и 1, RIFF RMID) для плеера VDAC4.
 *
 * Синтез — TinySoundFont (components/tsf: 16-битные отсчёты банка читаются
 * прямо из него, кубическая интерполяция) по банку General MIDI в SoundFont2 —
 * ресурсу MIDI.SF2 из /WC/ESP/: плагин отдаёт его ESP один раз после
 * включения, ядро держит его в PSRAM. Песню разбирает TinyMidiLoader в список
 * событий со временем в мс и держит у себя, поэтому файл после open не нужен
 * (keeps_file = 0).
 *
 * Ноты (нажатие и отпускание) звучат со своего места с точностью EVENT_QUANTUM кадров:
 * кусок кончается на ноте, которая наступает внутри него (с 1.6; прежде все события до
 * конца куска применялись перед ним — до 1,45 мс раньше, а нажатие и отпускание в одном
 * куске — оба до первого отсчёта, и нота с атакой пропадала). Контроллеры, программы и
 * колесо внутри куска — с его начала, как прежде. Перемотка (мс): звучащие голоса сразу
 * замолкают (с 1.6; прежде гасли 10 мс и звучали прежним местом на новом), программы,
 * контроллеры, колесо и SysEx проигрываются от начала песни до нового места без нот, и
 * ноты, которые там звучат (клавиша нажата или её держит педаль), берутся заново (с 1.7;
 * кроме ударных).
 *
 * Режимы (с 1.7) — по сбросам SysEx (tml.h: GM, GM2, GS, XG): ударный канал — по
 * назначению партии GS (SysEx Use for Rhythm Part), банку XG (127, 126) или GM2 (120;
 * 121 — мелодический), иначе канал 9. SysEx общей громкости — плавно, общей настройки и
 * сдвига тональности GS — у мелодических партий. Нет пресета в банке — канал молчит
 * (в журнал — один раз). В конце песни клавиши и педали отпускаются, хвост — не дольше
 * TAIL_MS, затем затухание FADE_FRAMES (прежде звук обрывался через 4 с).
 *
 * Эффекты каналов, как у GS-модулей: каждый голос посылает свой звук (моно,
 * до панорамы) в три шины — реверберация (CC91, по умолчанию 40), хорус (CC93)
 * и эхо (CC94); шины обрабатываются здесь же и прибавляются к сухому звуку.
 * Если плеер дал помощника на ядре 1 (host->worker_start, ABI источников 6),
 * кусок считают два ядра (с 1.3): помощник — эффекты прошлого куска и первые
 * split_voices звучащих голосов этого, ядро 0 — остальные голоса (TSF считает
 * голоса диапазоном мест, у каждого ядра свои буферы). Граница подстраивается по
 * тактам обоих ядер: у кого работа дольше, тому голосом меньше. Эффекты ложатся в
 * звук на кусок позже (BLOCK кадров, 1,45 мс). До 1.3 помощник считал одни
 * эффекты, и на плотном месте (48 голосов) ядру 0 не хватало тактов на синтез.
 * Эффект, в который давно ничего не посылали и чей хвост отзвучал, не считается.
 * Не успевают ядра (такты на кадр в среднем выше LOAD_HIGH) — предел голосов ниже, и в
 * плотном месте гаснут самые тихие, а звук не тормозит (с 1.4).
 * Реверберация — Freeverb Джезара (общественное достояние): 8 гребенчатых
 * фильтров и 4 фазовращателя на канал; хорус — две отводки модулированной
 * задержки в квадратуре; эхо — задержка с затухающей обратной связью, слева
 * и справа разное время. Портаменто (CC5/65/84), модуляторы SF2 (скорость, CC1, CC7,
 * CC10, CC11, CC71..75, CC91, CC93, давление; свои модуляторы банка), педали и NRPN GS/XG
 * — в синтезаторе (components/tsf).
 *
 * Выход (с 1.7): постоянная составляющая прочь (фильтр 5 Гц), общая громкость SysEx,
 * связанный стереоограничитель — оба канала одним усилением по большему из них, потолок
 * LIMIT_LEVEL. Прежде каждый отсчёт выше 0,75 сжимался сам по себе: гармоники на плотных
 * аккордах и сдвиг стереобаланса. Как ограничитель ведёт усиление — см. 1.10 ниже.
 *
 * Память TSF и TinyMidiLoader — у плеера (host->alloc: в счёт PSRAM стенда), долгий
 * разбор песни и банка уступает ядро (host->rest, ABI источников 7).
 *
 * 1.8 — расчёт «псевдоассемблером», звук на ПК отсчёт в отсчёт тот же. 03.11.2026 с экраном
 * Tang на плате эффекты стоили 1460–2015 тактов на кадр, голос — около 240 тактов на отсчёт,
 * и предел по нагрузке гасил голоса десятки секунд в песне. Эффекты: линия задержки проходит
 * кусок одним циклом, гребёнки по четыре, фазовращатели обеих сторон вместе (было ~450 команд
 * на отсчёт реверберации, стало ~210). Голос (components/tsf): интерполяция с целыми
 * разностями, фильтр и смешивание — отдельными циклами, буферы куска на стеке (внутренняя
 * память), powf огибающей, фильтра и высоты — только когда сменилось значение. Предел
 * голосов: задержанный чужой задачей кусок считается не дороже двух кадров, среднее — за
 * ~0,4 с. В журнале при закрытии — такты голоса на каждом ядре и эффекты по видам.
 *
 * 1.9 — выравнивание громкости по песне, как у TRACKER, OPL и SID (zm_level.h). Громкость
 * звука после общей громкости SysEx меряется по ходу песни (EBU R128), и с шестой секунды
 * звука усиление плавно, не быстрее 0,5 дБ/с, подводит песню к −12 LUFS, в пределах
 * LEVEL_MIN_DB…+18 дБ. Мягкое ограничение zm_level не берётся: после усиления — свой
 * связанный ограничитель. Прежде громкость задавали только GAIN_DB и сама песня, и тихие
 * файлы так и звучали тихо. Перемотка найденное усиление сохраняет. Нет памяти под замер
 * (PSRAM, ~1,4 КБ) — звук как в 1.8. В журнале при закрытии — громкость песни, усиление,
 * сколько звука прошло под ограничителем и такты выхода на кадр. На ПК (TimGM6mb, 42 песни)
 * до выравнивания −27,3…−7,7 LUFS, после −14,3…−10,4.
 *
 * 1.10 — ограничитель с упреждением и удержанием. Пользователь 12.12.2026: «звук ревербератора
 * хрипит». Песня с платы (Robert Miles, Children, банк Creative 4M) на ПК: сам Freeverb чист —
 * без реверберации ограничитель занят столько же. Хрипел ограничитель 1.9: атака мгновенная
 * (новый пик выше прежнего — усиление падает в тот же отсчёт), отпускание ~150 мс. Выравнивание
 * 1.9 подняло тихое вступление на +5 дБ, и с 32-й секунды, когда вступает фортепиано, пики
 * перед ограничителем доходили до +4,8 дБ: на каждом ударе усиление проваливалось на 1–3 дБ и
 * за 5–40 мс возвращалось. Усиление «дрожало» с частотой нот: в окнах по 50 мс — на 1,4 дБ
 * (медиана), до 4,8 дБ; быстрее 20 дБ/с оно менялось 13 % времени. На ровном звуке (хвосты
 * реверберации, пэд) такая дрожь громкости и слышна как хрип.
 * Теперь (limiter_step):
 *   1) звук задержан на LIMIT_AHEAD − 1 кадр (5,8 мс): ограничитель «видит» пик заранее;
 *   2) нужное усиление — потолок / самый большой пик окна упреждения;
 *   3) удержание: достигнутое усиление стоит LIMIT_HOLD (100 мс) — между ударами оно не
 *      успевает подняться и снова упасть;
 *   4) отпускание — ровно LIMIT_RELEASE_DB (10 дБ/с), без рывков;
 *   5) к звуку идёт среднее усиления за LIMIT_AHEAD кадров: спуск — плавной рампой 5,8 мс.
 * Почему звук не выше потолка: все слагаемые среднего считались по окнам, в которые попал и
 * выходящий кадр, — каждое не больше «потолок / его пик», значит и среднее тоже.
 * Замер на тех же 32–57 с (сигнал до ограничителя с ПК): дрожь в окнах 50 мс 1,4 → 0,5 дБ
 * (медиана), 2,4 → 0,9 дБ (90 %), быстрее 20 дБ/с — 13,5 → 1,4 % времени, быстрая часть
 * изменения усиления −40 → −67 дБ к сигналу; ослабление в среднем 1,5 → 1,9 дБ. Память — в
 * PSRAM (~3 КБ); нет её — ограничитель 1.9.
 * Хорус: позиция отводки чуть меньше нуля (−0,0001) после «+ CHORUS_LENGTH» округлялась во float
 * ровно до CHORUS_LENGTH, и читался отсчёт за линией (первый отсчёт линии эха) — редкий щелчок.
 *
 * 1.11 — страж запаса перед ограничителем. Пользователь на плате с 1.10: «Хрипов нет, но слышно как
 * плавает уровень». Ограничитель 1.10 сам по себе плавный, но работы ему оставалось много:
 * выравнивание поднимает тихое вступление (у Children на +5 дБ) и опускает усиление не быстрее
 * 0,5 дБ/с, поэтому на громком месте ограничитель срезал по 5–8 дБ на каждом ударе и между ударами
 * отпускал на 10 дБ/с — громкость качалась в такт: размах усиления в окнах 0,5 с — 1,2–2,4 дБ
 * (медиана по песням), 2,1–4,2 дБ (90 %); у Hotel California ограничитель резал больше 1 дБ 46 %
 * времени. Теперь (guard_feed, guard_next) между выравниванием и ограничителем стоит медленное
 * усиление — «страж»: он помнит пики за последние 3 с (кусками по 100 мс) и, если они выше потолка
 * больше чем на GUARD_ALLOW_DB, опускает усиление на 3 дБ/с ровно настолько, чтобы ограничителю
 * осталось не больше этого 1 дБ; пики ушли — возвращает на 0,3 дБ/с (медленнее, чем выравнивание).
 * Ограничитель ловит только первые удары громкого места и редкие пики. Замер на ПК (Children,
 * Hotel California, Personal Jesus): размах в окнах 0,5 с — 0,1–0,15 дБ (медиана), 0,85–1,0 дБ
 * (90 %); ограничитель режет больше 1 дБ 2,7–3,1 % времени. Цена — громкие места в среднем тише
 * на 1–3 дБ (с ограничителем они были громче, но качались). Страж — в памяти ограничителя (PSRAM).
 *
 * 1.12 — аудит MIDI (12.12.2026), всё замерено на архиве MIDI (каждый третий из 152 тыс. файлов):
 *   1) CC94 по режиму. В XG посыл CC94 идёт в эффект Variation, а не в задержку GS: в 2721 XG-файле с
 *      CC94 задержкой Variation была только у 653, у 1350 — другой эффект (зал, усилитель, фейзер…),
 *      у 718 — вставка (CC94 не действует), а эхо 300/200 мс звучало у всех. У Robert Miles — Children
 *      задержка в такт — 448/452 мс. Теперь (variation_route) в XG — по SysEx Variation: задержки
 *      (Delay L,C,R, Delay L,R, Echo, Cross Delay) — эхо со временем и обратной связью из параметров,
 *      ревербераторы (Hall, Room…) — посыл в реверберацию, хорусы (Chorus, Celeste…) — в хорус, прочее
 *      и вставка — ничего. После сброса GM/GM2 CC94 не действует (в GM он не задан); в GS и без сброса —
 *      эхо, как прежде. Линия эха — по самой долгой задержке песни (до 1,5 с), прежде 0,3 с.
 *   2) XG Part Mode (SysEx 08 pp 07): партия ударных без банка 127 (110 из 50 тыс. файлов) звучала
 *      мелодическим инструментом.
 *   3) В синтезаторе (components/tsf): огибающая — до −96 дБ за время стадии (было −80), голоса с
 *      огибающей ниже −94 дБ, которая уже не поднимется, освобождают место.
 *
 * 1.13 — остаток аудита (12.12.2026):
 *   1) Системные реверберация и хорус по SysEx (effects_setup). Прежде SysEx эффектов не брались совсем, а в
 *      архиве (каждый третий из 152 тыс. файлов) их шлют многие: GS — уровень реверберации 3417 файлов,
 *      время 2962, макрос 1357, макрос хоруса 850; XG — тип реверберации 3315, хоруса 2838, их уровни
 *      1374 и 1029. Теперь берутся тип (макрос), время, уровень и предфильтр реверберации; тип, частота,
 *      глубина, задержка, обратная связь, уровень и посыл в реверберацию хоруса. Всё — отношением к
 *      эффекту режима по умолчанию: без SysEx эффектов и с явными значениями по умолчанию (GS: Hall 2 и
 *      Chorus 3, XG: Hall 1 и Chorus 1) эффекты считаются как в 1.12, отсчёт в отсчёт. Тип XG «No Effect»
 *      выключает эффект.
 *   2) В синтезаторе (components/tsf): срез фильтра голоса, который ведут огибающая и LFO, меняется
 *      каждый отсчёт, а не ступенью раз в 64 отсчёта (689 раз в секунду).
 *   Прошивка ESP 0.1.192 переводит звук в 16 бит с треугольным шумом и округлением (прежде разряды
 *   отбрасывались); MIDI.ELF для этого не меняется.
 */
#include <stddef.h>
#include <string.h>

#include "tml.h"
#include "tsf.h"
#include "tsf_memory.h"
#include "zm_app.h"
#include "zm_source.h"
#include "zm_level.h"

#define RATE 44100
#define BANK "MIDI.SF2"
#define MAX_VOICES 48            /* голосов одновременно (предел синтезатора) */
#define RESERVE_VOICES 8         /* запасные места: гаснущие (10 мс) голоса отданных нот */
#define MIN_VOICES 16            /* ниже предел по нагрузке не опускается */
#define CPU_HZ 240000000u
#define FRAME_CYCLES (CPU_HZ / RATE)            /* 5442 такта на кадр — реальное время */
#define LOAD_HIGH (FRAME_CYCLES * 92u / 100u)   /* дольше в среднем — голосов меньше */
#define LOAD_LOW (FRAME_CYCLES * 75u / 100u)    /* короче — можно больше */
#define GAIN_DB (-4.0f)          /* запас: аккорды из многих голосов складываются; с 1.6
                                    −4 вместо −6: затухание зон SF2 по шкале EMU10K1 (tsf.h)
                                    сделало песни тише на 1,2–2,8 дБ (в среднем 1,9) */
#define LIMIT_LEVEL 0.89f        /* потолок ограничителя (−1 дБ) */
#define LIMIT_RELEASE 0.99985f   /* отпускание ограничителя 1.9 за отсчёт: ~150 мс (без памяти под 1.10) */
#define LIMIT_AHEAD 256          /* 1.10: упреждение ограничителя, кадров (5,8 мс); степень двойки */
#define LIMIT_BLOCK 16           /* пик окна упреждения ищется по кускам по 16 кадров */
#define LIMIT_BLOCKS (LIMIT_AHEAD / LIMIT_BLOCK)
#define LIMIT_HOLD (RATE / 10)   /* удержание усиления после пика: 100 мс */
#define LIMIT_RELEASE_DB 10.0f   /* отпускание: усиление растёт на 10 дБ в секунду */
#define GUARD_BLOCK (RATE / 10)  /* 1.11: страж запаса — пик по кускам 100 мс */
#define GUARD_BLOCKS 30          /* окно стража — 30 кусков, 3 с */
#define GUARD_ALLOW_DB 1.0f      /* столько дБ сверх потолка страж оставляет ограничителю */
#define GUARD_UP_DB 3.0f         /* страж опускает усиление не быстрее 3 дБ/с */
#define GUARD_DOWN_DB 0.3f       /* и возвращает не быстрее 0,3 дБ/с */
#define DC_POLE 0.99929f         /* фильтр постоянной составляющей: 5 Гц */
#define LEVEL_MIN_DB (-18.0f)    /* выравнивание (1.9): громкие песни можно и ослабить */
#define BLOCK 64                 /* кадров в куске (TSF_RENDER_EFFECTSAMPLEBLOCK) */
#define EVENT_QUANTUM 16         /* место ноты в куске — с точностью до 16 кадров (0,36 мс):
                                    не больше четырёх частей на кусок, такты голосов на часть — те же */
#define TAIL_MS 10000            /* после последнего события — не дольше (затем затухание) */
#define FADE_FRAMES (RATE / 5)   /* затухание в конце: 200 мс */
#define MISSING_LOGGED 8         /* отсутствующих пресетов в журнал — не больше */
#define REST_EVENTS 256          /* событий подряд в render, затем — уступить ядро */
#define QUIET_LEVEL 0.001f       /* -60 дБ: хвост эффектов отзвучал */
#define QUIET_FRAMES (RATE / 4)
#define DRUMS 9                  /* канал ударных General MIDI */
#define CHANNELS 16

/* Реверберация: Freeverb, длины для 44,1 кГц. */
#define COMBS 8
#define ALLPASSES 4
#define SPREAD 23                /* правый канал длиннее: стерео */
#define REVERB_GAIN 0.03f        /* вход шины (у Freeverb — 0,015 на сумму L+R) */
#define REVERB_FEEDBACK 0.84f    /* «комната» 0,5: хвост около 2 с */
#define REVERB_DAMP 0.2f         /* затухание высоких в хвосте */
#define REVERB_WET 1.0f
#define REVERB_FEEDBACK_MAX 0.985f   /* 1.13: больше по SysEx не бывает (хвост ~14 с) — гребёнки устойчивы */
static const uint16_t comb_lengths[COMBS] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
static const uint16_t allpass_lengths[ALLPASSES] = {556, 441, 341, 225};

/* Хорус: задержка 13 мс, качание ±4 мс с частотой 0,5 Гц, отводки L и R в квадратуре. */
#define CHORUS_LENGTH 2048
#define CHORUS_BASE (0.013f * RATE)
#define CHORUS_DEPTH (0.004f * RATE)
#define CHORUS_RATE (0.5f / RATE)
#define CHORUS_LEVEL 0.8f

/* Эхо: слева 300 мс, справа 200 мс, обратная связь 0,35 с затуханием высоких (GS и без сброса). XG
 * (1.12) — по SysEx Variation: времена и обратная связь из параметров, линия — до ECHO_MAX. */
#define ECHO_LENGTH 13312
#define ECHO_LEFT 13230
#define ECHO_RIGHT 8820
#define ECHO_FEEDBACK 0.35f
#define ECHO_LEVEL 0.7f
#define ECHO_MAX (RATE * 3 / 2 + 64)   /* 1.12: самая длинная линия эха — 1,5 с (XG: до 1486 мс) */

/* Куда идёт посыл CC94 (1.12, variation_route). */
enum { ROUTE_ECHO, ROUTE_NONE, ROUTE_REVERB, ROUTE_CHORUS };

/* Эффект без посылов дольше своего хвоста (ниже -60 дБ) — не считать; его задержки
 * один раз обнуляются. Реверберация: обратная связь 0,84 на ~30 мс — 1,3 с; хорус —
 * длина задержки; эхо: обратная связь 0,35 на 300 мс — 2 с. С запасом. */
#define REVERB_IDLE (3 * RATE)
#define CHORUS_IDLE CHORUS_LENGTH
#define ECHO_IDLE (3 * RATE)
/* 1.13: «эффект спит» — метка счётчика тишины (effect_needed). Хвосты реверберации и хоруса теперь зависят
 * от SysEx (effects_setup): спящий эффект не должен проснуться от того, что хвост стал длиннее. */
#define IDLE_SILENT 0xFFFFFFFFu

typedef struct {
  float* buffer;
  uint16_t length, index;
  float store;
} comb_t;

typedef struct {
  float* buffer;
  uint16_t length, index;
} allpass_t;

typedef struct {
  comb_t comb[2][COMBS];
  allpass_t allpass[2][ALLPASSES];
  float* chorus;               /* моно-задержка хоруса */
  uint32_t chorus_index;
  float chorus_phase;
  float* echo;                 /* моно-задержка эха */
  uint32_t echo_index;
  float echo_low;              /* затухание высоких в обратной связи */
  /* 1.12: длина линии эха (по песне), отводки слева, справа и обратной связи (кадров), обратная связь
   * (знак — фаза, XG), куда идёт посыл CC94 (ROUTE_*). */
  uint32_t echo_length, echo_left, echo_right, echo_back;
  float echo_feedback;
  uint8_t route;
  /* 1.13: параметры по SysEx (effects_setup; без SysEx — константы REVERB_* и CHORUS_*, как в 1.12).
   * Реверберация: обратная связь гребёнок, громкость (0 — выключена), коэффициент предфильтра (0 — нет)
   * и его состояние. Хорус: задержка и размах качания (кадров), шаг фазы качания за кадр, громкость
   * (0 — выключен), обратная связь, посыл выхода в реверберацию. */
  float reverb_feedback, reverb_wet, reverb_lowpass, reverb_lowpass_z;
  float chorus_base, chorus_depth, chorus_rate, chorus_level, chorus_feedback, chorus_to_reverb;
  float* memory;               /* всё одним блоком в PSRAM */
  /* Кадров без посылов подряд: дольше хвоста — эффект молчит и не считается (IDLE_SILENT — спит).
   * Хвосты реверберации и хоруса — по параметрам (1.13), эха — ECHO_IDLE. */
  uint32_t reverb_idle, chorus_idle, echo_idle;
  uint32_t reverb_tail, chorus_tail;
  /* Замер (1.8): такты и кадры, когда эффект считался. */
  uint64_t cycles_reverb, cycles_chorus, cycles_echo;
  uint64_t frames_reverb, frames_chorus, frames_echo;
} effects_t;

/* Ограничитель с упреждением (1.10, limiter_step). Пример: пик 1,2 при потолке 0,89 — нужно
 * усиление 0,89 / 1,2 = 0,74 (−2,6 дБ). Пик ещё в задержке, а усиление уже идёт к 0,74 рампой
 * за 5,8 мс; к выходу пика оно ровно 0,74 или ниже. Потом 100 мс держится, затем поднимается
 * на 10 дБ/с (до 1,0 — за 0,26 с), если новых пиков нет. */
typedef struct {
  float delay[2 * LIMIT_AHEAD];   /* задержанный звук, стерео, кольцо */
  float steps[LIMIT_AHEAD];       /* усиление после удержания и отпускания по кадрам окна, кольцо */
  float block_peak[LIMIT_BLOCKS]; /* пики прошлых кусков по 16 кадров, кольцо */
  float steps_sum;                /* сумма steps[]: среднее без цикла */
  float past_peak;                /* наибольший из block_peak[] */
  float block_max;                /* пик текущего куска */
  float window_seen, need_seen;   /* пик окна и его «потолок / пик»: делить — только при смене */
  float held;                     /* усиление после удержания и отпускания */
  float recover;                  /* рост усиления за кадр при отпускании (10 дБ/с) */
  uint32_t hold_left;             /* кадров удержания осталось */
  uint32_t pos;                   /* место в delay и steps */
  uint32_t block_fill;            /* кадров в текущем куске */
  uint32_t block_pos;             /* место в block_peak */
  /* Страж запаса (1.11): пики кусков по 100 мс за 3 с, нужное ослабление, само ослабление (дБ) и
   * его множитель на конце прошлого вызова output_stage, наибольшее за песню (в журнал). */
  float guard_peak[GUARD_BLOCKS];
  float guard_block_max;
  uint32_t guard_fill, guard_pos;
  float guard_target_db, guard_db, guard_gain, guard_max_db;
} limiter_t;
_Static_assert((LIMIT_AHEAD & (LIMIT_AHEAD - 1)) == 0 && LIMIT_AHEAD % LIMIT_BLOCK == 0,
               "кольца ограничителя: степень двойки из целых кусков");
static void limiter_reset(limiter_t* l, int keep_guard);   /* open_source стоит в файле раньше самой функции */

typedef struct {
  tsf* synth;
  tml_message* song;           /* первое событие (и память всего списка) */
  tml_message* next;           /* следующее к применению */
  uint64_t frames;             /* кадров от начала песни */
  uint32_t quiet_frames;       /* песня кончилась, голосов нет: кадров тишины подряд */
  uint32_t length_ms;          /* время последнего события */
  uint16_t instruments;        /* разных программ с нотами (наборы ударных — тоже) */
  uint8_t channels;            /* каналов с нотами */
  uint8_t tracks;              /* дорожек в файле */
  int peak_voices;
  uint32_t cycles_max;         /* такты на кадр: худший кусок render */
  uint64_t cycles;             /* такты всех render */
  uint64_t cycles_effects;     /* эффекты (реверберация, хорус, эхо) — на том ядре, где шли */
  uint64_t cycles_wait;        /* ядро 0 ждало помощника */
  uint64_t cycles_core1;       /* голоса на ядре 1 */
  uint64_t voices_core1;       /* голосов помощника — сумма по кускам */
  uint64_t blocks_split;       /* кусков на двух ядрах */
  struct tsf_prof prof0, prof1; /* такты голосов на ядрах 0 и 1 по вариантам цикла (1.8) */
  float* scratch;               /* 1.8: куски голосов ядер 0 и 1 (внутренняя память, если есть) */
  uint64_t full_frames;        /* кадров, когда заняты все MAX_VOICES голосов */
  uint32_t full_first_ms;      /* когда впервые (full_frames != 0) */
  /* Предел голосов по нагрузке: такты ядра 0 на кадр (с ожиданием помощника — значит, и
   * ядра 1) в среднем по кускам render; выше LOAD_HIGH — голосов на два меньше, ниже
   * LOAD_LOW — на один больше. Звук не тормозит, а в плотном месте гаснут самые тихие. */
  int voice_cap;               /* предел (MAX_VOICES — нет предела) */
  int voice_cap_min;           /* самый низкий за песню */
  uint32_t load_avg;           /* такты на кадр, скользящее среднее */
  uint64_t capped_frames;      /* кадров с пределом ниже MAX_VOICES */
  uint32_t trimmed;            /* голосов, погашенных пределом */
  char title[64];
  effects_t effects;
  float sends[3 * BLOCK];      /* шины посылов куска: реверберация, хорус, эхо */
  /* Работа помощника плеера на ядре 1: эффекты прошлого куска и часть голосов этого. */
  int pipelined;               /* помощник есть */
  int split_voices;            /* звучащих голосов помощнику (подстраивается) */
  int job_last;                /* голоса помощника: места [0, job_last) массива голосов */
  uint32_t job_frames;         /* кадров куска */
  uint32_t job_effects_frames; /* кадров шин прошлого куска в job_sends (0 — нет) */
  uint32_t job_cycles;         /* такты работы на ядре 1 */
  float job_sends[3 * BLOCK];  /* вход: шины прошлого куска (шаг — job_effects_frames) */
  float job_wet[2 * BLOCK];    /* выход: эффекты прошлого куска, стерео */
  float job_dry[2 * BLOCK];    /* выход: звук голосов помощника, стерео */
  float job_voice_sends[3 * BLOCK]; /* выход: их посылы (шаг — job_frames) */
  uint32_t sends_frames;       /* кадров в sends — шины прошлого куска для эффектов */
  float carry[2 * 2 * BLOCK];  /* эффекты, ещё не легшие в звук */
  uint32_t carry_frames;
  /* Режим (MODE_*, по сбросам SysEx), банк MSB, программа и ударная партия GS каналов;
   * сдвиг тональности GS, общая настройка (полутоны), общая громкость (сейчас и цель). */
  uint8_t mode;
  uint8_t msb[CHANNELS], program[CHANNELS], gs_drum[CHANNELS];
  /* 1.12: был сброс GM/GM2 (CC94 не действует); режим партий XG (ударные — не 0); Variation XG — тип
   * (MSB), подключение (1 — системное), параметры 1..10. */
  uint8_t gm_reset;
  uint8_t xg_drum[CHANNELS];
  uint8_t xg_var_type, xg_var_connect;
  uint16_t xg_var_param[10];
  /* 1.13: системные реверберация и хорус по SysEx (effects_setup). fx_xg — действуют значения XG (сброс XG
   * или последний SysEx эффектов — XG), иначе GS. gs_fx — значения адресов GS 40 01 30..3F (GS_*). XG —
   * тип реверберации (MSB, LSB), её время (0xFF — по типу) и уровень; тип хоруса, его параметры 1..4
   * (частота, глубина, обратная связь, задержка), уровень, посыл в реверберацию, звучит ли тип хоруса. */
  uint8_t fx_xg;
  uint8_t gs_fx[16];
  uint8_t xg_rev_msb, xg_rev_lsb, xg_rev_time, xg_rev_return;
  uint8_t xg_cho_msb, xg_cho_lsb, xg_cho_param[4], xg_cho_return, xg_cho_reverb, xg_cho_on;
  uint8_t fx_logs;             /* записей об эффектах в журнале за песню (не больше FX_LOGS) */
  int8_t key_shift;
  float master_coarse, master_fine;
  float master, master_target;
  uint8_t* keymap;             /* PSRAM: звучащая клавиша каждой клавиши каналов (сдвиг GS) */
  uint16_t missing[MISSING_LOGGED];
  uint8_t missing_count;
  /* Конец песни: клавиши и педали отпущены; затухание (кадров осталось) и его конец. */
  uint8_t released, faded;
  uint32_t fade_left;
  /* Выход: фильтр постоянной составляющей, огибающая ограничителя. */
  float dc_xl, dc_yl, dc_xr, dc_yr, limit_env;
  /* 1.9: выравнивание громкости (PSRAM: в нём гистограмма ~1,3 КБ, а внутренняя память
   * дорога; нет памяти — без выравнивания), кадров под ограничителем, такты выхода. */
  zm_level_t* level;
  limiter_t* limiter;          /* 1.10: PSRAM; NULL — ограничитель 1.9 (атака мгновенная) */
  uint64_t limited_frames;
  uint64_t cycles_output;
} midi_t;

enum { MODE_GM, MODE_GM2, MODE_GS, MODE_XG };

static const zm_host_t* host;
static zm_source_t table;

/* Память TSF и TinyMidiLoader — у плеера (в счёт PSRAM стенда и платы), только PSRAM. В 1.7
 * блоки меньше 4 КБ просились во внутреннюю память — heap_caps без резерва, который держит
 * malloc ESP-IDF (32 КБ), — и банк TimGM6mb (394 КБ такими блоками) вычерпывал её до нуля
 * при свободных ~96 КБ: ESP сбрасывалась при загрузке банка. realloc — новым блоком: у
 * плеера его нет. Размер — в заголовке блока. */
typedef struct {
  size_t size;
  size_t pad;
} block_t;

static void* lib_malloc(size_t size) {
  block_t* b = (block_t*)host->alloc(sizeof(block_t) + size, ZM_MEM_PSRAM);
  if (b == NULL) {
    return NULL;
  }
  b->size = size;
  return b + 1;
}

static void lib_free(void* pointer) {
  if (pointer != NULL) {
    host->free((block_t*)pointer - 1);
  }
}

static void* lib_realloc(void* pointer, size_t size) {
  if (pointer == NULL) {
    return lib_malloc(size);
  }
  const size_t old = ((block_t*)pointer - 1)->size;
  if (size <= old) {
    return pointer;
  }
  void* grown = lib_malloc(size);
  if (grown != NULL) {
    memcpy(grown, pointer, old);
    lib_free(pointer);
  }
  return grown;
}

/* Уступить ядро (плеер с ABI источников 7): долгий разбор песни и банка, долгая пачка событий. */
static void rest(void) {
  if (host->size >= offsetof(zm_host_t, rest) + sizeof(host->rest) && host->rest != NULL) {
    host->rest();
  }
}

/* Такты процессора: сколько стоит синтез (в журнал при close). */
static uint32_t cycle_count(void) {
#if defined(__XTENSA__)
  uint32_t count;
  __asm__ __volatile__("rsr %0, ccount" : "=a"(count));
  return count;
#else
  return 0;
#endif
}

static uint32_t be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t le32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Начало SMF: сам файл или блок "data" в RIFF RMID. NULL — не MIDI. */
static const uint8_t* smf_start(const uint8_t* file, uint32_t size, uint32_t* smf_size) {
  if (size >= 14 && memcmp(file, "MThd", 4) == 0) {
    *smf_size = size;
    return file;
  }
  if (size < 20 || memcmp(file, "RIFF", 4) != 0 || memcmp(file + 8, "RMID", 4) != 0) {
    return NULL;
  }
  for (uint32_t at = 12; at + 8 <= size;) {
    uint32_t chunk = le32(file + at + 4);
    if (chunk > size - at - 8) {
      chunk = size - at - 8;
    }
    if (memcmp(file + at, "data", 4) == 0) {
      if (chunk >= 14 && memcmp(file + at + 8, "MThd", 4) == 0) {
        *smf_size = chunk;
        return file + at + 8;
      }
      return NULL;
    }
    at += 8 + chunk + (chunk & 1);
  }
  return NULL;
}

static int probe(const uint8_t* head, size_t length) {
  if (length >= 4 && memcmp(head, "MThd", 4) == 0) {
    return 100;
  }
  if (length >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "RMID", 4) == 0) {
    return 100;
  }
  return 0;
}

static uint32_t read_length(const uint8_t** p, const uint8_t* end) {
  uint32_t value = 0;
  for (int i = 0; i < 4 && *p < end; ++i) {
    const uint8_t c = *(*p)++;
    value = (value << 7) | (c & 0x7F);
    if ((c & 0x80) == 0) {
      break;
    }
  }
  return value;
}

/* Название песни: мета-событие Track Name (FF 03) первой дорожки до первой
 * ноты, байтами файла (без управляющих): кодировку — UTF-8, CP1251 или CP866 —
 * различает плеер (PLAYER.ELF 1.9). До 1.7.3 всё вне ASCII было '?', и
 * кириллица в названии выходила вопросами. */
static void song_title(const uint8_t* smf, uint32_t size, char* out, size_t out_size) {
  out[0] = 0;
  const uint32_t at = 8 + be32(smf + 4);
  if (at < 8 || at + 8 > size || memcmp(smf + at, "MTrk", 4) != 0) {
    return;
  }
  uint32_t length = be32(smf + at + 4);
  if (length > size - at - 8) {
    length = size - at - 8;
  }
  const uint8_t* p = smf + at + 8;
  const uint8_t* end = p + length;
  uint8_t status = 0;
  while (p < end) {
    read_length(&p, end);                       /* время события */
    if (p >= end) {
      return;
    }
    if (*p == 0xFF) {
      if (end - p < 2) {
        return;
      }
      const uint8_t type = p[1];
      p += 2;
      const uint32_t n = read_length(&p, end);
      if (n > (uint32_t)(end - p)) {
        return;
      }
      if (type == 0x03 && n != 0) {
        size_t used = 0;
        for (uint32_t i = 0; i < n && used + 1 < out_size; ++i) {
          const uint8_t c = p[i];
          if (c >= 0x20 && c != 0x7F) {
            out[used++] = (char)c;
          }
        }
        while (used > 0 && out[used - 1] == ' ') {
          --used;
        }
        out[used] = 0;
        if (used != 0) {
          return;
        }
      }
      p += n;
      status = 0;                               /* мета-событие отменяет running status */
      continue;
    }
    if (*p == 0xF0 || *p == 0xF7) {
      ++p;
      const uint32_t n = read_length(&p, end);
      if (n > (uint32_t)(end - p)) {
        return;
      }
      p += n;
      status = 0;
      continue;
    }
    if (*p & 0x80) {
      status = *p++;
    } else if (status == 0) {
      return;                                   /* испорчено */
    }
    const uint8_t kind = status & 0xF0;
    if (kind == 0x90) {
      return;                                   /* ноты пошли: названия уже не будет */
    }
    p += (kind == 0xC0 || kind == 0xD0) ? 1 : 2;
  }
}

/* --- эффекты ------------------------------------------------------------- */

/* Сколько отсчётов на линию эха: ECHO_LENGTH, а если песня задаёт XG-задержки длиннее — по самой
 * длинной, до ECHO_MAX. Времена задержек — параметры 1..4 Variation, пока тип — задержка (5..8; XG по
 * умолчанию — 5, Delay L,C,R): у ревербераторов и прочих эффектов эти параметры — не времена. */
static uint32_t echo_length_for(const tml_message* song) {
  uint32_t longest = 0;
  uint8_t type = 5;
  for (const tml_message* e = song; e != NULL; e = e->next) {
    if (e->type == TML_SYSTEM_EXCLUSIVE && e->channel == TML_SYSEX_XG_VARIATION_TYPE) {
      type = (uint8_t)(e->key & 0x7F);
    } else if (e->type == TML_SYSTEM_EXCLUSIVE && type >= 5 && type <= 8 &&
               e->channel >= TML_SYSEX_XG_VARIATION_P1 && e->channel <= TML_SYSEX_XG_VARIATION_P1 + 3) {
      const uint32_t tenths = ((uint32_t)(e->key & 0x7F) << 7) | (uint32_t)(e->velocity & 0x7F);
      longest = tenths > longest ? tenths : longest;
    }
  }
  uint32_t frames = longest * (RATE / 10) / 1000 + 64;          /* 0,1 мс → кадры, с запасом */
  frames = frames > ECHO_LENGTH ? frames : ECHO_LENGTH;
  return frames < ECHO_MAX ? frames : ECHO_MAX;
}

static int effects_open(effects_t* e, uint32_t echo_length) {
  e->echo_length = echo_length;
  e->echo_left = ECHO_LEFT, e->echo_right = ECHO_RIGHT, e->echo_back = ECHO_LEFT;
  e->echo_feedback = ECHO_FEEDBACK;
  e->route = ROUTE_ECHO;
  size_t total = CHORUS_LENGTH + echo_length;
  for (int i = 0; i < COMBS; ++i) {
    total += 2u * comb_lengths[i] + SPREAD;
  }
  for (int i = 0; i < ALLPASSES; ++i) {
    total += 2u * allpass_lengths[i] + SPREAD;
  }
  e->memory = (float*)host->alloc(total * sizeof(float), ZM_MEM_PSRAM);
  if (e->memory == NULL) {
    return 0;
  }
  memset(e->memory, 0, total * sizeof(float));
  e->reverb_idle = e->chorus_idle = e->echo_idle = IDLE_SILENT;   /* задержки пусты: молчат, пока не пошлют */
  /* 1.13: параметры как в 1.12 — до effects_setup (её зовёт сброс каналов при открытии). */
  e->reverb_feedback = REVERB_FEEDBACK, e->reverb_wet = REVERB_WET, e->reverb_lowpass = 0.0f;
  e->reverb_lowpass_z = 0.0f;
  e->chorus_base = CHORUS_BASE, e->chorus_depth = CHORUS_DEPTH, e->chorus_rate = CHORUS_RATE;
  e->chorus_level = CHORUS_LEVEL, e->chorus_feedback = 0.0f, e->chorus_to_reverb = 0.0f;
  e->reverb_tail = REVERB_IDLE, e->chorus_tail = CHORUS_IDLE;
  float* next = e->memory;
  for (int side = 0; side < 2; ++side) {
    for (int i = 0; i < COMBS; ++i) {
      e->comb[side][i].buffer = next;
      e->comb[side][i].length = (uint16_t)(comb_lengths[i] + side * SPREAD);
      next += e->comb[side][i].length;
    }
    for (int i = 0; i < ALLPASSES; ++i) {
      e->allpass[side][i].buffer = next;
      e->allpass[side][i].length = (uint16_t)(allpass_lengths[i] + side * SPREAD);
      next += e->allpass[side][i].length;
    }
  }
  e->chorus = next;
  next += CHORUS_LENGTH;
  e->echo = next;
  return 1;
}

/* Эффекты «псевдоассемблером» (с 1.8): линия задержки проходит весь кусок одним циклом —
 * указатель, конец линии и состояние в регистрах, полей структуры в цикле нет; кольцо режется
 * на отрезки до конца линии, внутри отрезка нет ни сравнений, ни переходов. До 1.8 каждая из
 * 24 линий Freeverb на каждом отсчёте читала и писала свои поля (буфер, индекс, длина,
 * store): около 20 команд на линию и отсчёт, эффекты стоили на плате 1460–2015 тактов на кадр
 * (03.11.2026). Арифметика та же, порядок сложения тот же: на ПК звук отсчёт в отсчёт. */

/* Отрезок до ближайшего конца линии: run — не больше него. */
#define LINE_RUN(run, p, end) \
  if ((uint32_t)((end) - (p)) < (run)) (run) = (uint32_t)((end) - (p))
_Static_assert(COMBS == 8 && ALLPASSES == 4, "comb4_block, allpass4x2_block: 8 combs, 4 allpasses");

/* Четыре гребёнки Freeverb одной стороны над куском: в каждую линию — in[i] + store * FEEDBACK,
 * sum[i] += их выходы по порядку (как в 1.7: ((sum + y0) + y1) + y2) + y3). Четыре цепочки
 * store независимы — задержки FPU перекрываются; сумма читается и пишется раз в отсчёт. */
static void comb4_block(comb_t* c, const float* in, float* sum, uint32_t frames, float feedback) {
  float* p0 = c[0].buffer + c[0].index;        /* a-регистры: места в линиях */
  float* p1 = c[1].buffer + c[1].index;
  float* p2 = c[2].buffer + c[2].index;
  float* p3 = c[3].buffer + c[3].index;
  float* const e0 = c[0].buffer + c[0].length;
  float* const e1 = c[1].buffer + c[1].length;
  float* const e2 = c[2].buffer + c[2].length;
  float* const e3 = c[3].buffer + c[3].length;
  float s0 = c[0].store, s1 = c[1].store, s2 = c[2].store, s3 = c[3].store;   /* f-регистры */
  const float keep = 1.0f - REVERB_DAMP, damp = REVERB_DAMP;   /* feedback — 1.13: по SysEx (effects_setup) */
  while (frames != 0) {
    uint32_t run = frames;
    LINE_RUN(run, p0, e0);
    LINE_RUN(run, p1, e1);
    LINE_RUN(run, p2, e2);
    LINE_RUN(run, p3, e3);
    frames -= run;
    do {
      const float x = *in++;
      const float y0 = *p0, y1 = *p1, y2 = *p2, y3 = *p3;
      s0 = y0 * keep + s0 * damp;
      s1 = y1 * keep + s1 * damp;
      s2 = y2 * keep + s2 * damp;
      s3 = y3 * keep + s3 * damp;
      *p0++ = x + s0 * feedback;
      *p1++ = x + s1 * feedback;
      *p2++ = x + s2 * feedback;
      *p3++ = x + s3 * feedback;
      float acc = *sum;
      acc += y0;
      acc += y1;
      acc += y2;
      acc += y3;
      *sum++ = acc;
    } while (--run != 0);
    if (p0 == e0) p0 = c[0].buffer;
    if (p1 == e1) p1 = c[1].buffer;
    if (p2 == e2) p2 = c[2].buffer;
    if (p3 == e3) p3 = c[3].buffer;
  }
  c[0].store = s0, c[1].store = s1, c[2].store = s2, c[3].store = s3;
  c[0].index = (uint16_t)(p0 - c[0].buffer);
  c[1].index = (uint16_t)(p1 - c[1].buffer);
  c[2].index = (uint16_t)(p2 - c[2].buffer);
  c[3].index = (uint16_t)(p3 - c[3].buffer);
}

/* Четыре фазовращателя Freeverb подряд над куском, на месте, обе стороны в одном цикле (две
 * независимые цепочки): в линию — x + задержанное / 2, дальше идёт задержанное − x. */
static void allpass4x2_block(allpass_t* l, allpass_t* r, float* left, float* right, uint32_t frames) {
  float* pl0 = l[0].buffer + l[0].index;
  float* pl1 = l[1].buffer + l[1].index;
  float* pl2 = l[2].buffer + l[2].index;
  float* pl3 = l[3].buffer + l[3].index;
  float* pr0 = r[0].buffer + r[0].index;
  float* pr1 = r[1].buffer + r[1].index;
  float* pr2 = r[2].buffer + r[2].index;
  float* pr3 = r[3].buffer + r[3].index;
  while (frames != 0) {
    uint32_t run = frames;
    LINE_RUN(run, pl0, l[0].buffer + l[0].length);
    LINE_RUN(run, pl1, l[1].buffer + l[1].length);
    LINE_RUN(run, pl2, l[2].buffer + l[2].length);
    LINE_RUN(run, pl3, l[3].buffer + l[3].length);
    LINE_RUN(run, pr0, r[0].buffer + r[0].length);
    LINE_RUN(run, pr1, r[1].buffer + r[1].length);
    LINE_RUN(run, pr2, r[2].buffer + r[2].length);
    LINE_RUN(run, pr3, r[3].buffer + r[3].length);
    frames -= run;
    do {
      float xl = *left, xr = *right, dl, dr;
      dl = *pl0; dr = *pr0; *pl0++ = xl + dl * 0.5f; *pr0++ = xr + dr * 0.5f; xl = dl - xl; xr = dr - xr;
      dl = *pl1; dr = *pr1; *pl1++ = xl + dl * 0.5f; *pr1++ = xr + dr * 0.5f; xl = dl - xl; xr = dr - xr;
      dl = *pl2; dr = *pr2; *pl2++ = xl + dl * 0.5f; *pr2++ = xr + dr * 0.5f; xl = dl - xl; xr = dr - xr;
      dl = *pl3; dr = *pr3; *pl3++ = xl + dl * 0.5f; *pr3++ = xr + dr * 0.5f; xl = dl - xl; xr = dr - xr;
      *left++ = xl;
      *right++ = xr;
    } while (--run != 0);
    if (pl0 == l[0].buffer + l[0].length) pl0 = l[0].buffer;
    if (pl1 == l[1].buffer + l[1].length) pl1 = l[1].buffer;
    if (pl2 == l[2].buffer + l[2].length) pl2 = l[2].buffer;
    if (pl3 == l[3].buffer + l[3].length) pl3 = l[3].buffer;
    if (pr0 == r[0].buffer + r[0].length) pr0 = r[0].buffer;
    if (pr1 == r[1].buffer + r[1].length) pr1 = r[1].buffer;
    if (pr2 == r[2].buffer + r[2].length) pr2 = r[2].buffer;
    if (pr3 == r[3].buffer + r[3].length) pr3 = r[3].buffer;
  }
  l[0].index = (uint16_t)(pl0 - l[0].buffer);
  l[1].index = (uint16_t)(pl1 - l[1].buffer);
  l[2].index = (uint16_t)(pl2 - l[2].buffer);
  l[3].index = (uint16_t)(pl3 - l[3].buffer);
  r[0].index = (uint16_t)(pr0 - r[0].buffer);
  r[1].index = (uint16_t)(pr1 - r[1].buffer);
  r[2].index = (uint16_t)(pr2 - r[2].buffer);
  r[3].index = (uint16_t)(pr3 - r[3].buffer);
}

/* Отсчёт хоруса с дробным отставанием delay (линейно между соседями); длина — степень двойки. */
static inline float chorus_tap(const float* line, uint32_t index, float delay) {
  float position = (float)index - delay;
  if (position < 0.0f) {
    position += (float)CHORUS_LENGTH;
  }
  /* 1.10: position чуть меньше нуля (−0,0001) после «+ CHORUS_LENGTH» во float округляется ровно до
   * CHORUS_LENGTH — это то же место, что 0 (линия — кольцо): без «& » читался отсчёт за линией. */
  const uint32_t a = (uint32_t)position & (CHORUS_LENGTH - 1);
  const float t = position - (float)(uint32_t)position;
  const uint32_t b = (a + 1) & (CHORUS_LENGTH - 1);
  return line[a] + (line[b] - line[a]) * t;
}

/* Шина молчит весь кусок. */
static int bus_silent(const float* bus, uint32_t frames) {
  for (uint32_t i = 0; i < frames; ++i) {
    if (bus[i] != 0.0f) {
      return 0;
    }
  }
  return 1;
}

/* Считать ли эффект в этом куске: посылы есть — да; молчит дольше tail — нет, а на
 * переходе его задержки line (length отсчётов) обнуляются (хвост уже тише -60 дБ),
 * и он вернётся с чистого. 1.13: уснувший эффект помечен IDLE_SILENT (прежде счётчик просто
 * оставался ≥ tail): хвост теперь меняется по SysEx. Стал короче уже прошедшей тишины — переход
 * на ближайшем тихом куске; стал длиннее — спящий эффект так и спит. */
static int effect_needed(uint32_t* idle, const float* bus, uint32_t frames, uint32_t tail,
                         float* line, size_t length) {
  if (!bus_silent(bus, frames)) {
    *idle = 0;
    return 1;
  }
  if (*idle == IDLE_SILENT) {
    return 0;
  }
  *idle += frames;
  if (*idle >= tail) {
    memset(line, 0, length * sizeof(float));
    *idle = IDLE_SILENT;
    return 0;
  }
  return 1;
}

/* Реверберация куска (1.13 — отдельной функцией, параметры — effects_setup): вход куска через предфильтр
 * (если задан), 8 гребёнок на сторону — сумма, 4 фазовращателя — на месте, к out — с громкостью reverb_wet.
 * Буферы куска — на стеке задачи (внутренняя память), не в PSRAM. */
static void reverb_stage(effects_t* e, float* reverb, float* out, uint32_t frames) {
  if (e->reverb_wet == 0.0f) {
    /* Выключена (XG No Effect, уровень 0): шина молчит — хвост дозвучит в нулевую громкость, и эффект уснёт. */
    memset(reverb, 0, frames * sizeof(float));
  }
  if (effect_needed(&e->reverb_idle, reverb, frames, e->reverb_tail, e->memory,
                    (size_t)(e->chorus - e->memory))) {
    const uint32_t start = cycle_count();
    const float wet = e->reverb_wet, feedback = e->reverb_feedback, lowpass = e->reverb_lowpass;
    float in[BLOCK], left[BLOCK], right[BLOCK];
    for (uint32_t done = 0; done < frames;) {
      const uint32_t n = frames - done < BLOCK ? frames - done : BLOCK;
      for (uint32_t i = 0; i < n; ++i) {
        in[i] = reverb[done + i] * REVERB_GAIN;
        left[i] = 0.0f;
        right[i] = 0.0f;
      }
      if (lowpass != 0.0f) {
        /* Предфильтр GS (40 01 32, 1..7): однополюсный срез высоких на входе, z += a · (x − z). */
        float z = e->reverb_lowpass_z;
        for (uint32_t i = 0; i < n; ++i) {
          z += lowpass * (in[i] - z);
          in[i] = z;
        }
        e->reverb_lowpass_z = z;
      }
      comb4_block(&e->comb[0][0], in, left, n, feedback);
      comb4_block(&e->comb[0][4], in, left, n, feedback);
      comb4_block(&e->comb[1][0], in, right, n, feedback);
      comb4_block(&e->comb[1][4], in, right, n, feedback);
      allpass4x2_block(e->allpass[0], e->allpass[1], left, right, n);
      float* o = out + 2 * done;
      for (uint32_t i = 0; i < n; ++i) {
        o[0] += left[i] * wet;
        o[1] += right[i] * wet;
        o += 2;
      }
      done += n;
    }
    e->cycles_reverb += cycle_count() - start;
    e->frames_reverb += frames;
  } else {
    for (int k = 0; k < COMBS; ++k) {
      e->comb[0][k].store = e->comb[1][k].store = 0.0f;
    }
    e->reverb_lowpass_z = 0.0f;
  }
}

/* Хорус куска: треугольное качание (дёшево), правая отводка — на четверть периода позже. Линия, место и
 * фаза — в регистрах на весь кусок. 1.13: задержка, размах, частота и громкость — effects_setup; с обратной
 * связью или посылом в реверберацию (reverb не NULL) — второй цикл, без них — цикл 1.12. */
static void chorus_stage(effects_t* e, float* chorus, float* out, uint32_t frames, float* reverb) {
  if (e->chorus_level == 0.0f) {
    memset(chorus, 0, frames * sizeof(float));   /* выключен (XG No Effect, уровень 0) */
  }
  if (!effect_needed(&e->chorus_idle, chorus, frames, e->chorus_tail, e->chorus, CHORUS_LENGTH)) {
    return;
  }
  const uint32_t start = cycle_count();
  float* const line = e->chorus;
  uint32_t index = e->chorus_index;
  float p = e->chorus_phase;
  const float base = e->chorus_base, depth = e->chorus_depth, rate = e->chorus_rate, level = e->chorus_level;
  const float feedback = e->chorus_feedback;
  float* o = out;
  if (feedback == 0.0f && reverb == NULL) {
    for (uint32_t i = 0; i < frames; ++i) {
      line[index] = chorus[i];
      const float lfo_left = 4.0f * (p < 0.5f ? p : 1.0f - p) - 1.0f;
      const float q = p + 0.25f < 1.0f ? p + 0.25f : p - 0.75f;
      const float lfo_right = 4.0f * (q < 0.5f ? q : 1.0f - q) - 1.0f;
      o[0] += chorus_tap(line, index, base + depth * lfo_left) * level;
      o[1] += chorus_tap(line, index, base + depth * lfo_right) * level;
      o += 2;
      p = p + rate < 1.0f ? p + rate : p + rate - 1.0f;
      index = (index + 1) & (CHORUS_LENGTH - 1);
    }
  } else {
    /* Отводки читаются до записи: задержка не короче 2 кадров (effects_setup), текущее место им не нужно.
     * В линию — вход и среднее отводок с обратной связью; в реверберацию — их среднее с громкостью хоруса. */
    const float send = 0.5f * level * e->chorus_to_reverb, back = 0.5f * feedback;
    for (uint32_t i = 0; i < frames; ++i) {
      const float lfo_left = 4.0f * (p < 0.5f ? p : 1.0f - p) - 1.0f;
      const float q = p + 0.25f < 1.0f ? p + 0.25f : p - 0.75f;
      const float lfo_right = 4.0f * (q < 0.5f ? q : 1.0f - q) - 1.0f;
      const float tap_left = chorus_tap(line, index, base + depth * lfo_left);
      const float tap_right = chorus_tap(line, index, base + depth * lfo_right);
      line[index] = chorus[i] + (tap_left + tap_right) * back;
      o[0] += tap_left * level;
      o[1] += tap_right * level;
      if (reverb != NULL) {
        reverb[i] += (tap_left + tap_right) * send;
      }
      o += 2;
      p = p + rate < 1.0f ? p + rate : p + rate - 1.0f;
      index = (index + 1) & (CHORUS_LENGTH - 1);
    }
  }
  e->chorus_index = index;
  e->chorus_phase = p;
  e->cycles_chorus += cycle_count() - start;
  e->frames_chorus += frames;
}

/* Шины посылов куска — через эффекты, прибавить к out (стерео). Шины лежат
 * подряд с шагом frames: так их кладёт tsf_render_float_sends. */
static void effects_process(effects_t* e, float* sends, float* out, uint32_t frames) {
  float* const reverb = sends;
  float* const chorus = sends + frames;
  float* const echo = sends + 2 * frames;
  /* 1.12: посыл CC94 — не в эхо (XG Variation — реверберация или хорус, вставка, сброс GM): шина эха
   * прибавляется к их шине или пропадает и сама молчит. */
  if (e->route != ROUTE_ECHO) {
    float* const into = e->route == ROUTE_REVERB ? reverb : (e->route == ROUTE_CHORUS ? chorus : NULL);
    for (uint32_t i = 0; i < frames; ++i) {
      if (into != NULL) {
        into[i] += echo[i];
      }
      echo[i] = 0.0f;
    }
  }
  /* 1.13: хорус шлёт в реверберацию (SysEx GS 40 01 3F, XG 02 01 2E) — он считается первым, и его выход
   * успевает в шину реверберации этого же куска. Без посыла — порядок 1.12. */
  if (e->chorus_to_reverb != 0.0f) {
    chorus_stage(e, chorus, out, frames, reverb);
    reverb_stage(e, reverb, out, frames);
  } else {
    reverb_stage(e, reverb, out, frames);
    chorus_stage(e, chorus, out, frames, NULL);
  }
  if (effect_needed(&e->echo_idle, echo, frames, ECHO_IDLE, e->echo, e->echo_length)) {
    /* Эхо: четыре указателя в линии (запись, отводки слева, справа и обратной связи) идут вместе,
     * каждый перескакивает в начало на своём конце; затухание высоких — в регистре. Времена и
     * обратная связь — e->echo_* (1.12: у XG — из SysEx Variation). */
    const uint32_t start = cycle_count();
    const uint32_t length = e->echo_length, at = e->echo_index;
    float* const base = e->echo;
    float* const end = base + length;
    float* w = base + at;
    const float* tl = at >= e->echo_left ? w - e->echo_left : w + (length - e->echo_left);
    const float* tr = at >= e->echo_right ? w - e->echo_right : w + (length - e->echo_right);
    const float* tb = at >= e->echo_back ? w - e->echo_back : w + (length - e->echo_back);
    const float feedback = e->echo_feedback;
    float low = e->echo_low;
    float* o = out;
    for (uint32_t i = 0; i < frames; ++i) {
      const float tap_left = *tl;
      const float tap_right = *tr;
      low += 0.4f * (*tb - low);
      *w = echo[i] + low * feedback;
      o[0] += tap_left * ECHO_LEVEL;
      o[1] += tap_right * ECHO_LEVEL;
      o += 2;
      if (++w == end) w = base;
      if (++tl == end) tl = base;
      if (++tr == end) tr = base;
      if (++tb == end) tb = base;
    }
    e->echo_index = (uint32_t)(w - base);
    e->echo_low = low;
    e->cycles_echo += cycle_count() - start;
    e->frames_echo += frames;
  } else {
    e->echo_low = 0.0f;
  }
}

/* Работа помощника (ядро 1): эффекты прошлого куска (job_sends → job_wet) и голоса
 * [0, job_last) этого (→ job_dry и job_voice_sends). */
static void voices_job(void* arg) {
  midi_t* m = (midi_t*)arg;
  const uint32_t start = cycle_count();
  if (m->job_effects_frames != 0) {
    memset(m->job_wet, 0, 2 * m->job_effects_frames * sizeof(float));
    effects_process(&m->effects, m->job_sends, m->job_wet, m->job_effects_frames);
  }
  const uint32_t middle = cycle_count();
  memset(m->job_voice_sends, 0, 3 * m->job_frames * sizeof(float));
  tsf_render_float_sends_range_prof(m->synth, m->job_dry, m->job_voice_sends, (int)m->job_frames, 0,
                                    m->job_last, &m->prof1, m->scratch + TSF_SCRATCH_FLOATS);
  const uint32_t end = cycle_count();
  m->cycles_effects += middle - start;
  m->cycles_core1 += end - middle;
  m->job_cycles = end - start;
}

/* Кусок out (frames кадров) на двух ядрах: помощнику — эффекты прошлого куска (его
 * шины в sends) и первые split_voices звучащих голосов, ядру 0 — остальные голоса.
 * События куска уже применены, и пока работают оба ядра, голоса никто не трогает.
 * Эффекты прошлого куска ложатся в этот. */
static void split_block(midi_t* m, float* out, uint32_t frames) {
  const int active = tsf_active_voice_count(m->synth);
  if (m->split_voices > active) {
    m->split_voices = active;
  }
  m->job_last = tsf_voice_split(m->synth, m->split_voices);
  m->job_frames = frames;
  m->job_effects_frames = m->sends_frames;
  memcpy(m->job_sends, m->sends, 3 * m->sends_frames * sizeof(float));
  const int started = host->worker_start(voices_job, m) == ZM_OK;
  const uint32_t start = cycle_count();
  memset(m->sends, 0, 3 * frames * sizeof(float));
  tsf_render_float_sends_range_prof(m->synth, out, m->sends, (int)frames, m->job_last,
                                    tsf_voice_slots(m->synth), &m->prof0, m->scratch);
  const uint32_t own = cycle_count() - start;
  if (started) {
    const uint32_t wait = cycle_count();
    host->worker_wait();
    m->cycles_wait += cycle_count() - wait;
  } else {
    voices_job(m);                             /* помощник занят (не должен): всё здесь */
  }
  for (uint32_t i = 0; i < 2 * frames; ++i) {
    out[i] += m->job_dry[i];
  }
  for (uint32_t i = 0; i < 3 * frames; ++i) {
    m->sends[i] += m->job_voice_sends[i];
  }
  m->sends_frames = frames;
  memcpy(m->carry + 2 * m->carry_frames, m->job_wet, 2 * m->job_effects_frames * sizeof(float));
  m->carry_frames += m->job_effects_frames;
  const uint32_t take = m->carry_frames < frames ? m->carry_frames : frames;
  for (uint32_t i = 0; i < 2 * take; ++i) {
    out[i] += m->carry[i];
  }
  m->carry_frames -= take;
  memmove(m->carry, m->carry + 2 * take, 2 * m->carry_frames * sizeof(float));
  m->voices_core1 += (uint32_t)m->split_voices;
  m->blocks_split++;
  /* Граница на следующий кусок: у ядра 0 тактов больше — помощнику голосом больше,
   * меньше — голосом меньше. Без счётчика тактов (стенд на ПК) — пополам. */
  if (own == 0 && m->job_cycles == 0) {
    m->split_voices = active / 2;
  } else if (own > m->job_cycles) {
    if (m->split_voices < active) {
      m->split_voices++;
    }
  } else if (m->split_voices > 0) {
    m->split_voices--;
  }
}

/* Хвосты эффектов — в тишину (перемотка): иначе прежнее место звучит дальше. */
static void effects_clear(effects_t* e) {
  size_t total = CHORUS_LENGTH + e->echo_length;
  for (int i = 0; i < COMBS; ++i) {
    total += 2u * comb_lengths[i] + SPREAD;
    e->comb[0][i].store = e->comb[1][i].store = 0.0f;
  }
  for (int i = 0; i < ALLPASSES; ++i) {
    total += 2u * allpass_lengths[i] + SPREAD;
  }
  memset(e->memory, 0, total * sizeof(float));
  e->echo_low = 0.0f;
  e->reverb_lowpass_z = 0.0f;
  e->reverb_idle = e->chorus_idle = e->echo_idle = IDLE_SILENT;
}

/* Ударный ли канал: GS — назначение партии (SysEx Use for Rhythm Part, по умолчанию канал
 * 9); XG — банк 127 или 126 (наборы ударных и эффектов), без банка — режим партии (SysEx Part Mode,
 * 1.12; по умолчанию ударная — только партия канала 9); GM2 — банк 120 (121 — мелодический), иначе
 * канал 9; GM — канал 9. */
static int is_drum(const midi_t* m, int channel) {
  const uint8_t msb = m->msb[channel];
  switch (m->mode) {
    case MODE_GS:
      return m->gs_drum[channel] != 0;
    case MODE_XG:
      return msb == 127 || msb == 126 || (msb == 0 && m->xg_drum[channel] != 0);
    case MODE_GM2:
      return msb == 120 || (channel == DRUMS && msb != 121);
    default:
      return channel == DRUMS;
  }
}

/* Общая настройка — мелодическим партиям (ударные не настраиваются). */
static void apply_tuning(midi_t* m, int channel) {
  tsf_channel_set_master_tuning(m->synth, channel,
                                is_drum(m, channel) ? 0.0f : m->master_coarse + m->master_fine);
}

/* Пресет канала по программе и банку; нет такого — канал молчит (TSF), в журнал — один раз
 * на банк и программу. */
static void set_program(midi_t* m, int channel) {
  const int drum = is_drum(m, channel);
  if (!tsf_channel_set_presetnumber(m->synth, channel, m->program[channel], drum)) {
    const unsigned bank = (unsigned)tsf_channel_get_preset_bank(m->synth, channel);
    const uint16_t key = (uint16_t)((drum ? 0x8000u : 0u) | ((bank & 0xFFu) << 7) | m->program[channel]);
    int known = 0;
    for (int i = 0; i < m->missing_count; ++i) {
      known |= m->missing[i] == key;
    }
    if (!known && m->missing_count < MISSING_LOGGED) {
      m->missing[m->missing_count++] = key;
      host->log("midi: no %s preset bank %u program %u in " BANK ": channel %d is silent",
                drum ? "drum" : "melodic", bank, (unsigned)m->program[channel], channel + 1);
    }
  }
  apply_tuning(m, channel);
}

/* Каналы — как после сброса (начало песни, SysEx GM/GM2/GS/XG): программа 0, контроллеры
 * по умолчанию, ударный — канал 9; общие громкость и настройка — исходные. Голоса гаснут
 * быстро. */
static void variation_route(midi_t* m);
static void fx_reset(midi_t* m, int mode);

static void reset_channels(midi_t* m, int mode) {
  tsf_reset(m->synth);
  m->mode = (uint8_t)mode;
  m->gm_reset = 0;
  m->xg_var_type = 5;                             /* XG по умолчанию: Delay L,C,R вставкой — CC94 молчит */
  m->xg_var_connect = 0;
  memset(m->xg_var_param, 0, sizeof(m->xg_var_param));
  m->key_shift = 0;
  m->master_coarse = m->master_fine = 0.0f;
  m->master_target = 1.0f;
  for (int channel = 0; channel < CHANNELS; ++channel) {
    m->msb[channel] = 0;
    m->program[channel] = 0;
    m->gs_drum[channel] = (uint8_t)(channel == DRUMS);
    m->xg_drum[channel] = (uint8_t)(channel == DRUMS);
    set_program(m, channel);
  }
  variation_route(m);
  fx_reset(m, mode);                              /* 1.13: реверберация и хорус — режима по умолчанию */
}

/* Куда идёт посыл CC94 и с какими временами эхо (1.12). GS и без сброса — эхо 300/200 мс, как прежде;
 * после сброса GM/GM2 — никуда; XG — по Variation: вставка — никуда; системная задержка — эхо, времена
 * и обратная связь из параметров (0 — не задан: как у GS); ревербератор — в реверберацию, хорус — в
 * хорус; прочие эффекты (усилитель, фейзер, эквалайзер…) MIDI.ELF не умеет — никуда. Параметры по
 * типам (XG): Delay L,C,R — 1 левая, 2 правая, 4 обратной связи, 5 её уровень; Delay L,R — 1, 2, 3, 5;
 * Echo — 1 левая, 3 правая, обратная связь от левой с уровнем 2; Cross Delay — 1, 2, уровень 3. Уровень
 * обратной связи 1..127 — от −63 до +63 (64 — ноль), из 64. */
static void variation_route(midi_t* m) {
  effects_t* const e = &m->effects;
  e->echo_left = ECHO_LEFT, e->echo_right = ECHO_RIGHT, e->echo_back = ECHO_LEFT;
  e->echo_feedback = ECHO_FEEDBACK;
  if (m->gm_reset) {
    e->route = ROUTE_NONE;
    return;
  }
  if (m->mode != MODE_XG) {
    e->route = ROUTE_ECHO;
    return;
  }
  const uint8_t type = m->xg_var_type;
  if (!m->xg_var_connect) {
    e->route = ROUTE_NONE;
  } else if (type >= 5 && type <= 8) {
    static const uint8_t left[4] = {1, 1, 1, 1}, right[4] = {2, 2, 3, 2}, back[4] = {4, 3, 1, 1}, level[4] = {5, 5, 2, 3};
    const uint16_t* p = m->xg_var_param;
    const int k = type - 5;
    const uint32_t limit = e->echo_length > 1 ? e->echo_length - 1 : 1;
    #define ECHO_TAP(n, fallback) (p[(n) - 1] != 0 ? (uint32_t)p[(n) - 1] * (RATE / 10) / 1000 : (fallback))
    uint32_t l = ECHO_TAP(left[k], ECHO_LEFT), r = ECHO_TAP(right[k], ECHO_RIGHT), b = ECHO_TAP(back[k], l);
    #undef ECHO_TAP
    e->echo_left = l == 0 ? 1 : (l < limit ? l : limit);
    e->echo_right = r == 0 ? 1 : (r < limit ? r : limit);
    e->echo_back = b == 0 ? 1 : (b < limit ? b : limit);
    const uint16_t fb = p[level[k] - 1];
    if (fb != 0) {
      const float f = ((float)(fb & 0x7F) - 64.0f) / 64.0f;
      e->echo_feedback = f > 0.9f ? 0.9f : (f < -0.9f ? -0.9f : f);
    }
    e->route = ROUTE_ECHO;
  } else if ((type >= 1 && type <= 4) || (type >= 9 && type <= 0x13)) {
    e->route = ROUTE_REVERB;                        /* Hall, Room, Stage, Plate, ER, Gate, White Room… */
  } else if (type >= 0x41 && type <= 0x44) {
    e->route = ROUTE_CHORUS;                        /* Chorus, Celeste, Flanger, Symphonic */
  } else {
    e->route = ROUTE_NONE;
  }
}

/* --- реверберация и хорус по SysEx GS и XG (1.13) ----------------------------------------------------------
 * Реверберация MIDI.ELF — Freeverb, хорус — одна линия с двумя качающимися отводками; у Roland и Yamaha
 * алгоритмы другие и не изданы. Поэтому параметр SysEx переводится в физическую величину (секунды хвоста,
 * герцы и миллисекунды качания, доля обратной связи) по таблицам ниже, и эффект меняется в том же
 * ОТНОШЕНИИ к эффекту режима по умолчанию, что и у оригинала. Пример: GS Room 1 (время 80) — 2,568 · 0,517 =
 * 1,327 с, Hall 2 по умолчанию (время 64) — 1,819 с: хвост станет 0,73 нынешнего (1,327 / 1,819).
 * Поэтому без SysEx эффектов и с явными значениями по умолчанию эффекты те же, что в 1.12, до отсчёта.
 *
 * Откуда числа. XG: время реверберации (Table#4), частота (Table#1) и задержка (Table#2) хоруса — справочник
 * Yamaha SW1000XG Data List; время Canyon (12,0 с) и Basement (0,6 с) — руководство MU80; шкала уровней
 * (64 — 0 дБ, 127 — +6 дБ) — MU80 Sound List. GS: адреса и значения по умолчанию — руководство SC-88 Pro.
 * Чего Roland и Yamaha не издали (время GS в секундах, влияние «характера», макросы, параметры типов хоруса
 * XG, перевод типов реверберации XG в типы GS, частота и глубина хоруса GS) — из TiMidity++ (tables.c,
 * reverb.c, readmidi.c); его макросы по умолчанию совпадают с руководством Roland. */

/* Значения адресов GS 40 01 30..3F в m->gs_fx: реверберация — макрос, характер, предфильтр, уровень, время,
 * обратная связь задержки, (36 нет), предзадержка; хорус — макрос, предфильтр, уровень, обратная связь,
 * задержка, частота, глубина, посыл в реверберацию. Действуют у реверберации характер, предфильтр, уровень
 * и время; у хоруса — всё, кроме предфильтра. Задержки «характеров» 6 и 7 (Delay, Panning Delay) MIDI.ELF
 * не умеет — они звучат реверберацией. */
enum { GS_REV_MACRO, GS_REV_CHAR, GS_REV_LPF, GS_REV_LEVEL, GS_REV_TIME, GS_REV_FB, GS_REV_36, GS_REV_PREDELAY,
       GS_CHO_MACRO, GS_CHO_LPF, GS_CHO_LEVEL, GS_CHO_FB, GS_CHO_DELAY, GS_CHO_RATE, GS_CHO_DEPTH, GS_CHO_REVERB };
#define FX_LOGS 8                /* записей об эффектах в журнал за песню — не больше */

/* Время реверберации GS (40 01 34) в секундах — TiMidity++ (reverb_time_table). */
static const float gs_reverb_seconds[128] = {
  0.410349f, 0.440872f, 0.468882f, 0.494640f, 0.518394f, 0.540373f, 0.560793f, 0.579854f,
  0.597743f, 0.614635f, 0.630688f, 0.646053f, 0.660866f, 0.675251f, 0.689325f, 0.703192f,
  0.716947f, 0.730676f, 0.744456f, 0.758358f, 0.772441f, 0.786761f, 0.801365f, 0.816293f,
  0.831583f, 0.847262f, 0.863356f, 0.879886f, 0.896866f, 0.914308f, 0.932223f, 0.950614f,
  0.969484f, 0.988835f, 1.008663f, 1.028967f, 1.049741f, 1.070980f, 1.092677f, 1.114826f,
  1.137419f, 1.160450f, 1.183914f, 1.207803f, 1.232115f, 1.256845f, 1.281992f, 1.307556f,
  1.333540f, 1.359947f, 1.386784f, 1.414061f, 1.441788f, 1.469982f, 1.498661f, 1.527845f,
  1.557561f, 1.587836f, 1.618703f, 1.650199f, 1.682363f, 1.715240f, 1.748879f, 1.783333f,
  1.818659f, 1.854921f, 1.892183f, 1.930517f, 1.970001f, 2.010713f, 2.052741f, 2.096173f,
  2.141107f, 2.187641f, 2.235880f, 2.285935f, 2.337920f, 2.391955f, 2.448163f, 2.506674f,
  2.567622f, 2.631144f, 2.697384f, 2.766490f, 2.838612f, 2.913907f, 2.992536f, 3.074662f,
  3.160454f, 3.250085f, 3.343730f, 3.441570f, 3.543786f, 3.650566f, 3.762098f, 3.878575f,
  4.000192f, 4.127146f, 4.259638f, 4.397868f, 4.542042f, 4.692364f, 4.849041f, 5.012281f,
  5.182294f, 5.359289f, 5.543476f, 5.735064f, 5.934264f, 6.141286f, 6.356336f, 6.356336f,
  6.356336f, 6.356336f, 6.356336f, 6.356336f, 6.356336f, 6.356336f, 6.356336f, 6.356336f,
  6.356336f, 6.356336f, 6.356336f, 6.356336f, 6.356336f, 6.356336f, 6.356336f, 6.356336f,
};
/* «Характер» GS (Room 1, Room 2, Room 3, Hall 1, Hall 2, Plate, Delay, Panning Delay): множители времени и
 * уровня — TiMidity++ (gs_revchar_to_rt, gs_revchar_to_level). */
static const float gs_char_time[8] = {0.516850262f, 1.004226004f, 0.691046825f, 0.893006004f,
                                      1.0f, 0.538476488f, 1.0f, 1.0f};
static const float gs_char_level[8] = {0.744025605f, 1.224309745f, 0.858592403f, 1.0471802f,
                                       1.0f, 0.865335496f, 1.0f, 1.0f};
/* Макросы реверберации GS (40 01 30, 0..7): характер, предфильтр, уровень, время, обратная связь, предзадержка. */
static const uint8_t gs_reverb_macro[8][6] = {
  {0, 3, 64, 80, 0, 0}, {1, 4, 64, 56, 0, 0}, {2, 0, 64, 64, 0, 0}, {3, 4, 64, 72, 0, 0},
  {4, 0, 64, 64, 0, 0}, {5, 0, 64, 88, 0, 0}, {6, 0, 64, 32, 40, 0}, {7, 0, 64, 64, 32, 0},
};
/* Макросы хоруса GS (40 01 38, 0..7: Chorus 1–4, Feedback Chorus, Flanger, Short Delay, Short Delay FB):
 * предфильтр, уровень, обратная связь, задержка, частота, глубина, посыл в реверберацию. */
static const uint8_t gs_chorus_macro[8][7] = {
  {0, 64, 0, 112, 3, 5, 0}, {0, 64, 5, 80, 9, 19, 0}, {0, 64, 8, 80, 3, 19, 0}, {0, 64, 16, 64, 9, 16, 0},
  {0, 64, 64, 127, 2, 24, 0}, {0, 64, 112, 127, 1, 5, 0}, {0, 64, 0, 127, 0, 127, 0}, {0, 64, 80, 127, 0, 127, 0},
};
/* XG: время реверберации (02 01 02, 0..69) в секундах — Table#4. */
static const float xg_reverb_seconds[70] = {
  0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f, 1.0f, 1.1f, 1.2f, 1.3f, 1.4f,
  1.5f, 1.6f, 1.7f, 1.8f, 1.9f, 2.0f, 2.1f, 2.2f, 2.3f, 2.4f, 2.5f, 2.6f,
  2.7f, 2.8f, 2.9f, 3.0f, 3.1f, 3.2f, 3.3f, 3.4f, 3.5f, 3.6f, 3.7f, 3.8f,
  3.9f, 4.0f, 4.1f, 4.2f, 4.3f, 4.4f, 4.5f, 4.6f, 4.7f, 4.8f, 4.9f, 5.0f,
  5.5f, 6.0f, 6.5f, 7.0f, 7.5f, 8.0f, 8.5f, 9.0f, 9.5f, 10.0f, 11.0f, 12.0f,
  13.0f, 14.0f, 15.0f, 16.0f, 17.0f, 18.0f, 19.0f, 20.0f, 25.0f, 30.0f,
};
/* XG: частота качания хоруса (02 01 22, 0..127), Гц — Table#1. */
static const float xg_lfo_hz[128] = {
  0.00f, 0.08f, 0.08f, 0.16f, 0.16f, 0.25f, 0.25f, 0.33f, 0.33f, 0.42f, 0.42f, 0.50f, 0.50f, 0.58f, 0.58f, 0.67f,
  0.67f, 0.75f, 0.75f, 0.84f, 0.84f, 0.92f, 0.92f, 1.00f, 1.00f, 1.09f, 1.09f, 1.17f, 1.17f, 1.26f, 1.26f, 1.34f,
  1.34f, 1.43f, 1.43f, 1.51f, 1.51f, 1.59f, 1.59f, 1.68f, 1.68f, 1.76f, 1.76f, 1.85f, 1.85f, 1.93f, 1.93f, 2.01f,
  2.01f, 2.10f, 2.10f, 2.18f, 2.18f, 2.27f, 2.27f, 2.35f, 2.35f, 2.43f, 2.43f, 2.52f, 2.52f, 2.60f, 2.60f, 2.69f,
  2.69f, 2.77f, 2.86f, 2.94f, 3.02f, 3.11f, 3.19f, 3.28f, 3.36f, 3.44f, 3.53f, 3.61f, 3.70f, 3.86f, 4.03f, 4.20f,
  4.37f, 4.54f, 4.71f, 4.87f, 5.04f, 5.21f, 5.38f, 5.55f, 5.72f, 6.05f, 6.39f, 6.72f, 7.06f, 7.40f, 7.73f, 8.07f,
  8.41f, 8.74f, 9.08f, 9.42f, 9.75f, 10.0f, 10.7f, 11.4f, 12.1f, 12.7f, 13.4f, 14.1f, 14.8f, 15.4f, 16.1f, 16.8f,
  17.4f, 18.1f, 19.5f, 20.8f, 22.2f, 23.5f, 24.8f, 26.2f, 27.5f, 28.9f, 30.2f, 31.6f, 32.9f, 34.3f, 37.0f, 39.7f,
};
/* XG: задержка хоруса (02 01 25) 100..127, мс — Table#2; 0..99 — по 0,1 мс. */
static const float xg_delay_high[28] = {
  10.0f, 11.1f, 12.2f, 13.3f, 14.4f, 15.5f, 17.1f, 18.6f, 20.2f, 21.8f, 23.3f, 24.9f, 26.5f, 28.0f,
  29.6f, 31.2f, 32.8f, 34.3f, 35.9f, 37.5f, 39.0f, 40.6f, 42.2f, 43.7f, 45.3f, 46.9f, 48.4f, 50.0f,
};
/* Типы хоруса XG: MSB, LSB и параметры 1..4 по умолчанию (частота, глубина, обратная связь, задержка) —
 * TiMidity++ (effect_parameter_xg). */
static const struct { uint8_t msb, lsb, p[4]; } xg_chorus_types[] = {
  {0x41, 0x00, {6, 54, 77, 106}},  {0x41, 0x01, {8, 63, 64, 30}},   {0x41, 0x02, {4, 44, 64, 110}},  /* Chorus 1–3 */
  {0x41, 0x03, {9, 10, 64, 109}},  {0x41, 0x04, {28, 34, 67, 105}}, {0x41, 0x05, {9, 34, 69, 105}},  /* GM Chorus 1–3 */
  {0x41, 0x06, {26, 29, 75, 102}}, {0x41, 0x07, {6, 43, 107, 111}}, {0x41, 0x08, {9, 32, 69, 104}},  /* GM 4, FB, Chorus 4 */
  {0x42, 0x00, {12, 32, 64, 0}},   {0x42, 0x01, {28, 18, 90, 2}},   {0x42, 0x02, {4, 63, 44, 2}},    /* Celeste 1–3 */
  {0x42, 0x08, {8, 29, 64, 0}},                                                                       /* Celeste 4 */
  {0x43, 0x00, {14, 14, 104, 2}},  {0x43, 0x01, {32, 17, 26, 2}},   {0x43, 0x07, {3, 21, 120, 1}},   /* Flanger 1, 2, GM */
  {0x43, 0x08, {4, 109, 109, 2}},  {0x44, 0x00, {12, 25, 64, 0}},                                     /* Flanger 3, Symphonic */
};

/* Задержка хоруса XG (Table#2), мс. */
static float xg_delay_ms(uint8_t value) {
  return value < 100 ? (float)value * 0.1f : xg_delay_high[(value > 127 ? 127 : value) - 100];
}

/* Задержка хоруса GS, мс — TiMidity++ (chorus_delay_time_table): 0..99 — по 10/127 мс, 100..127 — от 10 до 25 мс. */
static float gs_delay_ms(uint8_t value) {
  return value < 100 ? (float)value * (10.0f / 127.0f) : 10.0f + (float)(value - 100) * (15.0f / 27.0f);
}

/* Тип реверберации XG → макрос GS (как TiMidity++, set_xg_reverb_type): Hall, Stage → Hall 1 (LSB 1 — Hall 2),
 * Room → Room 1–3, Plate → Plate, White Room и Tunnel → Hall 2; 8 и 9 — Canyon и Basement со своим временем
 * (MU80). LSB, которого нет у типа, — базовый тип (так у Yamaha; в архиве Hall с LSB 10..12 — у 5 тыс.
 * файлов). −1 — No Effect (MSB 00, 05..0F, 14 и выше). */
static int xg_reverb_macro(uint8_t msb, uint8_t lsb) {
  switch (msb) {
    case 0x01: case 0x03: return lsb == 1 ? 4 : 3;
    case 0x02: return lsb == 1 ? 1 : (lsb == 2 ? 2 : 0);
    case 0x04: return 5;
    case 0x10: case 0x11: return 4;
    case 0x12: return 8;
    case 0x13: return 9;
    default: return -1;
  }
}

/* Секунды хвоста и множитель уровня макроса GS (8 и 9 — Canyon и Basement XG, уровень — как у Hall 2). */
static void reverb_of(int macro, float* seconds, float* level) {
  if (macro >= 8) {
    *seconds = macro == 8 ? 12.0f : 0.6f;
    *level = gs_char_level[4];
    return;
  }
  const uint8_t* p = gs_reverb_macro[macro];
  *seconds = gs_reverb_seconds[p[3]] * gs_char_time[p[0]];
  *level = gs_char_level[p[0]];
}

/* Макрос GS ставит все параметры своего эффекта (как у Roland: макрос — набор значений). */
static void gs_reverb_set_macro(midi_t* m, uint8_t macro) {
  if (macro > 7) {
    return;
  }
  const uint8_t* p = gs_reverb_macro[macro];
  m->gs_fx[GS_REV_MACRO] = macro;
  m->gs_fx[GS_REV_CHAR] = p[0], m->gs_fx[GS_REV_LPF] = p[1], m->gs_fx[GS_REV_LEVEL] = p[2];
  m->gs_fx[GS_REV_TIME] = p[3], m->gs_fx[GS_REV_FB] = p[4], m->gs_fx[GS_REV_PREDELAY] = p[5];
}

static void gs_chorus_set_macro(midi_t* m, uint8_t macro) {
  if (macro > 7) {
    return;
  }
  m->gs_fx[GS_CHO_MACRO] = macro;
  memcpy(m->gs_fx + GS_CHO_LPF, gs_chorus_macro[macro], 7);
}

/* Тип хоруса XG: параметры 1..4 — по умолчанию типа. LSB, которого нет, — базовый тип; Phaser (48) и
 * Ensemble Detune (57) MIDI.ELF не умеет — звучат как Chorus 1; прочие MSB — No Effect (хорус выключен). */
static void xg_chorus_set_type(midi_t* m, uint8_t msb, uint8_t lsb) {
  m->xg_cho_msb = msb, m->xg_cho_lsb = lsb;
  int found = -1;
  for (int pass = 0; pass < 2 && found < 0; ++pass) {
    const uint8_t want = pass == 0 ? lsb : 0;
    for (size_t i = 0; i < sizeof(xg_chorus_types) / sizeof(xg_chorus_types[0]); ++i) {
      if (xg_chorus_types[i].msb == msb && xg_chorus_types[i].lsb == want) {
        found = (int)i;
        break;
      }
    }
  }
  if (found < 0 && (msb == 0x48 || msb == 0x57)) {
    found = 0;
  }
  m->xg_cho_on = (uint8_t)(found >= 0);
  memcpy(m->xg_cho_param, xg_chorus_types[found >= 0 ? found : 0].p, 4);
}

/* Параметры эффектов из SysEx (m->gs_fx или XG) → effects_t. Всё — отношением к эффекту режима по умолчанию
 * (GS: Hall 2, Chorus 3; XG: Hall 1, Chorus 1): при равенстве множители ровно 1, разности ровно 0, и эффекты
 * считаются отсчёт в отсчёт как в 1.12. Зовётся между кусками, когда ядро 1 не работает (события
 * применяются до split_block) — гонки с effects_process нет. */
static void effects_setup(midi_t* m) {
  effects_t* const e = &m->effects;
  /* Реверберация: секунды хвоста и уровень сейчас и по умолчанию режима. */
  float seconds, reference, level, base_level;
  int on = 1;
  uint8_t lowpass = 0;
  if (m->fx_xg) {
    reverb_of(3, &reference, &base_level);                    /* XG по умолчанию — Hall 1 */
    const int macro = xg_reverb_macro(m->xg_rev_msb, m->xg_rev_lsb);
    if (macro < 0) {
      on = 0, seconds = reference, level = 0.0f;
    } else {
      reverb_of(macro, &seconds, &level);
      if (m->xg_rev_time != 0xFF) {
        seconds = xg_reverb_seconds[m->xg_rev_time];
      }
      level *= (float)m->xg_rev_return / 64.0f;
    }
  } else {
    const uint8_t* g = m->gs_fx;
    seconds = gs_reverb_seconds[g[GS_REV_TIME] & 0x7F] * gs_char_time[g[GS_REV_CHAR] & 7];
    reference = gs_reverb_seconds[64] * gs_char_time[4];        /* GS по умолчанию — Hall 2, время 64 */
    level = gs_char_level[g[GS_REV_CHAR] & 7] * ((float)g[GS_REV_LEVEL] / 64.0f);
    base_level = gs_char_level[4];
    lowpass = g[GS_REV_LPF] & 7;
  }
  /* Хвост Freeverb: время спада до −60 дБ обратно пропорционально −lg(обратной связи). Хвост в k раз
   * длиннее — обратная связь в степени 1/k: 0,84 → хвост вдвое длиннее при 0,84^0,5 = 0,917. */
  float feedback = !on || seconds == reference ? REVERB_FEEDBACK : powf(REVERB_FEEDBACK, reference / seconds);
  feedback = feedback < REVERB_FEEDBACK_MAX ? feedback : REVERB_FEEDBACK_MAX;
  const float wet = on ? REVERB_WET * (level / base_level) : 0.0f;
  /* Предфильтр GS — срез (7 − n) / 7 · 16 кГц + 200 Гц (как TiMidity++), однополюсный: a = 1 − e^(−2π·f/RATE). */
  const float cutoff = (float)(7 - lowpass) / 7.0f * 16000.0f + 200.0f;
  e->reverb_lowpass = lowpass != 0 ? 1.0f - expf(-2.0f * 3.14159265f * cutoff / (float)RATE) : 0.0f;
  e->reverb_feedback = feedback, e->reverb_wet = wet;
  /* Хвост для «сна»: 3 с при обратной связи 1.12; длиннее — во столько раз, во сколько дольше спад. */
  const float longer = feedback > REVERB_FEEDBACK ? logf(REVERB_FEEDBACK) / logf(feedback) : 1.0f;
  e->reverb_tail = (uint32_t)((float)REVERB_IDLE * longer);

  /* Хорус: частота (Гц), глубина и задержка (мс), обратная связь сейчас и по умолчанию режима. */
  float rate, rate0, depth, depth0, delay, delay0, back, back0, level_c, to_reverb;
  int chorus_on = 1;
  if (m->fx_xg) {
    const uint8_t* p = m->xg_cho_param;                       /* XG по умолчанию — Chorus 1: 6, 54, 77, 106 */
    chorus_on = m->xg_cho_on;
    rate = xg_lfo_hz[p[0] & 0x7F], rate0 = xg_lfo_hz[6];
    depth = (float)(p[1] + 1) / 6.4f, depth0 = (float)(54 + 1) / 6.4f;   /* TiMidity++: (n + 1) / 3,2 / 2 мс */
    delay = xg_delay_ms(p[3]), delay0 = xg_delay_ms(106);
    back = (float)((int)p[2] - 64) * 0.01526f, back0 = (float)(77 - 64) * 0.01526f;   /* ±63 → ±0,96 */
    level_c = (float)m->xg_cho_return / 64.0f;
    to_reverb = (float)m->xg_cho_reverb / 64.0f;
  } else {
    const uint8_t* g = m->gs_fx;                              /* GS по умолчанию — Chorus 3: 8, 80, 3, 19 */
    rate = 0.122f * (float)g[GS_CHO_RATE], rate0 = 0.122f * 3.0f;        /* TiMidity++: 0,122 Гц на шаг */
    depth = (float)(g[GS_CHO_DEPTH] + 1) / 3.2f, depth0 = (float)(19 + 1) / 3.2f;
    delay = gs_delay_ms(g[GS_CHO_DELAY]), delay0 = gs_delay_ms(80);
    back = (float)g[GS_CHO_FB] * 0.00763f, back0 = 8.0f * 0.00763f;     /* 127 → 0,97 */
    level_c = (float)g[GS_CHO_LEVEL] / 64.0f;
    to_reverb = (float)g[GS_CHO_REVERB] / 127.0f;
  }
  float d = CHORUS_DEPTH * (depth / depth0), b = CHORUS_BASE * (delay / delay0);
  /* Линия — CHORUS_LENGTH кадров (46 мс): задержка с размахом — в ней, и не короче размаха + 2 кадра
   * (отводка не заходит вперёд записи). У Celeste задержка 0 — качание от 2 кадров до двух размахов. */
  const float most = (float)(CHORUS_LENGTH - 4);
  d = d < most / 2.0f ? d : most / 2.0f;
  b = b + d <= most ? b : most - d;
  b = b >= d + 2.0f ? b : d + 2.0f;
  float fb = back - back0;
  fb = fb > 0.9f ? 0.9f : (fb < -0.9f ? -0.9f : fb);
  e->chorus_base = b, e->chorus_depth = d;
  e->chorus_rate = CHORUS_RATE * (rate0 > 0.0f ? rate / rate0 : 1.0f);
  e->chorus_level = chorus_on ? CHORUS_LEVEL * level_c : 0.0f;
  e->chorus_feedback = chorus_on ? fb : 0.0f;
  e->chorus_to_reverb = chorus_on ? to_reverb : 0.0f;
  /* Хвост хоруса: линия; с обратной связью — ещё столько проходов задержки, сколько нужно до −60 дБ. */
  uint32_t loops = 0;
  if (e->chorus_feedback != 0.0f) {
    const float a = e->chorus_feedback < 0.0f ? -e->chorus_feedback : e->chorus_feedback;
    loops = (uint32_t)(3.0f / -log10f(a)) + 1;
  }
  e->chorus_tail = CHORUS_IDLE + loops * (uint32_t)(b + d);

  /* В журнал — смена (не больше FX_LOGS за песню): хвост в сотых секунды, уровни в процентах. */
  if (m->fx_logs < FX_LOGS && (wet != REVERB_WET || feedback != REVERB_FEEDBACK || lowpass != 0 ||
                               e->chorus_level != CHORUS_LEVEL || b != CHORUS_BASE || d != CHORUS_DEPTH ||
                               e->chorus_rate != CHORUS_RATE || e->chorus_feedback != 0.0f ||
                               e->chorus_to_reverb != 0.0f)) {
    const uint32_t hundredths = (uint32_t)(seconds * 100.0f + 0.5f);
    m->fx_logs++;
    host->log("midi: %s reverb %s %u.%02u s, level %u%%; chorus %s, level %u%%, to reverb %u%%",
              m->fx_xg ? "XG" : "GS", on ? "on" : "off", (unsigned)(hundredths / 100),
              (unsigned)(hundredths % 100), (unsigned)(wet * 100.0f + 0.5f), chorus_on ? "on" : "off",
              (unsigned)(level_c * 100.0f + 0.5f), (unsigned)(e->chorus_to_reverb * 100.0f + 0.5f));
  }
}

/* Эффекты — по умолчанию режима (сброс): XG — Hall 1 и Chorus 1, прочие — GS Hall 2 и Chorus 3. */
static void fx_reset(midi_t* m, int mode) {
  m->fx_xg = (uint8_t)(mode == MODE_XG);
  memset(m->gs_fx, 0, sizeof(m->gs_fx));
  gs_reverb_set_macro(m, 4);
  gs_chorus_set_macro(m, 2);
  m->xg_rev_msb = 0x01, m->xg_rev_lsb = 0x00, m->xg_rev_time = 0xFF, m->xg_rev_return = 64;
  xg_chorus_set_type(m, 0x41, 0x00);
  m->xg_cho_return = 64, m->xg_cho_reverb = 0;
  effects_setup(m);
}

/* SysEx эффектов (1.13): GS — адрес 40 01 30..3F; XG — тип реверберации или хоруса либо параметр 02 01 xx.
 * Последний SysEx решает, чьи значения действуют (fx_xg): песня под GS-сбросом с XG-эффектами — XG. */
static void fx_sysex(midi_t* m, const tml_message* message) {
  const uint8_t key = (uint8_t)(message->key & 0x7F), value = (uint8_t)(message->velocity & 0x7F);
  switch (message->channel) {
    case TML_SYSEX_GS_EFFECT:
      m->fx_xg = 0;
      if (key == 0x30) {
        gs_reverb_set_macro(m, value);
      } else if (key == 0x38) {
        gs_chorus_set_macro(m, value);
      } else if (key > 0x30 && key <= 0x3F) {
        m->gs_fx[key - 0x30] = value;
      }
      break;
    case TML_SYSEX_XG_REVERB_TYPE:
      m->fx_xg = 1;
      m->xg_rev_msb = key, m->xg_rev_lsb = value, m->xg_rev_time = 0xFF;   /* смена типа — время типа */
      break;
    case TML_SYSEX_XG_CHORUS_TYPE:
      m->fx_xg = 1;
      xg_chorus_set_type(m, key, value);
      break;
    default:                                      /* TML_SYSEX_XG_EFFECT: key — адрес 02 01 xx */
      switch (key) {
        case 0x01: m->xg_rev_lsb = value, m->xg_rev_time = 0xFF; break;            /* LSB типа отдельно */
        case 0x02: m->xg_rev_time = value < 70 ? value : 69; break;                /* параметр 1 — время */
        case 0x0C: m->xg_rev_return = value; break;
        case 0x21: xg_chorus_set_type(m, m->xg_cho_msb, value); break;
        case 0x22: case 0x23: case 0x24: case 0x25: m->xg_cho_param[key - 0x22] = value; break;
        case 0x2C: m->xg_cho_return = value; break;
        case 0x2E: m->xg_cho_reverb = value; break;
        default: return;                          /* прочие параметры MIDI.ELF не берёт — пересчёт не нужен */
      }
      m->fx_xg = 1;
      break;
  }
  effects_setup(m);
}

/* Нажатие: у мелодической партии — со сдвигом тональности GS; какая клавиша звучит —
 * в keymap (отпускание ищет её, даже если сдвиг сменился). */
static void note_on(midi_t* m, int channel, int key, int velocity) {
  int played = key;
  if (velocity == 0) {
    const int sounding = m->keymap != NULL ? m->keymap[channel * 128 + key] : key;
    tsf_channel_note_off(m->synth, channel, sounding);
    return;
  }
  if (m->key_shift != 0 && !is_drum(m, channel)) {
    played = key + m->key_shift;
    if (played < 0 || played > 127) {
      return;
    }
  }
  if (m->keymap != NULL) {
    m->keymap[channel * 128 + key] = (uint8_t)played;
  }
  tsf_channel_note_on(m->synth, channel, played, velocity / 127.0f);
}

static void note_off(midi_t* m, int channel, int key) {
  tsf_channel_note_off(m->synth, channel, m->keymap != NULL ? m->keymap[channel * 128 + key] : key);
}

static void sysex(midi_t* m, const tml_message* message, int notes) {
  switch (message->channel) {
    case TML_SYSEX_GM_ON:
      reset_channels(m, MODE_GM);
      m->gm_reset = 1;                              /* 1.12: в GM CC94 не задан — эха нет */
      variation_route(m);
      break;
    case TML_SYSEX_GM2_ON:
      reset_channels(m, MODE_GM2);
      m->gm_reset = 1;
      variation_route(m);
      break;
    case TML_SYSEX_GS_RESET:
      reset_channels(m, MODE_GS);
      break;
    case TML_SYSEX_XG_ON:
      reset_channels(m, MODE_XG);
      break;
    case TML_SYSEX_MASTER_VOLUME:
      m->master_target = message->pitch_bend / 16383.0f;
      if (!notes) {
        m->master = m->master_target;          /* перемотка: сразу, без перехода */
      }
      break;
    case TML_SYSEX_MASTER_FINE:
    case TML_SYSEX_MASTER_COARSE:
      if (message->channel == TML_SYSEX_MASTER_FINE) {
        m->master_fine = (message->pitch_bend - 8192) / 8192.0f;
      } else {
        m->master_coarse = (float)((message->key & 0x7F) - 64);
      }
      for (int channel = 0; channel < CHANNELS; ++channel) {
        apply_tuning(m, channel);
      }
      break;
    case TML_SYSEX_KEY_SHIFT: {
      const int shift = (message->key & 0x7F) - 64;
      m->key_shift = (int8_t)(shift < -24 ? -24 : (shift > 24 ? 24 : shift));
      break;
    }
    case TML_SYSEX_GS_RHYTHM: {
      const int channel = message->key & 15;
      m->mode = MODE_GS;                          /* назначение партии — признак GS */
      m->gs_drum[channel] = (uint8_t)(message->velocity != 0);
      set_program(m, channel);
      variation_route(m);                         /* 1.12: режим сменился — и посыл CC94 */
      break;
    }
    case TML_SYSEX_XG_PART_MODE: {                  /* 1.12: партия XG — ударная или обычная */
      const int channel = message->key & 15;
      m->xg_drum[channel] = (uint8_t)(message->velocity != 0);
      set_program(m, channel);
      break;
    }
    case TML_SYSEX_XG_VARIATION_TYPE:
      m->xg_var_type = (uint8_t)(message->key & 0x7F);
      memset(m->xg_var_param, 0, sizeof(m->xg_var_param));   /* смена типа — параметры по умолчанию */
      variation_route(m);
      break;
    case TML_SYSEX_XG_VARIATION_CONNECT:
      m->xg_var_connect = (uint8_t)(message->key != 0);
      variation_route(m);
      break;
    case TML_SYSEX_GS_EFFECT:                       /* 1.13: системные реверберация и хорус */
    case TML_SYSEX_XG_REVERB_TYPE:
    case TML_SYSEX_XG_CHORUS_TYPE:
    case TML_SYSEX_XG_EFFECT:
      fx_sysex(m, message);
      break;
    default:
      if (message->channel >= TML_SYSEX_XG_VARIATION_P1 && message->channel <= TML_SYSEX_XG_VARIATION_P10) {
        m->xg_var_param[message->channel - TML_SYSEX_XG_VARIATION_P1] =
            (uint16_t)(((message->key & 0x7F) << 7) | (message->velocity & 0x7F));
        variation_route(m);
      }
      break;
  }
}

static void apply(midi_t* m, const tml_message* message, int notes) {
  const int channel = message->channel & 15;
  switch (message->type) {
    case TML_PROGRAM_CHANGE:
      m->program[channel] = (uint8_t)(message->program & 0x7F);
      set_program(m, channel);
      break;
    case TML_NOTE_ON:
      if (notes) {
        note_on(m, channel, message->key & 0x7F, message->velocity & 0x7F);
      }
      break;
    case TML_NOTE_OFF:
      if (notes) {
        note_off(m, channel, message->key & 0x7F);
      }
      break;
    case TML_PITCH_BEND:
      tsf_channel_set_pitchwheel(m->synth, channel, message->pitch_bend);
      break;
    case TML_CONTROL_CHANGE:
      if (message->control == 0) {
        m->msb[channel] = (uint8_t)(message->control_value & 0x7F);
      }
      tsf_channel_midi_control(m->synth, channel, message->control, message->control_value);
      break;
    case TML_CHANNEL_PRESSURE:
      tsf_channel_set_pressure(m->synth, channel, message->channel_pressure & 0x7F);
      break;
    case TML_KEY_PRESSURE:
      if (notes) {
        const int key = message->key & 0x7F;
        tsf_channel_set_key_pressure(m->synth, channel, m->keymap != NULL ? m->keymap[channel * 128 + key] : key,
                                     message->key_pressure & 0x7F);
      }
      break;
    case TML_SYSTEM_EXCLUSIVE:
      sysex(m, message, notes);
      break;
    default:
      break;
  }
}

/* Клавиши без сдвига тональности. */
static void keymap_reset(midi_t* m) {
  if (m->keymap != NULL) {
    for (int i = 0; i < CHANNELS * 128; ++i) {
      m->keymap[i] = (uint8_t)(i & 127);
    }
  }
}

/* Для окна плеера: каналы с нотами и разные инструменты, которые ими звучат. */
static void count_contents(midi_t* m) {
  uint8_t program[CHANNELS] = {0};
  uint8_t melodic[16] = {0};
  uint8_t kits[16] = {0};
  uint16_t channels = 0;
  for (const tml_message* message = m->song; message != NULL; message = message->next) {
    if (message->type == TML_PROGRAM_CHANGE) {
      program[message->channel & 15] = (uint8_t)(message->program & 0x7F);
    } else if (message->type == TML_NOTE_ON && message->velocity != 0) {
      const uint8_t p = program[message->channel & 15];
      uint8_t* set = (message->channel == DRUMS) ? kits : melodic;
      set[p >> 3] |= (uint8_t)(1u << (p & 7));
      channels |= (uint16_t)(1u << (message->channel & 15));
    }
  }
  uint16_t instruments = 0;
  for (int i = 0; i < 128; ++i) {
    instruments += (uint16_t)(((melodic[i >> 3] >> (i & 7)) & 1u) + ((kits[i >> 3] >> (i & 7)) & 1u));
  }
  uint8_t used = 0;
  for (int c = 0; c < CHANNELS; ++c) {
    used += (uint8_t)((channels >> c) & 1u);
  }
  m->instruments = instruments;
  m->channels = used;
}

static void close_source(void* instance);

static void* open_source(uint32_t file_size, const uint8_t* file) {
  if (file == NULL || file_size == 0) {
    return NULL;
  }
  uint32_t smf_size = 0;
  const uint8_t* smf = smf_start(file, file_size, &smf_size);
  if (smf == NULL) {
    host->log("midi: %u bytes are not a MIDI file", (unsigned)file_size);
    return NULL;
  }
  const uint8_t* bank = NULL;
  size_t bank_size = 0;
  if (host->resource == NULL || host->resource(BANK, &bank, &bank_size) != ZM_OK) {
    host->log("midi: no bank " BANK " (the plugin sends it from /WC/ESP/)");
    return NULL;
  }
  midi_t* m = (midi_t*)host->alloc(sizeof(midi_t), ZM_MEM_INTERNAL);
  if (m == NULL) {
    return NULL;
  }
  memset(m, 0, sizeof(*m));
  tsf_vdac4_malloc = lib_malloc;                /* память — у плеера, долгая работа уступает ядро */
  tsf_vdac4_realloc = lib_realloc;
  tsf_vdac4_free = lib_free;
  tsf_vdac4_rest = rest;
  m->keymap = (uint8_t*)host->alloc(CHANNELS * 128, ZM_MEM_PSRAM);
  keymap_reset(m);
  m->master = m->master_target = 1.0f;
  m->synth = tsf_load_memory(bank, (int)bank_size);
  if (m->synth == NULL) {
    host->log("midi: bank " BANK " of %u bytes not loaded", (unsigned)bank_size);
    close_source(m);
    return NULL;
  }
  m->song = tml_load_memory(smf, (int)smf_size);
  if (m->song == NULL) {
    host->log("midi: song of %u bytes not loaded", (unsigned)smf_size);
    close_source(m);
    return NULL;
  }
  tsf_set_output(m->synth, TSF_STEREO_INTERLEAVED, RATE, GAIN_DB);
  if (!tsf_set_max_voices(m->synth, MAX_VOICES + RESERVE_VOICES) ||
      !effects_open(&m->effects, echo_length_for(m->song))) {
    close_source(m);
    return NULL;
  }
  /* Куски голосов двух ядер — во внутренней памяти на время песни (нет — PSRAM). */
  m->scratch = (float*)host->alloc(2 * TSF_SCRATCH_FLOATS * sizeof(float), ZM_MEM_INTERNAL);
  if (m->scratch == NULL) {
    close_source(m);
    return NULL;
  }
  m->level = (zm_level_t*)host->alloc(sizeof(zm_level_t), ZM_MEM_PSRAM);
  if (m->level != NULL) {
    zm_level_init(m->level, RATE, 0.0f, LEVEL_MIN_DB);   /* сначала — громкость 1.8 */
  }
  m->limiter = (limiter_t*)host->alloc(sizeof(limiter_t), ZM_MEM_PSRAM);
  if (m->limiter != NULL) {
    memset(m->limiter, 0, sizeof(*m->limiter));
    limiter_reset(m->limiter, 0);
  } else {
    host->log("midi: no memory for the look-ahead limiter: instant limiter as in 1.9");
  }
  m->pipelined = host->size >= offsetof(zm_host_t, worker_wait) + sizeof(host->worker_wait) &&
                 host->worker_start != NULL && host->worker_wait != NULL;
  m->voice_cap = m->voice_cap_min = MAX_VOICES;
  tsf_set_voice_cap(m->synth, MAX_VOICES);      /* сверх — замена с гашением в запасных местах */
  reset_channels(m, MODE_GM);
  unsigned int length = 0;
  tml_get_info(m->song, NULL, NULL, NULL, NULL, &length);
  m->length_ms = length;
  const uint32_t tracks = ((uint32_t)smf[10] << 8) | smf[11];
  m->tracks = (uint8_t)(tracks > 255 ? 255 : tracks);
  count_contents(m);
  song_title(smf, smf_size, m->title, sizeof(m->title));
  m->next = m->song;
  host->log("midi: %u ms, %u tracks, %u channels, %u instruments, bank %u presets",
            (unsigned)m->length_ms, (unsigned)tracks, (unsigned)m->channels,
            (unsigned)m->instruments, (unsigned)tsf_get_presetcount(m->synth));
  return m;
}

static uint32_t position_ms(const midi_t* m) { return (uint32_t)(m->frames * 1000 / RATE); }

/* Кадр события: время (мс) в кадрах, вниз до кратного EVENT_QUANTUM. */
static uint64_t event_frame(const tml_message* message) {
  return ((uint64_t)message->time * RATE / 1000) & ~(uint64_t)(EVENT_QUANTUM - 1);
}

/* Ограничитель — в начальное состояние: задержка пуста (тишина), усиление 1. Перемотка тоже
 * сюда: иначе 5,8 мс прежнего места прозвучали бы после нового. keep_guard (перемотка): ослабление
 * стража остаётся — песня та же, — а пики прежнего места забываются, и он отпускает медленно. */
static void limiter_reset(limiter_t* l, int keep_guard) {
  const float guard_db = l->guard_db, guard_gain = l->guard_gain, guard_max_db = l->guard_max_db;
  memset(l, 0, sizeof(*l));
  l->guard_gain = 1.0f;
  if (keep_guard) {
    l->guard_db = guard_db, l->guard_gain = guard_gain, l->guard_max_db = guard_max_db;
  }
  for (uint32_t i = 0; i < LIMIT_AHEAD; ++i) {
    l->steps[i] = 1.0f;
  }
  l->steps_sum = (float)LIMIT_AHEAD;
  l->need_seen = 1.0f;
  l->held = 1.0f;
  /* 10 дБ/с: за кадр усиление растёт в 10^(10 / 20 / 44100) = 1,0000261 раза. */
  l->recover = powf(10.0f, LIMIT_RELEASE_DB / 20.0f / (float)RATE);
}

/* Кадр (yl, yr) — в ограничитель; на его место — кадр, пришедший LIMIT_AHEAD − 1 кадров назад, уже с
 * усилением. Возвращает это усиление (меньше 1 — ограничитель работает). */
static float limiter_step(limiter_t* l, float* yl, float* yr) {
  /* 1. Пик кадра и пик окна упреждения: текущий кусок и LIMIT_BLOCKS прошлых (окно чуть длиннее
   *    LIMIT_AHEAD — лишние старые кадры делают усиление только осторожнее). */
  const float al = *yl < 0.0f ? -*yl : *yl, ar = *yr < 0.0f ? -*yr : *yr;
  const float peak = al > ar ? al : ar;
  if (peak > l->block_max) {
    l->block_max = peak;
  }
  const float window = l->block_max > l->past_peak ? l->block_max : l->past_peak;
  /* 2. Нужное усиление — потолок / пик окна (деление — только когда пик окна сменился). */
  if (window != l->window_seen) {
    l->window_seen = window;
    l->need_seen = window > LIMIT_LEVEL ? LIMIT_LEVEL / window : 1.0f;
  }
  /* 3. Удержание и отпускание: ниже нужного — сразу (рампу даст среднее, шаг 5), иначе 100 мс
   *    держится, потом растёт на 10 дБ/с, но не выше нужного. */
  float held = l->held;
  if (l->need_seen < held) {
    held = l->need_seen;
    l->hold_left = LIMIT_HOLD;
  } else if (l->hold_left != 0) {
    --l->hold_left;
  } else {
    held *= l->recover;
    if (held > l->need_seen) {
      held = l->need_seen;
    }
  }
  l->held = held;
  /* 4. Среднее за LIMIT_AHEAD кадров: сумма кольца — прибавить новое, вычесть ушедшее. */
  const uint32_t pos = l->pos;
  l->steps_sum += held - l->steps[pos];
  l->steps[pos] = held;
  const float gain = l->steps_sum * (1.0f / (float)LIMIT_AHEAD);
  /* 5. Кадр — в задержку, наружу — кадр LIMIT_AHEAD − 1 назад с этим усилением. */
  float* const in = l->delay + 2 * pos;
  in[0] = *yl, in[1] = *yr;
  const uint32_t next = (pos + 1) & (LIMIT_AHEAD - 1);
  const float* const out = l->delay + 2 * next;
  *yl = out[0] * gain, *yr = out[1] * gain;
  l->pos = next;
  if (next == 0) {
    /* Раз за круг сумма — заново: иначе ошибки округления копились бы часами. */
    float sum = 0.0f;
    for (uint32_t i = 0; i < LIMIT_AHEAD; ++i) {
      sum += l->steps[i];
    }
    l->steps_sum = sum;
  }
  if (++l->block_fill == LIMIT_BLOCK) {
    /* Кусок кончился: его пик — в кольцо (самый старый уходит), пик прошлых кусков — заново. */
    l->block_peak[l->block_pos] = l->block_max;
    l->block_pos = (l->block_pos + 1) % LIMIT_BLOCKS;
    float past = 0.0f;
    for (uint32_t i = 0; i < LIMIT_BLOCKS; ++i) {
      past = l->block_peak[i] > past ? l->block_peak[i] : past;
    }
    l->past_peak = past;
    l->block_max = 0.0f;
    l->block_fill = 0;
  }
  return gain;
}

/* Страж запаса (1.11): пик кадра до стража — в кусок 100 мс; кусок кончился — пик окна 3 с и нужное
 * ослабление: на сколько дБ пики выше потолка, минус GUARD_ALLOW_DB (это остаётся ограничителю). */
static void guard_feed(limiter_t* l, float peak) {
  if (peak > l->guard_block_max) {
    l->guard_block_max = peak;
  }
  if (++l->guard_fill < GUARD_BLOCK) {
    return;
  }
  l->guard_peak[l->guard_pos] = l->guard_block_max;
  l->guard_pos = (l->guard_pos + 1) % GUARD_BLOCKS;
  l->guard_block_max = 0.0f;
  l->guard_fill = 0;
  float window = 0.0f;
  for (uint32_t i = 0; i < GUARD_BLOCKS; ++i) {
    window = l->guard_peak[i] > window ? l->guard_peak[i] : window;
  }
  /* Пример: пик окна 1,6 при потолке 0,89 — выше на 20·lg(1,6 / 0,89) = 5,1 дБ; стражу — 4,1 дБ. */
  const float over = window > LIMIT_LEVEL ? 20.0f * log10f(window / LIMIT_LEVEL) - GUARD_ALLOW_DB : 0.0f;
  l->guard_target_db = over > 0.0f ? over : 0.0f;
}

/* Куда стражу прийти к концу этого вызова output_stage (frames кадров): к нужному ослаблению, но не
 * быстрее GUARD_UP_DB вниз по громкости и GUARD_DOWN_DB вверх. Возвращает множитель на конце; внутри
 * вызова множитель идёт линейно (как усиление выравнивания). */
static float guard_next(limiter_t* l, uint32_t frames) {
  const float seconds = (float)frames / (float)RATE;
  float db = l->guard_db;
  if (l->guard_target_db > db) {
    db += GUARD_UP_DB * seconds;
    db = db < l->guard_target_db ? db : l->guard_target_db;
  } else if (l->guard_target_db < db) {
    db -= GUARD_DOWN_DB * seconds;
    db = db > l->guard_target_db ? db : l->guard_target_db;
  }
  if (db != l->guard_db) {
    l->guard_db = db;
    l->guard_gain = powf(10.0f, -db / 20.0f);
    l->guard_max_db = db > l->guard_max_db ? db : l->guard_max_db;
  }
  return l->guard_gain;
}

/* Выход: постоянная составляющая прочь, общая громкость (к цели линейно за кусок), замер и
 * выравнивание громкости (1.9), затухание в конце песни, страж запаса (1.11, guard_feed и guard_next),
 * связанный стереоограничитель (1.10 — с упреждением и удержанием, limiter_step; без его памяти —
 * как в 1.9: огибающая — пик большего канала, отпускание LIMIT_RELEASE). |отсчёт| не выше LIMIT_LEVEL.
 * Усиление выравнивания идёт за кусок линейно от прежнего к найденному замером к началу куска:
 * оно меняется не быстрее 0,5 дБ/с, и отставание на кусок не слышно. */
static void output_stage(midi_t* m, float* out, uint32_t frames) {
  const uint32_t start = cycle_count();
  float master = m->master;
  const float step = (m->master_target - master) / (float)frames;
  zm_level_t* const level = m->level;
  limiter_t* const limiter = m->limiter;
  float gain = 1.0f, gain_step = 0.0f;
  float guard = 1.0f, guard_step = 0.0f;
  if (limiter != NULL) {
    guard = limiter->guard_gain;
    guard_step = (guard_next(limiter, frames) - guard) / (float)frames;
  }
  if (level != NULL) {
    const float to = zm_level_gain_to(level);
    gain = level->gain;
    gain_step = (to - gain) / (float)frames;
    level->gain = to;
  }
  for (uint32_t i = 0; i < frames; ++i) {
    const float l = out[2 * i], r = out[2 * i + 1];
    float yl = l - m->dc_xl + DC_POLE * m->dc_yl;
    float yr = r - m->dc_xr + DC_POLE * m->dc_yr;
    m->dc_xl = l, m->dc_yl = yl, m->dc_xr = r, m->dc_yr = yr;
    master += step;
    yl *= master, yr *= master;
    if (level != NULL) {
      zm_level_measure(level, yl, yr);          /* громкость песни — до выравнивания */
      gain += gain_step;
      yl *= gain, yr *= gain;
    }
    if (m->fade_left != 0) {
      const float fade = (float)m->fade_left / (float)FADE_FRAMES;
      yl *= fade, yr *= fade;
      if (--m->fade_left == 0) {
        m->faded = 1;
      }
    } else if (m->faded) {
      yl = yr = 0.0f;
    }
    if (limiter != NULL) {
      /* Страж: пик — до него (он решает, сколько снять), потом его множитель, потом ограничитель. */
      const float gl = yl < 0.0f ? -yl : yl, gr = yr < 0.0f ? -yr : yr;
      guard_feed(limiter, gl > gr ? gl : gr);
      guard += guard_step;
      yl *= guard, yr *= guard;
      if (limiter_step(limiter, &yl, &yr) < 1.0f) {
        ++m->limited_frames;
      }
    } else {
      const float al = yl < 0.0f ? -yl : yl, ar = yr < 0.0f ? -yr : yr;
      const float peak = al > ar ? al : ar;
      const float decayed = m->limit_env * LIMIT_RELEASE;
      m->limit_env = peak > decayed ? peak : decayed;
      if (m->limit_env > LIMIT_LEVEL) {
        const float limit = LIMIT_LEVEL / m->limit_env;
        yl *= limit, yr *= limit;
        ++m->limited_frames;
      }
    }
    out[2 * i] = yl, out[2 * i + 1] = yr;
  }
  m->master = m->master_target;
  m->cycles_output += cycle_count() - start;
}

/* Десятые доли со знаком — для журнала (без lroundf и abs). */
static void log_tenths(float value, const char** sign, unsigned* whole, unsigned* tenth) {
  int t = (int)(value * 10.0f + (value < 0.0f ? -0.5f : 0.5f));
  *sign = t < 0 ? "-" : "+";
  t = t < 0 ? -t : t;
  *whole = (unsigned)t / 10u;
  *tenth = (unsigned)t % 10u;
}

/* Конец событий: клавиши и педали всех каналов отпущены — хвосты отзвучат по отпусканию,
 * а не держатся до предела. */
static void release_all(midi_t* m) {
  for (int channel = 0; channel < CHANNELS; ++channel) {
    tsf_channel_midi_control(m->synth, channel, 64, 0);
    tsf_channel_midi_control(m->synth, channel, 66, 0);
    tsf_channel_note_off_all(m->synth, channel);
  }
  m->released = 1;
}

static int render(void* instance, float* out, uint32_t max_frames, uint32_t* frames) {
  midi_t* m = (midi_t*)instance;
  *frames = 0;
  /* Конец: события кончились, голоса и хвосты эффектов отзвучали — или хвост дольше TAIL_MS
   * отзвучал затуханием (с 1.7; прежде обрывался). */
  if (m->next == NULL && (m->quiet_frames >= QUIET_FRAMES || m->faded)) {
    return ZM_RENDER_END;
  }
  if (m->next == NULL && !m->released) {
    release_all(m);
  }
  if (m->next == NULL && m->fade_left == 0 && !m->faded && position_ms(m) >= m->length_ms + TAIL_MS) {
    m->fade_left = FADE_FRAMES;
  }
  const uint32_t start = cycle_count();
  uint32_t done = 0, events = 0;
  while (done < max_frames) {
    uint32_t block = max_frames - done;
    if (block > BLOCK) {
      block = BLOCK;
    }
    /* События, наступившие к этому кадру; контроллеры, программы и колесо внутри куска —
     * тоже, с его начала. Нота внутри куска его укорачивает: она — начало следующего. */
    const uint64_t now = m->frames + done;
    while (m->next != NULL) {
      const uint64_t at = event_frame(m->next);
      if (at > now) {
        if (at >= now + block) {
          break;
        }
        if (m->next->type == TML_NOTE_ON || m->next->type == TML_NOTE_OFF) {
          block = (uint32_t)(at - now);
          break;
        }
      }
      apply(m, m->next, 1);
      m->next = m->next->next;
      if (++events % REST_EVENTS == 0) {
        rest();                                 /* пачка событий — не держать ядро (с 1.7) */
      }
    }
    if (m->pipelined) {
      split_block(m, out + done * 2, block);
    } else {
      memset(m->sends, 0, sizeof(m->sends));
      tsf_render_float_sends(m->synth, out + done * 2, m->sends, (int)block);
      const uint32_t effects_start = cycle_count();
      effects_process(&m->effects, m->sends, out + done * 2, block);
      m->cycles_effects += cycle_count() - effects_start;
    }
    done += block;
  }
  output_stage(m, out, done);
  const uint32_t spent = cycle_count() - start;
  m->cycles += spent;
  if (spent / done > m->cycles_max) {
    m->cycles_max = spent / done;
  }
  /* Предел голосов по нагрузке (без счётчика тактов — стенд на ПК — не ставится). */
  /* С 1.8 кусок, который чужая задача или запись журнала во flash задержали на миллисекунды,
   * считается не дороже двух кадров, а среднее — примерно за 0,4 с (1/16 на вызов render по
   * ~23 мс): очереди вывода (0,74 с) этого хватает. 03.11.2026 на плате худшие куски стоили
   * 7 000–27 000 тактов на кадр, и среднее по ~0,1 с срезало голоса до 16 из-за чужих задержек. */
  uint32_t load = spent / done;
  if (load > 2u * FRAME_CYCLES) {
    load = 2u * FRAME_CYCLES;
  }
  m->load_avg = (m->load_avg * 15u + load) / 16u;
  const int active = tsf_voices_sounding(m->synth);
  if (m->load_avg > LOAD_HIGH && m->voice_cap > MIN_VOICES) {
    int cap = (active < m->voice_cap ? active : m->voice_cap) - 2;
    m->voice_cap = cap < MIN_VOICES ? MIN_VOICES : cap;
    tsf_set_voice_cap(m->synth, m->voice_cap);
    m->trimmed += (uint32_t)tsf_voices_trim(m->synth);
    if (m->voice_cap < m->voice_cap_min) {
      m->voice_cap_min = m->voice_cap;
    }
  } else if (m->load_avg < LOAD_LOW && m->voice_cap < MAX_VOICES) {
    m->voice_cap++;
    tsf_set_voice_cap(m->synth, m->voice_cap);
  }
  if (m->voice_cap < MAX_VOICES) {
    m->capped_frames += done;
  }
  const int voices = tsf_voices_sounding(m->synth);
  if (voices > m->peak_voices) {
    m->peak_voices = voices;
  }
  if (voices >= MAX_VOICES) {
    if (m->full_frames == 0) {
      m->full_first_ms = position_ms(m);
    }
    m->full_frames += done;
  }
  if (m->next == NULL && tsf_active_voice_count(m->synth) == 0) {
    float peak = 0.0f;
    for (uint32_t i = 0; i < done * 2; ++i) {
      const float magnitude = out[i] < 0.0f ? -out[i] : out[i];
      peak = magnitude > peak ? magnitude : peak;
    }
    m->quiet_frames = peak < QUIET_LEVEL ? m->quiet_frames + done : 0;
  }
  m->frames += done;
  *frames = done;
  return ZM_RENDER_OK;
}

/* Перемотка на delta мс. */
static int seek(void* instance, int32_t delta, uint32_t* file_offset) {
  midi_t* m = (midi_t*)instance;
  *file_offset = UINT32_MAX;
  int64_t target = (int64_t)position_ms(m) + delta;
  if (target < 0) {
    target = 0;
  }
  if (target > m->length_ms) {
    target = m->length_ms;
  }
  tsf_voices_kill(m->synth);                   /* голоса — сразу в тишину (с 1.6) */
  m->carry_frames = 0;                         /* помощник уже свободен: кусок ждёт его */
  m->sends_frames = 0;
  effects_clear(&m->effects);
  if (m->level != NULL) {
    zm_level_discontinuity(m->level);          /* усиление остаётся, замер — без старого места */
  }
  if (m->limiter != NULL) {
    limiter_reset(m->limiter, 1);              /* задержка 5,8 мс и пики стража — без старого места */
  }
  m->master = m->master_target = 1.0f;
  reset_channels(m, MODE_GM);                  /* каналы — как в начале песни */
  keymap_reset(m);
  m->released = m->faded = 0;
  m->fade_left = 0;
  /* Какие клавиши к новому месту нажаты (скорость) и какие держит педаль (с 1.7): они
   * берутся заново. Нет памяти — без них, как до 1.7. */
  uint8_t* held = (uint8_t*)host->alloc(CHANNELS * 128 * 2, ZM_MEM_PSRAM);
  uint8_t* pedal = held != NULL ? held + CHANNELS * 128 : NULL;
  uint16_t sustain = 0;
  int last_key[CHANNELS];
  for (int channel = 0; channel < CHANNELS; ++channel) {
    last_key[channel] = -1;
  }
  if (held != NULL) {
    memset(held, 0, CHANNELS * 128 * 2);
  }
  m->next = m->song;
  uint32_t events = 0;
  while (m->next != NULL && m->next->time < (uint32_t)target) {
    const tml_message* e = m->next;
    const int channel = e->channel & 15;
    if (held != NULL && (e->type == TML_NOTE_ON || e->type == TML_NOTE_OFF)) {
      const int at = channel * 128 + (e->key & 0x7F);
      if (e->type == TML_NOTE_ON && e->velocity != 0) {
        held[at] = (uint8_t)(e->velocity & 0x7F);
        pedal[at] = 0;
        last_key[channel] = e->key & 0x7F;
      } else if (held[at] != 0) {
        pedal[at] = (uint8_t)((sustain >> channel) & 1u ? held[at] : 0);
        held[at] = 0;
      }
    } else if (held != NULL && e->type == TML_CONTROL_CHANGE) {
      const int control = e->control, value = e->control_value & 0x7F;
      if (control == 64 && value >= 64) {
        sustain |= (uint16_t)(1u << channel);
      } else if ((control == 64 && value < 64) || control == 121) {
        sustain &= (uint16_t)~(1u << channel);
        memset(pedal + channel * 128, 0, 128);
      } else if (control == 120 || control >= 123) {
        memset(held + channel * 128, 0, 128);
        memset(pedal + channel * 128, 0, 128);
      }
    } else if (held != NULL && e->type == TML_SYSTEM_EXCLUSIVE && e->channel >= TML_SYSEX_GM_ON &&
               e->channel <= TML_SYSEX_XG_ON && e->channel != TML_SYSEX_GM_OFF) {
      memset(held, 0, CHANNELS * 128 * 2);     /* сброс — всё замолкает */
      sustain = 0;
    }
    apply(m, e, 0);
    m->next = e->next;
    if (++events % 4096 == 0) {
      rest();
    }
  }
  if (held != NULL) {
    for (int channel = 0; channel < CHANNELS; ++channel) {
      if (is_drum(m, channel)) {
        continue;                              /* удары — мгновенные: заново не берутся */
      }
      for (int key = 0; key < 128; ++key) {
        const int at = channel * 128 + key;
        if (held[at] != 0) {
          note_on(m, channel, key, held[at]);
        } else if (pedal[at] != 0) {
          note_on(m, channel, key, pedal[at]);  /* педаль нажата — отпущенная нота держится */
          note_off(m, channel, key);
        }
      }
      if (last_key[channel] >= 0) {
        tsf_channel_midi_control(m->synth, channel, 84, last_key[channel]);   /* портаменто — от неё */
      }
    }
    host->free(held);
  }
  m->frames = (uint64_t)target * RATE / 1000;
  m->quiet_frames = 0;
  return ZM_OK;
}

static void info(const void* instance, zm_info_t* out) {
  const midi_t* m = (const midi_t*)instance;
  memset(out, 0, sizeof(*out));
  strcpy(out->format, "MIDI");
  out->rate = RATE;
  out->channels = 2;
  out->duration_ms = m->length_ms;
  out->position_ms = position_ms(m);
  memcpy(out->title, m->title, sizeof(out->title));      /* того же размера, с нулём */
  out->title[sizeof(out->title) - 1] = 0;
  out->voices = m->channels;
  out->samples = m->instruments;
  out->effects = m->tracks;
}

static void close_source(void* instance) {
  midi_t* m = (midi_t*)instance;
  if (m->frames != 0) {
    /* Сколько стоит синтез: в реальном времени кадр — 5442 такта при 240 МГц. С
     * помощником в тактах ядра 0 — его голоса и ожидание помощника, а эффекты и
     * часть голосов идут на ядре 1. */
    if (m->pipelined) {
      host->log("midi: peak %d voices, core 0: cycles per frame %u average (wait %u), %u worst",
                m->peak_voices, (unsigned)(m->cycles / m->frames),
                (unsigned)(m->cycles_wait / m->frames), (unsigned)m->cycles_max);
      const unsigned tenths = m->blocks_split != 0
                                  ? (unsigned)(m->voices_core1 * 10 / m->blocks_split) : 0;
      host->log("midi: core 1: effects %u, voices %u cycles per frame (%u.%u voices on average)",
                (unsigned)(m->cycles_effects / m->frames), (unsigned)(m->cycles_core1 / m->frames),
                tenths / 10, tenths % 10);
      /* Замер 1.8: такты голоса на отсчёт — на ядре 0 и 1, аппаратный цикл / развёрнутый на два. */
      const struct tsf_prof* p0 = &m->prof0;
      const struct tsf_prof* p1 = &m->prof1;
      host->log("midi: voice cycles per sample: core 0 %u / %u, core 1 %u / %u (loop / unrolled)",
                (unsigned)(p0->samples[0] ? p0->cycles[0] / p0->samples[0] : 0),
                (unsigned)(p0->samples[1] ? p0->cycles[1] / p0->samples[1] : 0),
                (unsigned)(p1->samples[0] ? p1->cycles[0] / p1->samples[0] : 0),
                (unsigned)(p1->samples[1] ? p1->cycles[1] / p1->samples[1] : 0));
    } else {
      host->log("midi: peak %d voices, cycles per frame %u average (effects %u), %u worst",
                m->peak_voices, (unsigned)(m->cycles / m->frames),
                (unsigned)(m->cycles_effects / m->frames), (unsigned)m->cycles_max);
    }
    {
      const effects_t* e = &m->effects;
      host->log("midi: effects per working frame: reverb %u (%u%%), chorus %u (%u%%), echo %u (%u%%)",
                (unsigned)(e->frames_reverb ? e->cycles_reverb / e->frames_reverb : 0),
                (unsigned)(e->frames_reverb * 100 / m->frames),
                (unsigned)(e->frames_chorus ? e->cycles_chorus / e->frames_chorus : 0),
                (unsigned)(e->frames_chorus * 100 / m->frames),
                (unsigned)(e->frames_echo ? e->cycles_echo / e->frames_echo : 0),
                (unsigned)(e->frames_echo * 100 / m->frames));
    }
    if (m->capped_frames != 0) {
      host->log("midi: voices limited by load for %u ms (down to %d, %u voices ended)",
                (unsigned)(m->capped_frames * 1000 / RATE), m->voice_cap_min, (unsigned)m->trimmed);
    }
    const unsigned refused = m->synth != NULL ? tsf_voices_refused(m->synth) : 0;
    if (m->full_frames != 0 || refused != 0) {
      host->log("midi: all %d voices busy %u ms (first at %u:%02u), %u notes without a voice",
                MAX_VOICES, (unsigned)(m->full_frames * 1000 / RATE),
                (unsigned)(m->full_first_ms / 60000), (unsigned)(m->full_first_ms / 1000 % 60),
                refused);
    }
    /* 1.9: громкость песни до выравнивания и усиление к концу (если звука было на замер), сколько
     * звука прошло под ограничителем, такты выхода (замер, усиление, ограничитель) на кадр. */
    if (m->level != NULL && m->level->blocks >= ZM_LEVEL_WARMUP_STEPS) {
      const char *song_sign, *gain_sign;
      unsigned song_whole, song_tenth, gain_whole, gain_tenth;
      log_tenths(m->level->song_lufs, &song_sign, &song_whole, &song_tenth);
      log_tenths(m->level->gain_db, &gain_sign, &gain_whole, &gain_tenth);
      host->log("midi: level %s%u.%u LUFS before gain, gain %s%u.%u dB (target %d LUFS)",
                song_sign, song_whole, song_tenth, gain_sign, gain_whole, gain_tenth,
                (int)ZM_LEVEL_TARGET);
    }
    host->log("midi: limiter %u ms, output stage %u cycles per frame",
              (unsigned)(m->limited_frames * 1000 / RATE), (unsigned)(m->cycles_output / m->frames));
    if (m->limiter != NULL) {
      /* 1.11: на сколько страж запаса опускал усиление (наибольшее за песню). */
      const char* sign;
      unsigned whole, tenth;
      log_tenths(m->limiter->guard_max_db, &sign, &whole, &tenth);
      host->log("midi: headroom guard up to %u.%u dB", whole, tenth);
    }
  }
  if (m->synth != NULL) {
    tsf_close(m->synth);
  }
  if (m->song != NULL) {
    tml_free(m->song);
  }
  host->free(m->effects.memory);
  if (m->scratch != NULL) {
    host->free(m->scratch);
  }
  if (m->keymap != NULL) {
    host->free(m->keymap);
  }
  if (m->level != NULL) {
    host->free(m->level);
  }
  if (m->limiter != NULL) {
    host->free(m->limiter);
  }
  host->free(m);
}

int main(int argc, char* argv[]) {
  if (argc < 3) {
    return 0;
  }
  host = (const zm_host_t*)argv[1];
  table.size = sizeof(table);
  table.abi_major = ZM_SOURCE_ABI_MAJOR;
  table.abi_minor = ZM_SOURCE_ABI_MINOR;
  table.name = "midi";
  table.version = "1.13";
  table.extensions = "MID RMI";
  table.input = ZM_INPUT_WHOLE;
  table.keeps_file = 0;
  table.seek_unit = ZM_SEEK_MS;
  table.resources = BANK;
  table.probe = probe;
  table.open = open_source;
  table.render = render;
  table.seek = seek;
  table.info = info;
  table.levels = NULL;
  table.close = close_source;
  *(const zm_source_t**)argv[2] = &table;
  return ZM_SOURCE_ABI_MAJOR;
}
