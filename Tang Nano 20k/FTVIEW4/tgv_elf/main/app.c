/* TGV.ELF — звук роликов TGV для видеоплеера VDAC4 (плагин WC FTVIEW4.WMF, банк TGV: ../src/tgv.c).
 *
 * ЗАЧЕМ. TGV — видео TS-Config: заголовок 512 байт, затем весь звук ролика (MP3), затем кадры без
 * сжатия (палитра и точки). На плате VDAC4 звук играет ESP32-S3 со своим ЦАП: это приложение
 * декодирует MP3 (Helix — тот же декодер, что у музыкального плеера, Sound/modules/mp3) и выводит его
 * на ЦАП ESP, а кадры плагин (FTVIEW4, банк TGV) сам шлёт в ядро FT812 (слот 1 Tang). Прошивка ESP
 * для этого не меняется: модуль лежит на карте Evo в /WC/ESP/, плагин отвозит его на ESP сам.
 *
 * ЗВУК ЗАЛИВАЕТСЯ НЕ ЦЕЛИКОМ. MP3 лежит в файле перед кадрами; плагин читает его вторым потоком WC
 * (у каждого потока своя позиция в файле) и доливает сюда по ходу ролика небольшими порциями, когда
 * это приложение просит (флаг WANT). Здесь — кольцо MP3 на RING_SIZE байт (секунды звука): ролик
 * начинается, как только в кольце набралось немного, а не после заливки всего звука.
 *
 * ПРОТОКОЛ (числа — младший байт первым). Команды кадрами SPI [#5A][команда][длина][данные][сумма];
 * прошивка отдаёт #E0…#E3 функции command(), ответ — core->reply().
 *   #E0 TOPEN [длина MP3: 4]  — новый ролик: прежнее забыть. Ответ #F4 [0 — готово / 1 — нет памяти /
 *                               2 — прежний ролик не остановился].
 *   #E1 TDATA [MP3 0…1024]    — следующие байты звука по порядку. Ответ #F5 — состояние.
 *   #E2 TCTL [действие]       — 1 играть (первый кадр ролика на экране), 2 пауза, 3 дальше,
 *                               4 стоп (выход из ролика); с версии 1.1 — 5 громче, 6 тише (шаг
 *                               VOL_STEP громкости ЦАП ESP — общей с плеером); с версии 1.2 — 7:
 *                               вернуть Tang в слот 0 (TS-Config). Ответ #F5.
 *   #E3 TSTAT                 — только состояние: ответ #F5.
 *   Состояние #F5: [флаги][свободно в кольце: 4][принято: 4][звучит, мс: 4][обрывов: 2]
 *     [громкость ЦАП 0…255 — с версии 1.1; 255, если прошивка громкость не даёт]; флаги:
 *     1 WANT — пришлите ещё (в кольце меньше WANT_FILL, а звук принят не весь), 2 PLAYING — звук идёт,
 *     4 READY — начало звука уже раскодировано и ждёт «играть» (пускается мгновенно),
 *     8 DONE — весь звук отыгран, 16 ERROR — MP3 испорчен (декодер сдался),
 *     32 SLOT0 — Tang вернулся в слот 0 после TCTL 7, 64 — не вернулся.
 *
 * TCTL 7 — ДЛЯ СМЕНЫ ЯДРА (видеоплеер VDAC4 FTVIEW4: за роликом TGV — ролик AVI). TGV идёт на ядре
 * FT812 (слот 1 flash Tang), AVI — на ядре видео (слот 3). Ядро видео прошивка грузит только из
 * TS-Config (слот 0: мост к flash Tang есть лишь у него), а ядро FT812 само уходит в слот 0 только
 * через 0,5 с простоя. core_back прошивки пишет ядру «BOOT» и ждёт, пока на LINK ответит TS-Config:
 * плагин узнаёт об этом по флагу SLOT0 и сразу грузит ядро видео. Ждёт задача, а не command():
 * ответ на команду уходит сразу.
 *
 * КАК ИГРАЕТ. Задача на ядре 0 (task_fn) берёт MP3 из кольца, декодирует и пишет PCM в очередь ЦАП
 * (pcm_write). До команды «играть» ЦАП на паузе (pcm_pause): задача заранее кладёт в очередь
 * PREFILL_MS звука, и по «играть» он начинает звучать сразу — в тот кадр, когда первый кадр ролика
 * уже на экране. Короткий буфер DMA ЦАП (pcm_low_latency, прошивка
 * 0.1.129+) — чтобы звук после паузы не отставал на лишние ~50 мс. Если звук кончился в кольце раньше,
 * чем плагин долил (карта не успела), ЦАП замолкает до новых данных — счёт «обрывов».
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "zm_app.h"
#include "zm_source.h"

#define CMD_OPEN   0xE0u
#define CMD_DATA   0xE1u
#define CMD_CTL    0xE2u
#define CMD_STAT   0xE3u
/* Ответы: #F0 занят прошивкой (kReady), свободны #F1…#FD */
#define RESP_OPEN  0xF4u
#define RESP_STAT  0xF5u

