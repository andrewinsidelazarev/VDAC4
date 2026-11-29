/* DEMO3D.ELF — 3D-дема для платы VDAC4: тор и кубы на орбите. Сцену считает сопроцессор
 * FT812 на BL616 модуля Tang — свои 3D-команды VDAC4 (прошивка BL616 3, bl616/copro/ft_3d.c):
 * ESP только кладёт в кольцо RAM_CMD команды кадра (scene.c) и ждёт, пока BL616 их выполнит.
 * ESP — хост FT812 (zm_core_t::ft_*, ABI 1.3). Запуск с Evo — DEMO3D.SPG (запускатель ESP App
 * SPG): монитор у FT812, любая клавиша — стоп.
 *
 * Журнал: при запуске — версия 3D BL616; раз в 5 с — кадров в секунду и время кадра BL616
 * (CMD_3D_INFO). Прошивка BL616 без 3D — «no 3D commands», сопроцессор сбрасывается.
 */
#include <stddef.h>
#include <stdint.h>

#include "scene.h"
#include "zm_app.h"

#define RAM_CMD       0x308000u
#define REG_FRAMES    0x302004u
#define REG_CPURESET  0x302020u
#define REG_CMD_READ  0x3020F8u
#define REG_CMD_WRITE 0x3020FCu
#define CMD_3D_INFO   0xFFFFFFACu

/* Темп: кадр демы — раз в PACE кадров FT812 (1024×768@59: 1344 × 806 / 64 МГц = 16 926 мкс),
   ~19,7 кадра/с. Кадр BL616 — 36…43 мс, в 3 кадра FT812 (50,8 мс) он укладывается, и каждый
   кадр демы виден ровно 3 кадра FT812, а время анимации — по REG_FRAMES: движение ровное.
   Без привязки (~22 кадра/с) кадры шли то по 2, то по 3 кадра FT812 — рывками. */
#define PACE          3u
#define FT_FRAME_US   16926u

enum { RING_OK, RING_FAULT, RING_TIMEOUT, RING_GONE };

static const zm_core_t* core;
static zm_app_t app;
static volatile int running;
static volatile int demo_done;
static uint32_t wp;                       /* REG_CMD_WRITE, байты */
static uint32_t ring[SC_MAX_WORDS];

static int has_ft_api(void) {
  return core->size >= offsetof(zm_core_t, ft_close) + sizeof(core->ft_close) && core->ft_open != NULL;
}

/* Слова — в кольцо с wp (кольцо пусто: кадр всегда влезает), затем REG_CMD_WRITE. */
static int ring_put(const uint32_t* w, uint32_t n) {
  while (n) {
    uint32_t k = (4096u - wp) / 4u;
    if (k > n) {
      k = n;
    }
    if (core->ft_write(RAM_CMD + wp, w, k) != ZM_OK) {
      return ZM_ERROR;
    }
    wp = (wp + 4u * k) & 0xFFFu;
    w += k;
    n -= k;
  }
  return core->ft_write(REG_CMD_WRITE, &wp, 1);
}

/* Сопроцессор дошёл до wp. */
static int ring_wait(uint32_t timeout_ms) {
  const uint32_t t0 = core->millis();
  for (;;) {
    uint32_t rp = 0;
    if (core->ft_read(REG_CMD_READ, &rp) != ZM_OK) {
      return RING_GONE;
    }
    if (rp == 0xFFFu) {
      return RING_FAULT;
    }
    if (rp == wp) {
      return RING_OK;
    }
    if (core->millis() - t0 > timeout_ms) {
      return RING_TIMEOUT;
    }
    core->delay(1);
  }
}

