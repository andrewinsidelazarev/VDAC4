/* BOING.ELF — «прыгающий шарик» по мотивам Boing Ball Amiga (1984) для платы VDAC4.
 *
 * Приложение ESP — хост FT812 эмулятора Tang (zm_core_t::ft_*, ABI 1.3): кадр рисует FT812,
 * ESP только пишет ему память и список отображения. Звук удара синтезируется здесь и уходит
 * в ЦАП I2S (pcm_*). Запускает его Evo: BOING.SPG грузит ELF в ESP, держит экран у FT812
 * (VCONFIG = #04) и по клавише останавливает приложение.
 *
 * Картинка 1024×768:
 *   фон — серый, сиреневая сетка стены и пола в перспективе: один битмап L1 (косые линии
 *     растеризатор Tang не рисует — ESP рисует их в битмап сама, при запуске);
 *   шар — битмап PALETTED4444 200×200; вращение — сдвиг палитры, как у оригинала на Amiga:
 *     индекс точки — долгота по модулю двух клеток и чётность пояса широты, а палитра
 *     каждый кадр сдвигается на шаг долготы (кадр меняет только 17 слов палитры);
 *   тень — тот же битмап, чёрный, полупрозрачный, со сдвигом.
 * Палитр две (через кадр): пока одна показывается, другая пишется.
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "zm_app.h"

/* --- экран и память FT812 ----------------------------------------------------------- */
#define SCREEN_W   1024
#define SCREEN_H   768
#define BALL       200                 /* битмап шара, точки */
#define RADIUS     99.0f

#define RAM_DL     0x300000u
#define REG_DLSWAP 0x302054u
#define BG_ADDR    0x000000u           /* L1 1024×768: 98 304 байта */
#define BALL_ADDR  0x018000u           /* PALETTED4444 индексы 200×200: 40 000 байт */
#define PAL_ADDR0  0x022000u           /* палитра: 33 записи ARGB4444 */
#define PAL_ADDR1  0x022100u
#define PAL_WORDS  17

/* Команды списка отображения FT81x */
#define DL_DISPLAY()              0x00000000u
#define DL_BITMAP_SOURCE(a)       (0x01000000u | ((a) & 0x3FFFFFu))
#define DL_CLEAR_COLOR_RGB(r,g,b) (0x02000000u | ((r) << 16) | ((g) << 8) | (b))
#define DL_COLOR_RGB(r,g,b)       (0x04000000u | ((r) << 16) | ((g) << 8) | (b))
#define DL_BITMAP_HANDLE(h)       (0x05000000u | (h))
#define DL_BITMAP_LAYOUT(f,s,h)   (0x07000000u | ((f) << 19) | (((s) & 0x3FFu) << 9) | ((h) & 0x1FFu))
#define DL_BITMAP_SIZE(w,h)       (0x08000000u | (((w) & 0x1FFu) << 9) | ((h) & 0x1FFu))  /* NEAREST, BORDER */
#define DL_COLOR_A(a)             (0x10000000u | (a))
#define DL_BEGIN(p)               (0x1F000000u | (p))
#define DL_END()                  0x21000000u
#define DL_CLEAR(c,s,t)           (0x26000000u | ((c) << 2) | ((s) << 1) | (t))
#define DL_VERTEX_FORMAT(f)       (0x27000000u | (f))
#define DL_BITMAP_LAYOUT_H(s,h)   (0x28000000u | ((((s) >> 10) & 3u) << 2) | (((h) >> 9) & 3u))
#define DL_BITMAP_SIZE_H(w,h)     (0x29000000u | ((((w) >> 9) & 3u) << 2) | (((h) >> 9) & 3u))
#define DL_PALETTE_SOURCE(a)      (0x2A000000u | ((a) & 0x3FFFFFu))
#define DL_VERTEX2F(x,y)          (0x40000000u | (((uint32_t)(x) & 0x7FFFu) << 15) | ((uint32_t)(y) & 0x7FFFu))
#define FMT_L1           1
#define FMT_PALETTED4444 15
#define PRIM_BITMAPS     1