#define CTL_PLAY   1u
#define CTL_PAUSE  2u
#define CTL_RESUME 3u
#define CTL_STOP   4u
#define CTL_VOL_UP 5u               /* громкость ЦАП на шаг (FTVIEW4: клавиши вверх/вниз) */
#define CTL_VOL_DN 6u
#define CTL_SLOT0  7u               /* Tang — в слот 0 (TS-Config) */
#define VOL_STEP   16u              /* шаг — как у видеоплеера VIDEO.ELF и плеера MP3 */

#define ST_WANT    0x01u
#define ST_PLAYING 0x02u
#define ST_READY   0x04u
#define ST_DONE    0x08u
#define ST_ERROR   0x10u
#define ST_SLOT0   0x20u            /* после CTL_SLOT0: Tang в слоте 0 */
#define ST_NOSLOT0 0x40u            /*                  не вернулся */

#define RING_SIZE  (256u * 1024u)  /* кольцо MP3 в PSRAM; занято в нём не больше WANT_FILL + порция */
#define WANT_FREE  2048u            /* WANT — когда свободно хотя бы столько (плагин доливает по 2 КиБ) */
/* WANT — только пока в кольце меньше WANT_FILL байт MP3 (3 с при 128 кбит/с, 6 с при 64). Без этого
 * предела ESP просила бы звук, пока кольцо не полно, и плагин доливал бы весь MP3 как можно
 * быстрее — отнимая время у чтения кадров с карты (а его и так впритык: кадр 32 КиБ каждые 82 мс).
 * До ролика плагин доливает, пока ESP просит, — кольцо набирается до WANT_FILL заранее; по ходу
 * ролика ESP просит ровно то, что проиграла: порция 2 КиБ раз в несколько кадров ролика. */
#define WANT_FILL  (48u * 1024u)
#define PREFILL_MS 120u             /* до «играть» — столько звука в очереди ЦАП */
#define QUEUE_MS   200u             /* на паузе очередь не растёт дальше этого (pcm_write не ждал бы) */
#define FRAMES     512u             /* кадров PCM за один render */
#define TASK_STACK 12288u

static const zm_core_t *core;
static zm_app_t app;

/* ---------- кольцо MP3 (пишет command, читает задача) ----------------------------------------- */

static uint8_t *ring;
static volatile uint32_t r_head, r_tail;   /* счётчики байтов: записано и прочитано (по модулю 2^32) */
static volatile uint32_t total;            /* длина MP3 ролика (TOPEN) */
static volatile uint32_t received;         /* сколько из неё принято */

static uint32_t ring_used(void) { return r_head - r_tail; }
static uint32_t ring_free(void) { return RING_SIZE - ring_used(); }

static void ring_put(const uint8_t *p, uint32_t n)
{
    const uint32_t at = r_head & (RING_SIZE - 1u);
    const uint32_t first = n < RING_SIZE - at ? n : RING_SIZE - at;
    memcpy(ring + at, p, first);
    memcpy(ring, p + first, n - first);
    __atomic_thread_fence(__ATOMIC_RELEASE);   /* байты — раньше, чем видна новая граница */
    r_head += n;
}

static uint32_t ring_get(uint8_t *p, uint32_t n)
{
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    const uint32_t have = ring_used();
    if (n > have)
        n = have;
    const uint32_t at = r_tail & (RING_SIZE - 1u);
    const uint32_t first = n < RING_SIZE - at ? n : RING_SIZE - at;
    memcpy(p, ring + at, first);
    memcpy(p + first, ring, n - first);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    r_tail += n;
    return n;
}

/* ---------- декодер MP3 (Sound/modules/mp3/main/mp3_source.c, Helix) ------------------------- */

int mp3_main(int argc, char *argv[]);   /* main декодера, переименованный при сборке (CMakeLists.txt) */

static zm_host_t host;
static const zm_source_t *mp3;
static void *mp3_inst;
static volatile int session;            /* номер ролика: TOPEN увеличивает */