/* В кольце не больше limit невыполненных слов (сопроцессор ушёл достаточно далеко). */
static int ring_pending_le(uint32_t limit, uint32_t timeout_ms) {
  const uint32_t t0 = core->millis();
  for (;;) {
    uint32_t rp = 0;
    if (core->ft_read(REG_CMD_READ, &rp) != ZM_OK) {
      return RING_GONE;
    }
    if (rp == 0xFFFu) {
      return RING_FAULT;
    }
    if (((wp - rp) & 0xFFFu) / 4u <= limit) {
      return RING_OK;
    }
    if (core->millis() - t0 > timeout_ms) {
      return RING_TIMEOUT;
    }
    core->delay(1);
  }
}

/* REG_FRAMES дошёл до f (по модулю 2^32): текущий счёт — в *now. RING_TIMEOUT — счёт стоит
   (развёртки FT812 нет). */
static int frames_reach(uint32_t f, uint32_t* now, uint32_t timeout_ms) {
  const uint32_t t0 = core->millis();
  for (;;) {
    if (core->ft_read(REG_FRAMES, now) != ZM_OK) {
      return RING_GONE;
    }
    if ((int32_t)(*now - f) >= 0 || !running) {
      return RING_OK;
    }
    if (core->millis() - t0 > timeout_ms) {
      return RING_TIMEOUT;
    }
    core->delay(1);
  }
}

/* Сброс сопроцессора, как в PG §5.6: кольцо с нуля. */
static void copro_reset(void) {
  const uint32_t one = 1, zero = 0;
  core->ft_write(REG_CPURESET, &one, 1);
  core->ft_write(REG_CMD_READ, &zero, 1);
  core->ft_write(REG_CMD_WRITE, &zero, 1);
  core->ft_write(REG_CPURESET, &zero, 1);
  wp = 0;
}

/* CMD_3D_INFO: оба слова результата — в out (версия; прошлый кадр BL616). */
static int info3d(uint32_t out[2]) {
  const uint32_t at = wp;
  const uint32_t cmd[3] = {CMD_3D_INFO, 0, 0};
  if (ring_put(cmd, 3) != ZM_OK) {
    return RING_GONE;
  }
  int r = ring_wait(2000);
  if (r != RING_OK) {
    return r;
  }
  if (core->ft_read(RAM_CMD + ((at + 4u) & 0xFFFu), &out[0]) != ZM_OK ||
      core->ft_read(RAM_CMD + ((at + 8u) & 0xFFFu), &out[1]) != ZM_OK) {
    return RING_GONE;
  }
  return RING_OK;
}