/* Цвета: серый фон, сиреневая сетка, клетки шара */
#define BG_R 170
#define BG_G 170
#define BG_B 170
#define GRID_R 170
#define GRID_G 0
#define GRID_B 170
#define C_RED   0xFF00u                /* ARGB4444 */
#define C_WHITE 0xFFFFu

/* Сетка стены и пола */
#define WALL_X0   96
#define WALL_CELL 52
#define WALL_NX   16                   /* клеток по ширине: до x = 928 */
#define WALL_Y0   36
#define WALL_NY   10                   /* до y = 556 */
#define FLOOR_Y1  748
#define FLOOR_ROWS 5

/* Кадры — в темпе FT812: wait_swap ждёт смены списка отображения, FRAME_MS — предел сверху.
 * Движение — по времени: шагами STEP_MS (~59 в секунду, как у NTSC-оригинала Amiga), кадр
 * берёт шаг своего времени. На плате кадров бывает меньше 59 (растеризатор Tang не успевает,
 * фон L1 на весь экран), а шарик от этого медленнее не становится (прежде шаг был на кадр). */
#define FRAME_MS  16
#define STEP_MS   17                   /* шаг физики: ~59 в секунду, как кадр FT812 */
#define X_MIN     112.0f
#define X_MAX     (SCREEN_W - BALL - 112.0f)
#define Y_FLOOR   538.0f               /* верх битмапа шара, когда шар на полу */
#define Y_TOP     60.0f
#define GRAVITY   0.55f
#define SPEED_X   3.2f
#define SHADOW_DX 34
#define SHADOW_DY 18

/* Звук */
#define RATE       22050
#define BOING_LEN  (RATE * 7 / 20)     /* 0,35 с */
#define VOICES     4
#define CHUNK      441                 /* 20 мс */

/* Звук вместе с картинкой. Очередь PCM ядра ESP — до ~3 с (кольцо 256 КБ в PSRAM), за ней
 * DMA I2S (~174 мс при 22 050 Гц); задача звука доливала тишину до полной очереди, и удар
 * звучал через ~3 с после картинки. Теперь в очереди не больше AUDIO_AHEAD_MS, а физика
 * идёт на LEAD_STEPS шагов впереди картинки: удар известен заранее и ставится в поток на
 * тот отсчёт, который прозвучит, когда удар будет виден (время шага + VIDEO_LAG_MS). */
#define AUDIO_AHEAD_MS 220             /* pcm_queued_ms: кольцо ~50 мс + DMA I2S ~174 мс */
#define PCM_HIDDEN_MS  26              /* блок ядра ESP (1152 кадра, 52 мс) вне pcm_queued_ms — в среднем половина */
#define VIDEO_LAG_MS   50              /* от записи списка до экрана: смена листа, растеризатор, вывод 60 Гц, ТВ */
#define LEAD_STEPS     24              /* 408 мс — больше задержки звука (~250 мс) с запасом */
#define HIST           32              /* положения шара по шагам, больше LEAD_STEPS */

static const zm_core_t* core;
static zm_app_t app;
static volatile int running;
static volatile int demo_done;
static volatile int audio_done;

static float* boing_wave;              /* моно, BOING_LEN отсчётов */
typedef struct {
  volatile int state;                  /* 0 — свободен, 1 — ждёт своего времени, 2 — звучит */
  volatile uint32_t due;               /* millis(), когда удар виден */
  int32_t pos;
  volatile float left, right;
} voice_t;
static voice_t voices[VOICES];
static volatile uint32_t late_hits;    /* удары, прозвучавшие позже, чем видны */

typedef struct {
  int16_t x, y;
  uint8_t rot;
} pose_t;

static int has_ft_api(void) {
  return core->size >= offsetof(zm_core_t, ft_close) + sizeof(core->ft_close) && core->ft_open != NULL;
}