static size_t host_read(void *d, size_t n) { return ring_get((uint8_t *)d, (uint32_t)n); }
static size_t host_available(void) { return ring_used(); }
static int host_ended(void) { return received >= total && ring_used() == 0; }

/* Состояние декодера (~9 КБ) просится во внутреннюю память; её мало — тогда PSRAM (как в VIDEO.ELF). */
static void *host_alloc(size_t size, uint32_t caps)
{
    void *p = core->alloc(size, caps);
    if (!p && caps != ZM_MEM_PSRAM)
        p = core->alloc(size, ZM_MEM_PSRAM);
    return p;
}

static int mp3_load(void)
{
    if (mp3)
        return 1;
    host.size = (uint16_t)offsetof(zm_host_t, make_room);   /* поток без файла целиком */
    host.abi_major = ZM_SOURCE_ABI_MAJOR;
    host.abi_minor = ZM_SOURCE_ABI_MINOR;
    host.alloc = host_alloc;
    host.free = core->free;
    host.log = core->log;
    host.input_read = host_read;
    host.input_available = host_available;
    host.input_ended = host_ended;
    host.file_type = "MP3";
    host.stream_offset = 0;
    char *argv[] = {(char *)"MP3", (char *)&host, (char *)&mp3, NULL};
    if (mp3_main(3, argv) != ZM_SOURCE_ABI_MAJOR || !mp3 || mp3->abi_major != ZM_SOURCE_ABI_MAJOR) {
        mp3 = NULL;
        core->log("tgv: MP3 decoder did not start");
        return 0;
    }
    return 1;
}

/* ---------- состояние сеанса (под замком) ---------------------------------------------------- */

static void *lock_m, *sig_task;
static volatile int want_play;          /* «играть» пришло, ЦАП пущен */
static volatile int want_pause;         /* пауза пользователя */
static volatile int want_stop;          /* стоп: выход из ролика */
static volatile int state_ready, state_done, state_error, pcm_on;
static volatile uint32_t out_rate;      /* частота PCM (по первым кадрам декодера) */
static volatile uint8_t out_ch = 2;     /* каналов: render отдаёт их через один */
static volatile uint32_t frames_out;    /* кадров отдано в очередь ЦАП за ролик */
static volatile uint16_t starves;       /* сколько раз звук обрывался: кольцо пусто посреди ролика */
static volatile int task_alive;
static volatile int task_parked;        /* задача стоит (want_stop), кольцо не трогает */

static void lock(void) { core->mutex_lock(lock_m); }
static void unlock(void) { core->mutex_unlock(lock_m); }

static uint32_t played_ms(void)
{
    if (!out_rate)
        return 0;
    const uint64_t ms = (uint64_t)frames_out * 1000u / out_rate;
    const uint32_t q = pcm_on ? core->pcm_queued_ms() : 0;
    return ms > q ? (uint32_t)(ms - q) : 0;
}

/* ---------- задача: декодировать и выводить ------------------------------------------------- */

static float pcm_buf[FRAMES * 2];

static void close_output(void)
{
    if (mp3_inst && mp3)
        mp3->close(mp3_inst);
    mp3_inst = NULL;
    if (pcm_on) {
        core->pcm_flush();
        core->pcm_close();
    }
    pcm_on = 0;
}

/* core_back есть у прошивки с этим полем в zm_core_t (по его размеру). */
static int has_core_back(void)
{
    return core->size >= offsetof(zm_core_t, core_back) + sizeof core->core_back && core->core_back;
}

static volatile int want_slot0;         /* TCTL 7: вернуть Tang в слот 0 */
static volatile int slot0_state;        /* 0 — не просили, 1 — вернулся, 2 — не вышло */