static void demo_task(void* arg) {
  (void)arg;
  if (!has_ft_api()) {
    core->log("demo3d: firmware has no FT812 host API (ESP 0.1.76+ needed)");
    goto done;
  }
  int rc = core->ft_open(15000);
  if (rc != ZM_OK) {
    core->log("demo3d: FT812 is not available (%d)", rc);
    goto done;
  }
  copro_reset();
  uint32_t info[2];
  int r = info3d(info);
  if (r == RING_FAULT) {
    core->log("demo3d: BL616 has no 3D commands (coprocessor firmware 3 needed)");
    copro_reset();
    goto done;
  }
  if (r != RING_OK || (info[0] >> 24) != 0x3Du) {
    core->log("demo3d: FT812 coprocessor (BL616) does not answer (%d)", r);
    goto done;
  }
  core->log("demo3d: BL616 3D version %u, up to %u triangles", (unsigned)((info[0] >> 16) & 0xFF),
            (unsigned)(info[0] & 0xFFFF));
  /* 1.2: сглаживание SSAA 2×2 (3D версии 2, прошивка BL616 13) — по 10 с без него и с ним, чтобы
     сравнить на экране и в журнале; у версии 1 — всегда без */
  const int ssaa_ok = ((info[0] >> 16) & 0xFF) >= 2;
  sc_ssaa = 0;

  sc_blob_t blobs[16];
  const int nb = sc_assets(blobs, 16);
  for (int i = 0; i < nb; ++i) {
    if (core->ft_write(blobs[i].addr, blobs[i].words, blobs[i].n) != ZM_OK) {
      core->log("demo3d: RAM_G upload failed");
      goto done;
    }
  }

  const uint32_t t0 = core->millis();
  uint32_t frame = 0, frames_5s = 0, t_report = t0, prev_n = 0;
  uint32_t f0 = 0;
  int paced = core->ft_read(REG_FRAMES, &f0) == ZM_OK;
  uint32_t due = f0;                      /* кадр FT812, на котором класть следующий кадр демы */
  while (running) {
    if (paced) {
      uint32_t fnow = 0;
      r = frames_reach(due, &fnow, 200);
      if (r == RING_GONE) {
        core->log("demo3d: FT812 is gone (Tang core switched back?)");
        break;
      }
      if (r == RING_TIMEOUT) {
        paced = 0;
        core->log("demo3d: FT812 frame counter stands: frames by the clock");
      } else if ((int32_t)(fnow - due) > 0) {
        due = fnow;                       /* опоздали (кадр BL616 длиннее): от текущего */
      }
    }
    const uint32_t now = core->millis();
    /* кадр, положенный на кадре FT812 due, виден с due + PACE: его время анимации */
    const uint32_t t_anim = paced ? (uint32_t)((uint64_t)(due + PACE - f0) * FT_FRAME_US / 1000u) : now - t0;
    due += PACE;
    sc_ssaa = ssaa_ok && ((now - t0) / 10000u) % 2u;
    const uint32_t n = sc_frame(ring, frame, t_anim);
    /* Конвейер на один кадр: этот — в кольцо, когда BL616 уже взялся за прошлый (в кольце не
       больше его слов). Глубже нельзя: кадры, собранные разом, несли почти одно время анимации
       и показывались рывками. Разрывов нет: три цели по кругу — 3D кадра идёт до CMD_DLSTART
       (тот ждёт смены прошлого листа) в цель, которой нет ни в показываемом листе, ни в
       ждущем смены (scene.c). */
    r = ring_pending_le(prev_n, 1000);
    if (r == RING_OK && ring_put(ring, n) != ZM_OK) {
      core->log("demo3d: FT812 is gone (Tang core switched back?)");
      break;
    }
    if (r != RING_OK) {
      core->log(r == RING_FAULT ? "demo3d: coprocessor fault" : "demo3d: coprocessor stalled (%d)", r);
      if (r == RING_FAULT) {
        copro_reset();
      }
      break;
    }
    prev_n = n;
    ++frame;
    ++frames_5s;
    if (now - t_report >= 5000) {
      if (info3d(info) == RING_OK) {
        core->log("demo3d: %u.%u fps, BL616 frame %u ms, %u triangles, SSAA %s", (unsigned)(frames_5s / 5),
                  (unsigned)(frames_5s % 5 * 2), (unsigned)(info[1] >> 16), (unsigned)(info[1] & 0xFFFF),
                  !ssaa_ok ? "n/a" : sc_ssaa ? "on" : "off");
      }
      frames_5s = 0;
      t_report = now;
    }
  }

done:
  running = 0;
  if (has_ft_api()) {
    core->ft_close();   /* FT812 — обратно Evo (и после неудачного ft_open) */
  }
  demo_done = 1;
}

/* --- приложение ------------------------------------------------------------------------ */
static int start(const zm_core_t* c) {
  core = c;
  running = 1;
  demo_done = 0;
  wp = 0;
  return core->task_start(demo_task, NULL, 8192, 3, 1);
}

static void stop(void) {
  running = 0;
  for (int i = 0; i < 300 && !demo_done; ++i) {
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
  app.name = "demo3d";
  app.version = "1.2";
  app.command_first = 1;   /* своих команд Z80 нет: пустой диапазон */
  app.command_last = 0;
  app.start = start;
  app.stop = stop;
  app.command = NULL;
  app.poll = NULL;
  *(const zm_app_t**)argv[2] = &app;
  return ZM_APP_ABI_MAJOR;
}
