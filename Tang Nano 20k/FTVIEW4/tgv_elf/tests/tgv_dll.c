/* Приложение ESP TGV.ELF (main/app.c) как библиотека DLL для тестов на ПК (test_tgv_app.py).
 * Тот же исходник, что работает на плате; вместо ядра прошивки —
 * заглушки: задача FreeRTOS, мьютекс и сигналы — объекты Windows, а ЦАП — модель очереди PCM, которая
 * играет в реальном времени (кадры уходят из очереди со скоростью частоты, пока нет паузы).
 *
 *   u_load / u_start / u_command / u_stop — как загрузчик ELF и прошивка;
 *   d_stats — что сыграно: кадров записано, сыграно, мс от «пуска» до первого звука, обрывов ЦАП;
 *   d_take  — сыгранные отсчёты (float, каналы через один) по порядку, для проверки содержимого. */
#define main tgv_main
#include "../main/app.c"
#undef main

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#define EXPORT __declspec(dllexport)

static const zm_app_t *app_desc;
static zm_core_t core_stub;
static uint8_t last_code;
static uint8_t last_data[1100];
static uint16_t last_len;
static int replies;
static volatile LONG tasks_running;

/* ---------- модель ЦАП ---------- */
#define DAC_CAP 4096u                    /* очередь ЦАП, кадров (как у прошивки — десятки мс) */
static CRITICAL_SECTION dac_cs;
static int dac_ready;
static uint32_t dac_rate, dac_ch;
static uint32_t dac_q;                   /* кадров в очереди */
static int dac_paused, dac_open;
static double dac_last;                  /* мс, когда очередь считалась */
static double dac_acc;                   /* доли кадра */
static uint64_t dac_written, dac_played;
static double dac_unpause_ms = -1, dac_first_ms = -1;
static uint32_t dac_underruns;
static int dac_was_playing;
static float *dac_out;                   /* все записанные отсчёты по порядку */
static size_t dac_out_n, dac_out_cap;

static double now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static void dac_advance(void)
{
    const double t = now_ms();
    if (dac_open && !dac_paused && dac_rate) {
        dac_acc += (t - dac_last) * dac_rate / 1000.0;
        uint32_t play = (uint32_t)dac_acc;
        dac_acc -= play;
        if (play > dac_q) {
            if (dac_was_playing && dac_q == 0 && play > dac_rate / 50)
                dac_underruns++;         /* очередь пуста дольше 20 мс посреди звука */
            dac_acc = 0;
            play = dac_q;
        }
        if (play && dac_first_ms < 0)
            dac_first_ms = t;
        if (play)
            dac_was_playing = 1;
        dac_q -= play;
        dac_played += play;
    }
    dac_last = t;
}

/* Возврат Tang в слот 0 (TGV.ELF 1.2): сколько раз звали и что ответить. */
static int back_calls, back_result = ZM_OK;
static int stub_core_back(uint32_t timeout_ms) { (void)timeout_ms; Sleep(30); back_calls++; return back_result; }
EXPORT int d_back_calls(void) { return back_calls; }
EXPORT void d_back_result(int r) { back_result = r; }

/* Громкость ЦАП (TGV.ELF 1.1): 0…255, как у прошивки. */
static uint8_t dac_volume = 255;
static void stub_set_volume(uint8_t v) { dac_volume = v; }
static uint8_t stub_volume(void) { return dac_volume; }

static int stub_pcm_open(const zm_pcm_format_t *fmt)
{
    EnterCriticalSection(&dac_cs);
    dac_rate = fmt->rate;
    dac_ch = fmt->channels;
    dac_q = 0;
    dac_open = 1;
    dac_paused = 0;
    dac_last = now_ms();
    LeaveCriticalSection(&dac_cs);
    return ZM_OK;
}