/* --- фон: битмап L1 ---------------------------------------------------------------- */
static void bg_dot(uint8_t* bits, int x, int y) {
  if (x < 0 || y < 0 || x >= SCREEN_W || y >= SCREEN_H) {
    return;
  }
  bits[y * (SCREEN_W / 8) + (x >> 3)] |= (uint8_t)(0x80u >> (x & 7));   /* левая точка — старший бит */
}

/* Линия толщиной 2 точки (Брезенхэм) */
static void bg_line(uint8_t* bits, int x0, int y0, int x1, int y1) {
  int dx = x1 > x0 ? x1 - x0 : x0 - x1;
  int dy = y1 > y0 ? y1 - y0 : y0 - y1;
  const int sx = x0 < x1 ? 1 : -1;
  const int sy = y0 < y1 ? 1 : -1;
  int err = dx - dy;
  for (;;) {
    bg_dot(bits, x0, y0);
    bg_dot(bits, x0 + 1, y0);
    bg_dot(bits, x0, y0 + 1);
    bg_dot(bits, x0 + 1, y0 + 1);
    if (x0 == x1 && y0 == y1) {
      break;
    }
    const int e2 = 2 * err;
    if (e2 > -dy) {
      err -= dy;
      x0 += sx;
    }
    if (e2 < dx) {
      err += dx;
      y0 += sy;
    }
  }
}

static void make_background(uint8_t* bits) {
  memset(bits, 0, SCREEN_W / 8 * SCREEN_H);
  const int wall_x1 = WALL_X0 + WALL_NX * WALL_CELL;
  const int wall_y1 = WALL_Y0 + WALL_NY * WALL_CELL;
  for (int i = 0; i <= WALL_NX; ++i) {
    bg_line(bits, WALL_X0 + i * WALL_CELL, WALL_Y0, WALL_X0 + i * WALL_CELL, wall_y1);
  }
  for (int j = 0; j <= WALL_NY; ++j) {
    bg_line(bits, WALL_X0, WALL_Y0 + j * WALL_CELL, wall_x1, WALL_Y0 + j * WALL_CELL);
  }
  /* пол: линии от низа стены расходятся к зрителю, поперечные — всё реже */
  for (int i = 0; i <= WALL_NX; ++i) {
    const int x_top = WALL_X0 + i * WALL_CELL;
    const int x_bottom = SCREEN_W / 2 + (int)((x_top - SCREEN_W / 2) * 1.42f);
    bg_line(bits, x_top, wall_y1, x_bottom, FLOOR_Y1);
  }
  for (int k = 1; k <= FLOOR_ROWS; ++k) {
    const float t = powf((float)k / FLOOR_ROWS, 1.5f);
    const int y = wall_y1 + (int)(t * (FLOOR_Y1 - wall_y1));
    const float spread = 1.0f + 0.42f * (float)(y - wall_y1) / (FLOOR_Y1 - wall_y1);
    const int half = (int)((wall_x1 - WALL_X0) / 2 * spread);
    bg_line(bits, SCREEN_W / 2 - half, y, SCREEN_W / 2 + half, y);
  }
}

/* --- шар: индексы палитры ------------------------------------------------------------ */
/* Индекс = 1 + (шаг долготы mod 16) + 16·(чётность пояса): 16 клеток по долготе по 8 шагов,
 * 8 поясов широты; ось наклонена на 17° вправо, как у оригинала. 0 — прозрачно. */