static void task_fn(void *arg)
{
    (void)arg;
    int my_session = -1;
    uint32_t last_rest = core->millis();
    while (task_alive) {
        /* Tang — в слот 0: core_back ждёт TS-Config на LINK (доли секунды), не дольше 3 с */
        if (want_slot0) {
            const int ok = has_core_back() && core->core_back(3000u) == ZM_OK;
            slot0_state = ok ? 1 : 2;
            want_slot0 = 0;
        }
        /* Новый ролик или стоп: всё прежнее — закрыть */
        if (want_stop || session != my_session) {
            close_output();
            if (want_stop) {
                task_parked = 1;         /* command (TOPEN) ждёт этого, чтобы сбросить кольцо */
                core->signal_wait(sig_task, 50);
                continue;
            }
            my_session = session;
        }
        task_parked = 0;
        if (!total || state_done || state_error) {
            core->signal_wait(sig_task, 20);
            continue;
        }
        /* На паузе (или до «играть», когда начало уже в очереди) — не наполнять очередь дальше */
        const int holding = want_pause || !want_play;
        if (pcm_on && holding && core->pcm_queued_ms() >= (want_play ? QUEUE_MS : PREFILL_MS)) {
            if (!want_play)
                state_ready = 1;
            core->signal_wait(sig_task, 10);
            continue;
        }
        if (!mp3_inst) {
            if (!mp3_load()) {
                state_error = 1;
                continue;
            }
            if (ring_used() < 4096u && received < total) {   /* дождаться начала потока */
                core->signal_wait(sig_task, 10);
                continue;
            }
            mp3_inst = mp3->open(0, NULL);
            if (!mp3_inst) {
                state_error = 1;
                continue;
            }
        }
        uint32_t got = 0;
        const int r = mp3->render(mp3_inst, pcm_buf, FRAMES, &got);
        if (r == ZM_RENDER_ERROR) {
            state_error = 1;
            continue;
        }
        if (got && !pcm_on) {
            zm_info_t info;
            memset(&info, 0, sizeof info);
            mp3->info(mp3_inst, &info);
            const zm_pcm_format_t fmt = {info.rate ? info.rate : 44100u, (uint8_t)(info.channels >= 2 ? 2 : 1)};
            if (core->abi_minor >= 16 && core->pcm_low_latency)
                core->pcm_low_latency(1);
            if (core->pcm_open(&fmt) != ZM_OK) {
                state_error = 1;
                continue;
            }
            core->pcm_pause(1);          /* до «играть» — тишина, начало копится в очереди */
            out_rate = fmt.rate;
            out_ch = fmt.channels;
            pcm_on = 1;
            frames_out = 0;
            if (want_play && !want_pause)
                core->pcm_pause(0);
        }
        if (got && pcm_on) {
            /* В очередь ЦАП — все кадры: pcm_write ждёт места не дольше своего предела и отдаёт,
               сколько взял; на паузе очередь не растёт (выше), поэтому здесь не застрянем. */
            uint32_t done = 0;
            while (done < got && !want_stop && session == my_session) {
                const int w = core->pcm_write(pcm_buf + (size_t)done * out_ch, got - done);
                if (w > 0) {
                    done += (uint32_t)w;
                    frames_out += (uint32_t)w;
                } else {
                    core->signal_wait(sig_task, 5);
                }
            }
        }
        if (r == ZM_RENDER_END) {
            state_done = 1;
            continue;
        }
        if (r == ZM_RENDER_NEED_INPUT) {
            if (want_play && !want_pause && received < total && pcm_on && core->pcm_queued_ms() == 0)
                starves++;
            core->signal_wait(sig_task, 5);
        }
        const uint32_t now = core->millis();
        if (now - last_rest >= 50u) {    /* сторож задач ESP (5 с): ядро 0 должно иногда простаивать */
            core->delay(1);
            last_rest = core->millis();
        }
    }
    close_output();
}

/* ---------- команды Z80 ----------------------------------------------------------------------- */

/* Громкость ЦАП ESP — у прошивки с полями set_volume/volume в zm_core_t (по его размеру). */
static int has_volume(void)
{
    return core->size >= offsetof(zm_core_t, volume) + sizeof core->volume && core->set_volume &&
           core->volume;
}

static int reply_status(void)
{
    uint8_t r[16];
    uint8_t flags = 0;
    const uint32_t free_bytes = ring_free();
    if (received < total && free_bytes >= WANT_FREE && ring_used() < WANT_FILL)
        flags |= ST_WANT;
    if (want_play && !want_pause && pcm_on && !state_done)
        flags |= ST_PLAYING;
    if (state_ready)
        flags |= ST_READY;
    if (state_done)
        flags |= ST_DONE;
    if (state_error)
        flags |= ST_ERROR;
    if (slot0_state == 1)
        flags |= ST_SLOT0;
    if (slot0_state == 2)
        flags |= ST_NOSLOT0;
    const uint32_t ms = played_ms();
    r[0] = flags;
    memcpy(r + 1, &free_bytes, 4);
    const uint32_t rec = received;
    memcpy(r + 5, &rec, 4);
    memcpy(r + 9, &ms, 4);
    const uint16_t st = starves;
    memcpy(r + 13, &st, 2);
    r[15] = has_volume() ? core->volume() : 255u;
    return core->reply(RESP_STAT, r, sizeof r);
}