static int stub_pcm_write(const float *frames, uint32_t count)
{
    uint32_t done = 0;
    for (int waited = 0; done < count && waited < 50; ) {
        EnterCriticalSection(&dac_cs);
        dac_advance();
        uint32_t room = DAC_CAP - dac_q, n = count - done < room ? count - done : room;
        if (n) {
            if (dac_out_n + (size_t)n * dac_ch > dac_out_cap) {
                dac_out_cap = (dac_out_n + n * dac_ch) * 2 + 65536;
                dac_out = (float *)realloc(dac_out, dac_out_cap * sizeof(float));
            }
            memcpy(dac_out + dac_out_n, frames + (size_t)done * dac_ch, (size_t)n * dac_ch * sizeof(float));
            dac_out_n += (size_t)n * dac_ch;
            dac_q += n;
            dac_written += n;
            done += n;
        }
        LeaveCriticalSection(&dac_cs);
        if (!n) {
            Sleep(2);
            waited += 2;
        }
    }
    return (int)done;
}

static uint32_t stub_pcm_queued_ms(void)
{
    EnterCriticalSection(&dac_cs);
    dac_advance();
    const uint32_t ms = dac_rate ? (uint32_t)((uint64_t)dac_q * 1000u / dac_rate) : 0;
    LeaveCriticalSection(&dac_cs);
    return ms;
}

static void stub_pcm_pause(int paused)
{
    EnterCriticalSection(&dac_cs);
    dac_advance();
    if (dac_paused && !paused && dac_unpause_ms < 0)
        dac_unpause_ms = now_ms();
    dac_paused = paused;
    LeaveCriticalSection(&dac_cs);
}

static void stub_pcm_flush(void)
{
    EnterCriticalSection(&dac_cs);
    dac_q = 0;
    LeaveCriticalSection(&dac_cs);
}

static void stub_pcm_close(void)
{
    EnterCriticalSection(&dac_cs);
    dac_open = 0;
    dac_q = 0;
    LeaveCriticalSection(&dac_cs);
}

static uint32_t stub_pcm_low_latency(int on) { (void)on; return 1440; }

/* ---------- прочее ядро ---------- */
static int stub_reply(uint8_t response, const void *data, uint16_t length)
{
    last_code = response;
    last_len = length < sizeof last_data ? length : (uint16_t)sizeof last_data;
    memcpy(last_data, data, last_len);
    replies++;
    return ZM_OK;
}
static void *stub_alloc(size_t size, uint32_t caps) { (void)caps; return calloc(1, size); }
static void stub_free(void *p) { free(p); }
static void stub_log(const char *format, ...) { (void)format; }
static uint32_t stub_millis(void) { return (uint32_t)now_ms(); }
static void stub_delay(uint32_t ms) { Sleep(ms); }
static void *stub_mutex_create(void)
{
    CRITICAL_SECTION *cs = (CRITICAL_SECTION *)calloc(1, sizeof(CRITICAL_SECTION));
    InitializeCriticalSection(cs);
    return cs;
}
static void stub_mutex_lock(void *m) { EnterCriticalSection((CRITICAL_SECTION *)m); }
static void stub_mutex_unlock(void *m) { LeaveCriticalSection((CRITICAL_SECTION *)m); }
static void *stub_signal_create(void) { return CreateSemaphoreA(NULL, 0, 1, NULL); }
static void stub_signal_give(void *s) { ReleaseSemaphore((HANDLE)s, 1, NULL); }
static int stub_signal_wait(void *s, uint32_t ms)
{
    return WaitForSingleObject((HANDLE)s, ms) == WAIT_OBJECT_0 ? ZM_OK : ZM_TIMEOUT;
}

typedef struct { zm_task_fn fn; void *arg; } task_start_t;
static DWORD WINAPI task_thread(LPVOID p)
{
    task_start_t t = *(task_start_t *)p;
    free(p);
    t.fn(t.arg);
    InterlockedDecrement(&tasks_running);
    return 0;
}
static int stub_task_start(zm_task_fn fn, void *arg, uint32_t stack, uint8_t prio, int8_t cpu)
{
    (void)prio; (void)cpu;
    task_start_t *t = (task_start_t *)malloc(sizeof *t);
    t->fn = fn;
    t->arg = arg;
    InterlockedIncrement(&tasks_running);
    HANDLE h = CreateThread(NULL, (stack & 0x3FFFFFFFu) * 4, task_thread, t, 0, NULL);
    if (!h) {
        InterlockedDecrement(&tasks_running);
        return ZM_ERROR;
    }
    CloseHandle(h);
    return ZM_OK;
}