static void make_ball(uint8_t* idx) {
  const float tilt = -17.0f * 3.14159265f / 180.0f;
  const float ct = cosf(tilt), st = sinf(tilt);
  for (int py = 0; py < BALL; ++py) {
    for (int px = 0; px < BALL; ++px) {
      const float dx = (px + 0.5f - BALL / 2.0f) / RADIUS;
      const float dy = (py + 0.5f - BALL / 2.0f) / RADIUS;
      const float r2 = dx * dx + dy * dy;
      uint8_t v = 0;
      if (r2 <= 1.0f) {
        const float z = sqrtf(1.0f - r2);
        const float x1 = dx * ct - dy * st;
        const float y1 = dx * st + dy * ct;
        /* широта = asin(y1); asinf ядро модулям не даёт — через atan2f */
        const float lat = atan2f(y1, sqrtf(x1 * x1 + z * z));
        const float lon = atan2f(x1, z);
        int band = (int)((lat + 1.5707963f) / 3.14159265f * 8.0f);
        band = band < 0 ? 0 : (band > 7 ? 7 : band);
        const int step = ((int)floorf((lon + 3.14159265f) / 6.2831853f * 128.0f)) & 127;
        v = (uint8_t)(1 + (step & 15) + 16 * (band & 1));
      }
      idx[py * BALL + px] = v;
    }
  }
}

/* Палитра поворота rot (0…15): клетка (i, p) — красная, если ((i + rot) / 8 + p) нечётно */
static void make_palette(uint32_t* words, int rot) {
  uint16_t e[PAL_WORDS * 2];
  memset(e, 0, sizeof(e));
  for (int p = 0; p < 2; ++p) {
    for (int i = 0; i < 16; ++i) {
      const int red = ((((i + rot) & 15) >> 3) ^ p) & 1;
      e[1 + i + 16 * p] = red ? C_RED : C_WHITE;
    }
  }
  for (int w = 0; w < PAL_WORDS; ++w) {
    words[w] = e[2 * w] | ((uint32_t)e[2 * w + 1] << 16);
  }
}

/* Байты → слова FT812 (младший байт — младший адрес) и запись */
static int upload(uint32_t address, const uint8_t* bytes, uint32_t length) {
  uint32_t chunk[256];
  for (uint32_t done = 0; done < length; done += sizeof(chunk)) {
    uint32_t n = (length - done) < sizeof(chunk) ? (length - done) : sizeof(chunk);
    n = (n + 3) / 4;
    for (uint32_t i = 0; i < n; ++i) {
      const uint8_t* b = bytes + done + 4 * i;
      chunk[i] = b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24);
    }
    if (core->ft_write(address + done, chunk, n) != ZM_OK) {
      return ZM_ERROR;
    }
  }
  return ZM_OK;
}

/* --- звук ------------------------------------------------------------------------------- */
/* Удар: глухой «бум» с падающим тоном и коротким щелчком в начале */
static void make_boing(float* out) {
  uint32_t noise = 12345;
  float phase = 0.0f, phase2 = 0.0f;
  for (int n = 0; n < BOING_LEN; ++n) {
    const float t = (float)n / RATE;
    const float f = 70.0f + 190.0f * expf(-t / 0.035f);
    phase += 6.2831853f * f / RATE;
    phase2 += 6.2831853f * f * 2.76f / RATE;
    noise = noise * 1103515245u + 12345u;
    const float white = ((int32_t)(noise >> 9) & 0x3FFF) / 8192.0f - 1.0f;
    out[n] = 0.75f * expf(-t / 0.09f) * sinf(phase) + 0.22f * expf(-t / 0.03f) * sinf(phase2) +
             0.35f * expf(-t / 0.003f) * white;
  }
}

/* Удар, видимый в момент due (millis()); удар в прошлом (физика догоняла) — без звука */
static void boing_play(float x_center, uint32_t due) {
  if ((int32_t)(due - core->millis()) < 0) {
    return;
  }
  const float pan = x_center / SCREEN_W;                  /* 0 — слева, 1 — справа */
  for (int v = 0; v < VOICES; ++v) {
    if (__atomic_load_n(&voices[v].state, __ATOMIC_ACQUIRE) == 0) {
      voices[v].left = 1.0f - 0.7f * pan;
      voices[v].right = 0.3f + 0.7f * pan;
      voices[v].due = due;
      __atomic_store_n(&voices[v].state, 1, __ATOMIC_RELEASE);
      return;
    }
  }
}