static int command(uint8_t cmd, const uint8_t *p, uint16_t n)
{
    if (cmd == CMD_OPEN) {
        uint8_t ok = ring ? 0 : 1;
        lock();
        task_parked = 0;
        want_stop = 1;                   /* прежний ролик задача закроет и встанет */
        unlock();
        core->signal_give(sig_task);
        const uint32_t t0 = core->millis();
        while (!task_parked && core->millis() - t0 < 300u)
            core->delay(1);
        if (!task_parked)
            ok = 2;                      /* задача не встала (не бывает): ролик без звука */
        lock();
        r_head = r_tail = 0;
        received = 0;
        total = n >= 4 ? (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24) : 0;
        want_play = want_pause = 0;
        state_ready = state_done = state_error = 0;
        out_rate = 0;
        frames_out = 0;
        starves = 0;
        slot0_state = 0;
        session++;
        want_stop = 0;
        unlock();
        core->signal_give(sig_task);
        return core->reply(RESP_OPEN, &ok, 1);
    }
    if (cmd == CMD_DATA) {
        uint32_t k = n;
        if (k > ring_free())
            k = ring_free();             /* без просьбы, места нет — лишнее отбросить (не бывает) */
        if (k > total - received)
            k = total - received;
        ring_put(p, k);
        received += k;
        core->signal_give(sig_task);
        return reply_status();
    }
    if (cmd == CMD_CTL && n) {
        lock();
        switch (p[0]) {
        case CTL_PLAY:
            want_play = 1;
            want_pause = 0;
            if (pcm_on)
                core->pcm_pause(0);
            break;
        case CTL_PAUSE:
            want_pause = 1;
            if (pcm_on)
                core->pcm_pause(1);
            break;
        case CTL_RESUME:
            want_pause = 0;
            if (pcm_on && want_play)
                core->pcm_pause(0);
            break;
        case CTL_STOP:
            want_stop = 1;
            total = received = 0;
            break;
        case CTL_SLOT0:
            slot0_state = 0;
            want_slot0 = 1;
            break;
        case CTL_VOL_UP:
        case CTL_VOL_DN:
            if (has_volume()) {
                const int v = core->volume();
                core->set_volume((uint8_t)(p[0] == CTL_VOL_UP ? (v > 255 - (int)VOL_STEP ? 255 : v + VOL_STEP)
                                                             : (v < (int)VOL_STEP ? 0 : v - VOL_STEP)));
            }
            break;
        }
        unlock();
        core->signal_give(sig_task);
        return reply_status();
    }
    if (cmd == CMD_STAT)
        return reply_status();
    return ZM_ERROR;
}

static int start(const zm_core_t *c)
{
    core = c;
    ring = (uint8_t *)core->alloc(RING_SIZE, ZM_MEM_PSRAM);
    lock_m = core->mutex_create();
    sig_task = core->signal_create();
    if (!ring || !lock_m || !sig_task) {
        core->log("tgv: no memory");
        return ZM_NO_MEMORY;
    }
    task_alive = 1;
    /* Стек — в PSRAM (задача flash не трогает): внутренняя память нужна прошивке. */
    const uint32_t stack = TASK_STACK | (core->abi_minor >= 18 ? ZM_TASK_STACK_PSRAM_FIRST : ZM_TASK_STACK_PSRAM);
    if (core->task_start(task_fn, NULL, stack, 2, 0) != ZM_OK) {
        core->log("tgv: no task");
        return ZM_NO_MEMORY;
    }
    return ZM_OK;
}

static void stop(void)
{
    want_stop = 1;
    task_alive = 0;
    if (sig_task)
        core->signal_give(sig_task);
    const uint32_t t0 = core->millis();
    while (pcm_on && core->millis() - t0 < 300)
        core->delay(5);
}

/* Точка входа ELF: загрузчик прошивки зовёт её и получает описание приложения. */
int main(int argc, char **argv)
{
    if (argc < 3)
        return 0;
    memset(&app, 0, sizeof app);
    app.size = sizeof app;
    app.abi_major = ZM_APP_ABI_MAJOR;
    app.abi_minor = 3;
    app.name = "tgv";
    app.version = "1.2";
    app.command_first = CMD_OPEN;
    app.command_last = CMD_STAT;
    app.start = start;
    app.stop = stop;
    app.command = command;
    *(const zm_app_t **)argv[2] = &app;
    return ZM_APP_ABI_MAJOR;
}