EXPORT int u_load(void)
{
    if (!dac_ready) {
        InitializeCriticalSection(&dac_cs);
        dac_ready = 1;
    }
    const zm_app_t *desc = NULL;
    char empty[1] = {0};
    char *argv[3] = {empty, empty, (char *)&desc};
    const int abi = tgv_main(3, argv);
    app_desc = desc;
    return desc ? abi : -1;
}

EXPORT int u_command_first(void) { return app_desc ? app_desc->command_first : -1; }
EXPORT int u_command_last(void) { return app_desc ? app_desc->command_last : -1; }

EXPORT int u_start(void)
{
    memset(&core_stub, 0, sizeof core_stub);
    core_stub.size = sizeof core_stub;
    core_stub.abi_major = ZM_APP_ABI_MAJOR;
    core_stub.abi_minor = ZM_APP_ABI_MINOR;
    core_stub.alloc = stub_alloc;
    core_stub.free = stub_free;
    core_stub.log = stub_log;
    core_stub.millis = stub_millis;
    core_stub.delay = stub_delay;
    core_stub.task_start = stub_task_start;
    core_stub.mutex_create = stub_mutex_create;
    core_stub.mutex_lock = stub_mutex_lock;
    core_stub.mutex_unlock = stub_mutex_unlock;
    core_stub.signal_create = stub_signal_create;
    core_stub.signal_give = stub_signal_give;
    core_stub.signal_wait = stub_signal_wait;
    core_stub.reply = stub_reply;
    core_stub.pcm_open = stub_pcm_open;
    core_stub.pcm_write = stub_pcm_write;
    core_stub.pcm_queued_ms = stub_pcm_queued_ms;
    core_stub.pcm_pause = stub_pcm_pause;
    core_stub.pcm_flush = stub_pcm_flush;
    core_stub.pcm_close = stub_pcm_close;
    core_stub.pcm_low_latency = stub_pcm_low_latency;
    core_stub.set_volume = stub_set_volume;
    core_stub.core_back = stub_core_back;
    core_stub.volume = stub_volume;
    EnterCriticalSection(&dac_cs);
    dac_written = dac_played = 0;
    dac_unpause_ms = dac_first_ms = -1;
    dac_underruns = 0;
    dac_was_playing = 0;
    dac_out_n = 0;
    LeaveCriticalSection(&dac_cs);
    return app_desc->start(&core_stub);
}

EXPORT int u_command(uint8_t cmd, const uint8_t *data, uint16_t length, uint8_t *code, uint8_t *out,
                     uint16_t *out_len)
{
    replies = 0;
    const int rc = app_desc->command(cmd, data, length);
    *code = last_code;
    *out_len = last_len;
    memcpy(out, last_data, last_len);
    return replies == 1 ? rc : -100 - replies;
}

/* APP_STOP: stop(), потом дождаться конца задачи (ядро прошивки снимает задачи само). */
EXPORT int u_stop(void)
{
    if (app_desc && app_desc->stop)
        app_desc->stop();
    for (int i = 0; i < 300 && tasks_running; i++)
        Sleep(10);
    return (int)tasks_running;
}

/* out[0] записано, [1] сыграно, [2] частота, [3] каналов, [4] обрывов ЦАП, [5] мс от снятия паузы до
 * первого звука (−1 — не было), [6] открыт ли ЦАП, [7] на паузе ли. */
EXPORT void d_stats(double *out)
{
    EnterCriticalSection(&dac_cs);
    dac_advance();
    out[0] = (double)dac_written;
    out[1] = (double)dac_played;
    out[2] = dac_rate;
    out[3] = dac_ch;
    out[4] = dac_underruns;
    out[5] = dac_first_ms >= 0 && dac_unpause_ms >= 0 ? dac_first_ms - dac_unpause_ms : -1;
    out[6] = dac_open;
    out[7] = dac_paused;
    LeaveCriticalSection(&dac_cs);
}

/* Записанные в ЦАП отсчёты: копия до max штук; итог — сколько всего. */
EXPORT size_t d_take(float *dst, size_t max)
{
    EnterCriticalSection(&dac_cs);
    const size_t n = dac_out_n < max ? dac_out_n : max;
    if (dst)
        memcpy(dst, dac_out, n * sizeof(float));
    const size_t all = dac_out_n;
    LeaveCriticalSection(&dac_cs);
    return all;
}