static void audio_task(void* arg) {
  (void)arg;
  static float mix[CHUNK * 2];
  while (running) {
    /* В очереди — не больше AUDIO_AHEAD_MS (pcm_queued_ms считает и DMA I2S). Порог выше
       DMA (~174 мс): прежняя проверка «> 60» была ниже него и усыпляла задачу при пустом
       кольце (17 кусков за 2 с вместо 100 — звук рвался). */
    const uint32_t queued = core->pcm_queued_ms();
    if (queued > AUDIO_AHEAD_MS) {
      core->delay(2);
      continue;
    }
    const uint32_t heard = core->millis() + queued + PCM_HIDDEN_MS;   /* прозвучит первый отсчёт куска */
    memset(mix, 0, sizeof(mix));
    for (int v = 0; v < VOICES; ++v) {
      voice_t* vc = &voices[v];
      const int state = __atomic_load_n(&vc->state, __ATOMIC_ACQUIRE);
      if (state == 0) {
        continue;
      }
      int n = 0;
      if (state == 1) {
        const int32_t ms = (int32_t)(vc->due - heard);
        const int32_t at = ms * RATE / 1000;
        if (at >= CHUNK) {
          continue;                                       /* ещё не в этом куске */
        }
        if (ms < -5) {
          ++late_hits;
        }
        n = at > 0 ? at : 0;
        vc->pos = 0;
        vc->state = 2;
      }
      int32_t pos = vc->pos;
      for (; n < CHUNK && pos < BOING_LEN; ++n, ++pos) {
        mix[2 * n] += boing_wave[pos] * vc->left;
        mix[2 * n + 1] += boing_wave[pos] * vc->right;
      }
      vc->pos = pos;
      if (pos >= BOING_LEN) {
        __atomic_store_n(&vc->state, 0, __ATOMIC_RELEASE);
      }
    }
    core->pcm_write(mix, CHUNK);
  }
  audio_done = 1;
}

/* --- кадр ------------------------------------------------------------------------------- */
static uint32_t build_dl(uint32_t* dl, int x, int y, uint32_t pal) {
  uint32_t n = 0;
  dl[n++] = DL_CLEAR_COLOR_RGB(BG_R, BG_G, BG_B);
  dl[n++] = DL_CLEAR(1, 1, 1);
  dl[n++] = DL_VERTEX_FORMAT(4);
  /* фон: сетка */
  dl[n++] = DL_BITMAP_HANDLE(0);
  dl[n++] = DL_BITMAP_SOURCE(BG_ADDR);
  dl[n++] = DL_BITMAP_LAYOUT(FMT_L1, SCREEN_W / 8, SCREEN_H);
  dl[n++] = DL_BITMAP_LAYOUT_H(SCREEN_W / 8, SCREEN_H);
  dl[n++] = DL_BITMAP_SIZE(SCREEN_W, SCREEN_H);
  dl[n++] = DL_BITMAP_SIZE_H(SCREEN_W, SCREEN_H);
  dl[n++] = DL_COLOR_RGB(GRID_R, GRID_G, GRID_B);
  dl[n++] = DL_BEGIN(PRIM_BITMAPS);
  dl[n++] = DL_VERTEX2F(0, 0);
  dl[n++] = DL_END();
  /* шар и тень */
  dl[n++] = DL_BITMAP_HANDLE(1);
  dl[n++] = DL_BITMAP_SOURCE(BALL_ADDR);
  dl[n++] = DL_BITMAP_LAYOUT(FMT_PALETTED4444, BALL, BALL);
  dl[n++] = DL_BITMAP_LAYOUT_H(BALL, BALL);
  dl[n++] = DL_BITMAP_SIZE(BALL, BALL);
  dl[n++] = DL_BITMAP_SIZE_H(BALL, BALL);
  dl[n++] = DL_PALETTE_SOURCE(pal);
  dl[n++] = DL_BEGIN(PRIM_BITMAPS);
  dl[n++] = DL_COLOR_RGB(0, 0, 0);
  dl[n++] = DL_COLOR_A(110);
  dl[n++] = DL_VERTEX2F((x + SHADOW_DX) * 16, (y + SHADOW_DY) * 16);
  dl[n++] = DL_COLOR_RGB(255, 255, 255);
  dl[n++] = DL_COLOR_A(255);
  dl[n++] = DL_VERTEX2F(x * 16, y * 16);
  dl[n++] = DL_END();
  dl[n++] = DL_DISPLAY();
  return n;
}

/* Список отображения показан (REG_DLSWAP = 0) — можно писать следующий */
static int wait_swap(void) {
  for (int i = 0; i < 40; ++i) {
    uint32_t v = 0;
    if (core->ft_read(REG_DLSWAP, &v) != ZM_OK) {
      return ZM_ERROR;
    }
    if ((v & 3) == 0) {
      return ZM_OK;
    }
    core->delay(1);
  }
  return ZM_OK;   /* кадр FT не сменился за 40 мс — писать всё равно */
}

static void demo_task(void* arg) {
  (void)arg;
  uint8_t* bg = NULL;
  uint8_t* ball = NULL;
  int audio = 0;
  if (!has_ft_api()) {
    core->log("boing: firmware has no FT812 host API (ESP 0.1.76+ needed)");
    goto done;
  }
  /* ядро Tang с FT812: переход из TS-Config (multiboot) — до ~3 с загрузки и опроса LINK */
  int rc = core->ft_open(15000);
  if (rc != ZM_OK) {
    core->log("boing: FT812 is not available (%d)", rc);
    goto done;
  }
  bg = (uint8_t*)core->alloc(SCREEN_W / 8 * SCREEN_H, ZM_MEM_PSRAM);
  ball = (uint8_t*)core->alloc(BALL * BALL, ZM_MEM_PSRAM);
  boing_wave = (float*)core->alloc(BOING_LEN * sizeof(float), ZM_MEM_PSRAM);
  if (bg == NULL || ball == NULL || boing_wave == NULL) {
    core->log("boing: no memory");
    goto done;
  }
  make_background(bg);
  make_ball(ball);
  make_boing(boing_wave);
  const uint32_t t0 = core->millis();
  if (upload(BG_ADDR, bg, SCREEN_W / 8 * SCREEN_H) != ZM_OK || upload(BALL_ADDR, ball, BALL * BALL) != ZM_OK) {
    core->log("boing: RAM_G upload failed");
    goto done;
  }
  core->log("boing: assets in RAM_G, %u ms", (unsigned)(core->millis() - t0));
  for (int v = 0; v < VOICES; ++v) {
    voices[v].state = 0;
  }
  late_hits = 0;
  const zm_pcm_format_t format = {RATE, 2};
  if (core->pcm_open(&format) == ZM_OK &&
      core->task_start(audio_task, NULL, 4096, 4, 0) == ZM_OK) {
    audio = 1;
  } else {
    core->log("boing: no sound");
  }

  float x = X_MIN, y = Y_TOP, vx = SPEED_X, vy = 0.0f;
  int rot = 0, frame = 0, frames_5s = 0;
  uint32_t next = core->millis(), t_report = next;
  /* Физика — шагами STEP_MS реального времени, на LEAD_STEPS шагов впереди картинки:
     скорость шарика от частоты кадров не зависит, а удар известен за ~0,4 с — звук ставится
     к моменту, когда удар будет виден. Шаг s — положение на t_start + s · STEP_MS; картинка
     берёт шаг своего времени из hist. Отскок от пола и стен, вращение — в сторону движения. */
  static pose_t hist[HIST];
  const uint32_t t_start = next;
  uint32_t steps = 0;
  hist[0] = (pose_t){(int16_t)x, (int16_t)y, 0};
  static uint32_t dl[64];
  uint32_t pal[PAL_WORDS];
  while (running) {
    const uint32_t shown = (core->millis() - t_start) / STEP_MS;
    while ((int32_t)(shown + LEAD_STEPS - steps) > 0) {   /* после долгой остановки — без звука */
      ++steps;
      const uint32_t due = t_start + steps * STEP_MS + VIDEO_LAG_MS;
      vy += GRAVITY;
      y += vy;
      if (y >= Y_FLOOR) {
        y = Y_FLOOR - (y - Y_FLOOR);
        vy = -sqrtf(2.0f * GRAVITY * (Y_FLOOR - Y_TOP));
        boing_play(x + BALL / 2, due);
      }
      x += vx;
      if (x <= X_MIN || x >= X_MAX) {
        x = x <= X_MIN ? X_MIN : X_MAX;
        vx = -vx;
        boing_play(x + BALL / 2, due);
      }
      rot = (rot + (vx > 0 ? 1 : 15)) & 15;
      hist[steps % HIST] = (pose_t){(int16_t)x, (int16_t)y, (uint8_t)rot};
    }
    const pose_t p = hist[shown % HIST];

    const uint32_t pal_addr = (frame & 1) ? PAL_ADDR1 : PAL_ADDR0;
    make_palette(pal, p.rot);
    const uint32_t n = build_dl(dl, p.x, p.y, pal_addr);
    const uint32_t swap = 2;   /* DLSWAP_FRAME */
    if (wait_swap() != ZM_OK || core->ft_write(pal_addr, pal, PAL_WORDS) != ZM_OK ||
        core->ft_write(RAM_DL, dl, n) != ZM_OK || core->ft_write(REG_DLSWAP, &swap, 1) != ZM_OK) {
      core->log("boing: FT812 is gone (Tang core switched back?)");
      break;
    }
    ++frame;
    ++frames_5s;
    next += FRAME_MS;
    const uint32_t now = core->millis();
    if (now - t_report >= 5000) {
      core->log("boing: %u.%u fps; sound queue %u ms; late hits %u", (unsigned)(frames_5s / 5),
                (unsigned)(frames_5s % 5 * 2), (unsigned)(audio ? core->pcm_queued_ms() : 0),
                (unsigned)late_hits);
      frames_5s = 0;
      t_report = now;
    }
    if ((int32_t)(next - now) > 0) {
      core->delay(next - now);
    } else {
      next = now;   /* не успели — без догонялок */
    }
  }

done:
  running = 0;
  if (audio) {
    for (int i = 0; i < 100 && !audio_done; ++i) {
      core->delay(5);
    }
    core->pcm_close();
  }
  if (has_ft_api()) {
    core->ft_close();
  }
  if (bg != NULL) {
    core->free(bg);
  }
  if (ball != NULL) {
    core->free(ball);
  }
  demo_done = 1;
}

/* --- приложение ------------------------------------------------------------------------ */
static int start(const zm_core_t* c) {
  core = c;
  running = 1;
  demo_done = 0;
  audio_done = 0;
  return core->task_start(demo_task, NULL, 8192, 3, 1);
}

static void stop(void) {
  running = 0;
  for (int i = 0; i < 200 && !demo_done; ++i) {
    core->delay(5);
  }
}

int main(int argc, char* argv[]) {
  if (argc < 3) {
    return 0;
  }
  app.size = sizeof(app);
  app.abi_major = ZM_APP_ABI_MAJOR;
  app.abi_minor = ZM_APP_ABI_MINOR;
  app.name = "boing";
  app.version = "1.1";
  app.command_first = 1;   /* своих команд Z80 нет: пустой диапазон */
  app.command_last = 0;
  app.start = start;
  app.stop = stop;
  app.command = NULL;
  app.poll = NULL;
  *(const zm_app_t**)argv[2] = &app;
  return ZM_APP_ABI_MAJOR;
}
