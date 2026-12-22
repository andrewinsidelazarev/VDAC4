/* sid_synth.inc — СОЗДАН tools/make_sid_synth.py из SID.ELF (Sound/modules/sid/main/sid_source.c, SID 1.9),
 * не править руками. sha256 источника: 2f5e49ff4fd6124a224dec60811937f39ba2715cf887105e5bc2868062b7899e */
/* --- sid_source.c, строки 126-164 --- */
/* Снимок отсчёта: то, что звуковой части cRSID нужно от C64. */
typedef struct {
  int16_t digi;                            /* цифровой звук PSID (cRSID_playPSIDdigi), 0 — нет */
  _Alignas(4) uint8_t chip[CHIPS][SNAP_CHIP]; /* aligned register snapshots */
} Snap;

typedef struct {
  uint32_t step;                           /* шаг фазы за шаг передискретизации */
  uint32_t pw;                             /* порог импульса: 16 бит (WV_PULSE) или 12 (комбинированные) */
  const unsigned char* table;              /* комбинированная волна */
  uint32_t mask;                           /* 6581: старший бит индекса таблицы прочь */
  int env;                                 /* огибающая (у 6581 — через его ЦАП) */
  uint8_t kind, test, sync, ring, dest;    /* dest: 0 — никуда, 1 — мимо фильтра, 2 — в фильтр */
  uint16_t digi_out;                       /* WV_DIGI: старший байт частоты << 8 */
} Voice;

typedef struct {
  Voice voice[3];
  _Alignas(4) uint8_t regs[SNAP_CHIP];
  uint16_t model;
  uint8_t real,valid;
  int cutoff,resonance;
} VoiceCache;

/* Звуковая часть (ядро 1): копии SID cRSID со своими волнами и фильтрами и прочее, что cRSID держит
 * в статических переменных своих функций сведения (C64_SIDrouting.c) и cRSID_generateSample. */
typedef struct {
  cRSID_SIDinstance sid[CHIPS + 1];        /* [1..chips], как cRSID_C64.SID */
  uint8_t rd[CHIPS + 1][0x20];             /* их регистры чтения: OSC3 — отсюда в память C64 */
  int nonfilt[CHIPS + 1], prev_nonfilt[CHIPS + 1];   /* фильтр Найквиста ×2 на SID */
  int filt[CHIPS + 1], prev_filt[CHIPS + 1];
  int oversample_cnt;                      /* cRSID_C64.OverSampleCycleCnt */
  int sample_clock_ratio, attenuation;
  int lfsr;                                /* шум дизеринга cRSID_generateSample */
  short volume_mul;                        /* cRSID.MainVolume * FadeLevel */
  uint8_t chips, stereo;
  int32_t dac_dc[CHIPS + 1];               /* output coupling of calibrated digi DAC, Q8 */
  uint8_t dac_active[CHIPS + 1];
} Synth;
/* --- sid_source.c, строки 207-214 --- */
/* The waveform/filter state is touched for every oversampling step. Prefer
 * internal RAM; the static copy remains available to stand-alone checks and
 * as a fallback. Preserve its dither state across close/open in one module. */
static VoiceCache params_fallback[CHIPS+1];
static VoiceCache* synth_params=params_fallback;
static Synth synth_fallback;
static Synth* synth_state = &synth_fallback;
#define synth (*synth_state)
/* --- sid_source.c, строки 219-224 --- */
typedef struct {
  uint16_t rc[3];                          /* счётчики скорости голосов 1..3 */
  uint8_t state[3], env[3], exp[3];        /* состояние, огибающая, счётчик экспоненты */
  uint32_t until;                         /* next envelope rate event, for all three voices */
  uint8_t cached;
} Adsr;
/* --- sid_source.c, строки 325-336 --- */
static const uint8_t adsr_exponent[256] = {
  1, 30, 30, 30, 30, 30, 30, 16, 16, 16, 16, 16, 16, 16, 16, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 4, 4, 4, 4, 4,
  4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};
static const uint16_t adsr_periods[16] = {9,    32,   63,   95,   149,   220,   267,   313,
                                         392,  977,  1954, 3126, 3907, 11720, 19532, 31251};
/* --- sid_source.c, строки 339-393 --- */
static INLINE void adsr_run(Adsr* e, const uint8_t* regs, uint32_t cycles) {
  enum { GATE = 0x01, ATTACK = 0x80, DECAYSUSTAIN = 0x40, HOLDZERON = 0x10, RC_RANGE = 0x8000 };
  if (MOSTLY(e->cached && cycles < e->until)) {
    e->rc[0] = (uint16_t)((e->rc[0] + cycles) & 0x7FFF);
    e->rc[1] = (uint16_t)((e->rc[1] + cycles) & 0x7FFF);
    e->rc[2] = (uint16_t)((e->rc[2] + cycles) & 0x7FFF);
    e->until -= cycles;
    return;
  }
  uint32_t next = UINT32_MAX;
  for (unsigned v = 0; v < 3; ++v) {
    const uint8_t* r = regs + 7 * v;
    const uint8_t ctrl = r[4], ad = r[5], sr = r[6];
    uint8_t state = e->state[v];
    uint32_t rc = e->rc[v];
    uint8_t env = e->env[v], exp = e->exp[v];
    if (RARELY((state & GATE) != (ctrl & GATE))) {      /* фронт gate */
      if (state & GATE) state &= (uint8_t)~(GATE | ATTACK | DECAYSUSTAIN);
      else state = GATE | ATTACK | DECAYSUSTAIN | HOLDZERON;
    }
    uint32_t left = cycles;
    for (;;) {
      const uint32_t period = adsr_periods[state & ATTACK ? ad >> 4 : state & DECAYSUSTAIN ? ad & 0x0F : sr & 0x0F];
      const uint32_t until = rc < period ? period - rc : RC_RANGE - rc + period;
      if (MOSTLY(until > left)) {
        rc += left;
        if (rc >= RC_RANGE) rc -= RC_RANGE;
        break;
      }
      left -= until;
      rc = 0;                                            /* совпадение: rc -= period */
      if ((state & ATTACK) || ++exp == adsr_exponent[env]) {
        exp = 0;
        if (state & HOLDZERON) {
          if (state & ATTACK) {
            ++env;
            if (env == 0xFF) state &= (uint8_t)~ATTACK;
          } else if (!(state & DECAYSUSTAIN) || env != (sr & 0xF0) + (sr >> 4)) {
            --env;
            if (env == 0) state &= (uint8_t)~HOLDZERON;
          }
        }
      }
    }
    e->state[v] = state;
    e->rc[v] = (uint16_t)rc;
    e->env[v] = env;
    e->exp[v] = exp;
    const uint32_t period = adsr_periods[state & ATTACK ? ad >> 4 : state & DECAYSUSTAIN ? ad & 0x0F : sr & 0x0F];
    const uint32_t until = rc < period ? period - rc : RC_RANGE - rc + period;
    if (until < next) next = until;
  }
  e->until = next;
  e->cached = 1;
}
/* --- sid_source.c, строки 531-1037 --- */
enum {
  WV_NONE, WV_NOISE, WV_PULSE, WV_SAW, WV_TRI, WV_COMBINED, WV_COMBINED_PULSE, WV_PULTRI, WV_HOLD,
  WV_DIGI, WV_ZERO
};


enum { CYCLES = CRSID_OVERSAMPLING_CYCLES, ACC_RANGE = 0x1000000, ACC_MSB = 0x800000, NOISE_CLOCK = 0x100000,
       WAVE_MID = 0x8000, ENV_DIV = 256 * CRSID_WAVGEN_PREDIV, DIGI_HOLD = 24, STEPS_MAX = 8 };

#include "synth_params.h"

/* Один голос на все шаги отсчёта — короткий цикл под его волну. ring_in и rise_in — старший бит фазы
 * предыдущего голоса и его подъём на каждом шаге (синхронизация, кольцо), ring_out и rise_out — свои,
 * для следующего голоса; wave — волна голоса на каждом шаге. */
typedef struct {
  uint32_t acc, prev, out, lfsr;
  int digi;
} VoiceState;

static INLINE void voice_pass(const Voice* x, VoiceState* vs, int real, unsigned steps, const uint32_t* ring_in,
                              const uint8_t* rise_in, uint32_t* ring_out, uint8_t* rise_out, uint32_t* wave) {
  uint32_t a = vs->acc, prev = vs->prev, w = vs->out;
  const uint32_t step = x->step;
  const int plain = !x->test && !x->sync;  /* фаза только растёт: самый частый случай */
/* Фаза шага s: тест — 0, синхронизация по подъёму предыдущего голоса — 0, иначе + шаг по модулю 2^24. */
#define PHASE(s)                                                              \
  if (MOSTLY(plain)) {                                                        \
    a = (a + step) & (ACC_RANGE - 1);                                         \
  } else if (x->test || (x->sync && rise_in[s])) {                            \
    a = 0;                                                                    \
  } else {                                                                    \
    a = (a + step) & (ACC_RANGE - 1);                                         \
  }                                                                           \
  const uint32_t msb = a & ACC_MSB;                                           \
  rise_out[s] = msb > (prev & ACC_MSB);                                       \
  ring_out[s] = msb
  switch (x->kind) {
    case WV_SAW:
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        wave[s] = w = a >> 8;
        prev = a;
      }
      break;
    case WV_PULSE:
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        wave[s] = w = (a >> 8) >= x->pw || x->test ? 0xFFFF : 0;
        prev = a;
      }
      break;
    case WV_TRI:
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        if (MOSTLY(!real || vs->digi <= 0)) {
          const uint32_t t = a ^ (x->ring ? ring_in[s] : 0);
          w = ((t ^ (t & ACC_MSB ? ACC_RANGE - 1 : 0)) >> 7) & 0xFFFF;
        } else {
          vs->digi -= CYCLES;                /* SounDemon: треугольник не трогает ЦАП */
        }
        wave[s] = w;
        prev = a;
      }
      break;
    case WV_NOISE: {
      uint32_t t = vs->lfsr;
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        if (RARELY((a & NOISE_CLOCK) != (prev & NOISE_CLOCK))) {
          const uint32_t fb = ((t & 0x400000) ^ ((t & 0x20000) << 5)) != 0;
          t = ((t << 1) | fb | x->test) & 0x7FFFFF;
        }
        wave[s] = w = ((t & 0x100000) >> 5) | ((t & 0x40000) >> 4) | ((t & 0x4000) >> 1) | ((t & 0x800) << 1) |
                      ((t & 0x200) << 2) | ((t & 0x20) << 5) | ((t & 0x04) << 7) | ((t & 0x01) << 8);
        prev = a;
      }
      vs->lfsr = t;
      break;
    }
    case WV_COMBINED:
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        wave[s] = w = (uint32_t)x->table[(a >> 12) & x->mask] << 8;
        prev = a;
      }
      break;
    case WV_COMBINED_PULSE:
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        wave[s] = w = (a >> 12) >= x->pw || x->test ? (uint32_t)x->table[(a >> 12) & x->mask] << 8 : 0;
        prev = a;
      }
      break;
    case WV_PULTRI:
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        const uint32_t t = a ^ (x->ring ? ring_in[s] : 0);
        wave[s] = w = (a >> 12) >= x->pw || x->test ? (uint32_t)x->table[t >> 12] << 8 : 0;
        prev = a;
      }
      break;
    case WV_DIGI:
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        wave[s] = w = x->digi_out;
        vs->digi = DIGI_HOLD;
        prev = a;
      }
      break;
    case WV_ZERO:
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        wave[s] = w = 0;
        prev = a;
      }
      break;
    default:                                 /* WV_HOLD: ЦАП держит прежнее */
      for (unsigned s = 0; s < steps; ++s) {
        PHASE(s);
        wave[s] = w;
        prev = a;
      }
      break;
  }
#undef PHASE
  vs->acc = a;
  vs->prev = prev;
  vs->out = w;
}

/* Independent voices need only their final phase/rise for the next sample.
 * HOLD/ZERO/DIGI and muted simple waves have no intermediate state to retain.
 * Keep every oversampling contribution for the Nyquist filters, but avoid
 * temporary wave/ring arrays and repeated multiplication of pulse levels. */
static INLINE int voice_flat(const Voice* x,VoiceState* vs,int real,unsigned steps,
                             int* nonfilt,int* filt,uint32_t* ring_last,uint8_t* rise_last) {
  if(!steps)return 0;
  if(x->kind!=WV_HOLD&&x->kind!=WV_ZERO&&x->kind!=WV_DIGI&&
     x->kind!=WV_PULSE&&x->kind!=WV_SAW&&x->kind!=WV_TRI)return 0;
  if(x->kind==WV_TRI&&real&&vs->digi>0)return 0;
  const unsigned kind=x->kind;
  const int env=x->dest?x->env:0;
  int* to=x->dest==2?filt:nonfilt;
  uint32_t a=vs->acc,w=vs->out;
  const int constant=kind==WV_HOLD||kind==WV_ZERO||kind==WV_DIGI||x->test;
  if(constant||!env) {
    a=x->test?0:(a+x->step*steps)&(ACC_RANGE-1);
    switch(kind) {
      case WV_ZERO:w=0;break;
      case WV_DIGI:w=x->digi_out;vs->digi=DIGI_HOLD;break;
      case WV_PULSE:w=x->test||(a>>8)>=x->pw?0xFFFF:0;break;
      case WV_SAW:w=a>>8;break;
      case WV_TRI:w=((a^(a&ACC_MSB?ACC_RANGE-1:0))>>7)&0xFFFF;break;
      default:break;
    }
    const int value=((int)w-WAVE_MID)*env/ENV_DIV;
    if(value)for(unsigned s=0;s<steps;++s)to[s]+=value;
  } else if(kind==WV_PULSE) {
    const int low=-(int)WAVE_MID*env/ENV_DIV,high=(0xFFFF-WAVE_MID)*env/ENV_DIV;
    for(unsigned s=0;s<steps;++s) {
      a=(a+x->step)&(ACC_RANGE-1);
      w=(a>>8)>=x->pw?0xFFFF:0;
      to[s]+=w?high:low;
    }
  } else {
    for(unsigned s=0;s<steps;++s) {
      a=(a+x->step)&(ACC_RANGE-1);
      w=kind==WV_SAW?a>>8:((a^(a&ACC_MSB?ACC_RANGE-1:0))>>7)&0xFFFF;
      to[s]+=((int)w-WAVE_MID)*env/ENV_DIV;
    }
  }
  const uint32_t before_last=x->test?0:steps>1?(a-x->step)&(ACC_RANGE-1):vs->prev;
  *ring_last=a&ACC_MSB;
  *rise_last=(a&ACC_MSB)>(before_last&ACC_MSB);
  vs->acc=vs->prev=a;vs->out=w;
  return 1;
}

static INLINE void synth_chip(cRSID_SIDinstance* sid, const uint8_t* regs, const uint8_t* env, unsigned steps,
                              int* nonfilt_io, int* prev_nonfilt_io, int* filt_io, int* prev_filt_io, VoiceCache* params) {
  /* Удерживаемый TEST + pulse: все фазы нулевые, выходы постоянны. Сохраняем
   * точную последовательность фильтра Найквиста и состояние для выхода из TEST. */
  if (RARELY((regs[4] & 0xF8) == 0x48 && (regs[11] & 0xF8) == 0x48 &&
             (regs[18] & 0xF8) == 0x48)) {
    params->valid=0;
    int to_nonfilt = 0, to_filt = 0;
    const unsigned route = regs[0x17], volband = regs[0x18];
    for (unsigned i = 0; i < 3; ++i) {
      const unsigned voice = 7 * i;
      const int e = sid->ChipModel == 8580 ? env[i] : cRSID_ADSR_DAC_6581[env[i]];
      const int value = (0xFFFF - WAVE_MID) * e / ENV_DIV;
      if (route & (1u << i)) to_filt += value;
      else if (i != 2 || !(volband & 0x80)) to_nonfilt += value;
      sid->PhaseAccu[voice] = sid->PrevPhaseAccu[voice] = 0;
      sid->PrevWavGenOut[voice] = 0xFFFF;
    }
    sid->RingSourceMSB = sid->SyncSourceMSBrise = 0;
    sid->BasePtrRD[0x1B] = 0xFF;
    int nonfilt = *nonfilt_io, prev_nonfilt = *prev_nonfilt_io;
    int filt = *filt_io, prev_filt = *prev_filt_io;
    int sum_nonfilt = 0, sum_filt = 0;
    for (unsigned i = 0; i < steps; ++i) {
      int t = prev_nonfilt; prev_nonfilt = nonfilt;
      nonfilt += (to_nonfilt + nonfilt * 3 - (t << 2)) >> 3;
      t = prev_filt; prev_filt = filt;
      filt += (to_filt + filt * 3 - (t << 2)) >> 3;
      sum_nonfilt += nonfilt; sum_filt += filt;
    }
    *nonfilt_io = nonfilt; *prev_nonfilt_io = prev_nonfilt;
    *filt_io = filt; *prev_filt_io = prev_filt;
    sid->NonFiltedSample = sum_nonfilt / (int)steps;
    sid->FilterInputSample = sum_filt / (int)steps;
    return;
  }

  const int count=(int)steps;
  const int real=cRSID_C64.RealSIDmode;
  synth_prepare_params(params,sid,regs,env,real);
  Voice* v=params->voice;
  /* Состояние голосов — в регистры. */
  uint32_t acc0 = (uint32_t)sid->PhaseAccu[0], acc1 = (uint32_t)sid->PhaseAccu[7], acc2 = (uint32_t)sid->PhaseAccu[14];
  uint32_t prev0 = (uint32_t)sid->PrevPhaseAccu[0], prev1 = (uint32_t)sid->PrevPhaseAccu[7],
           prev2 = (uint32_t)sid->PrevPhaseAccu[14];
  uint32_t out[3] = {sid->PrevWavGenOut[0], sid->PrevWavGenOut[7], sid->PrevWavGenOut[14]};
  int digi[3] = {sid->PrevSounDemonDigiWF[0], sid->PrevSounDemonDigiWF[7], sid->PrevSounDemonDigiWF[14]};
  uint32_t lfsr[3] = {sid->NoiseLFSR[0], sid->NoiseLFSR[7], sid->NoiseLFSR[14]};
  uint32_t ring = sid->RingSourceMSB;
  unsigned rise = sid->SyncSourceMSBrise;
  int nonfilt = *nonfilt_io, prev_nonfilt = *prev_nonfilt_io, filt = *filt_io, prev_filt = *prev_filt_io;
  int sum_nonfilt = 0, sum_filt = 0;

  if (MOSTLY(!v[0].sync && !v[0].ring)) {
    /* Голос 1 не берёт ничего у голоса 3 прошлого шага — голоса по очереди, каждый на все шаги:
     * голос 2 получает старший бит и подъём голоса 1 по шагам из массивов, голос 3 — голоса 2. */
    VoiceState vs[3];
    const uint32_t accs[3] = {acc0, acc1, acc2}, prevs[3] = {prev0, prev1, prev2};
    uint32_t ring_s[4][STEPS_MAX], wave[STEPS_MAX];
    uint8_t rise_s[4][STEPS_MAX];
    int to_nonfilt[STEPS_MAX] = {0}, to_filt[STEPS_MAX] = {0};
    const int independent=!(v[1].sync||v[1].ring||v[2].sync||v[2].ring);
    for (unsigned i = 0; i < 3; ++i) {
      vs[i].acc = accs[i];
      vs[i].prev = prevs[i];
      vs[i].out = out[i];
      vs[i].lfsr = lfsr[i];
      vs[i].digi = digi[i];
      if(independent&&voice_flat(&v[i],&vs[i],real,steps,to_nonfilt,to_filt,
                                  &ring_s[i+1][steps-1],&rise_s[i+1][steps-1]))continue;
      voice_pass(&v[i], &vs[i], real, steps, ring_s[i], rise_s[i], ring_s[i + 1], rise_s[i + 1], wave);
      const int e = v[i].env;
      if (v[i].dest != 0 && e != 0) {      /* огибающая 0 или голос никуда — вклада нет */
        int* to = v[i].dest == 2 ? to_filt : to_nonfilt;
        for (unsigned s = 0; s < steps; ++s) to[s] += ((int)wave[s] - WAVE_MID) * e / ENV_DIV;
      }
    }
    for (unsigned s = 0; s < steps; ++s) {
      int t = prev_nonfilt;
      prev_nonfilt = nonfilt;
      nonfilt += (to_nonfilt[s] + nonfilt * 3 - (t << 2)) >> 3;
      t = prev_filt;
      prev_filt = filt;
      filt += (to_filt[s] + filt * 3 - (t << 2)) >> 3;
      sum_nonfilt += nonfilt;
      sum_filt += filt;
    }
    acc0 = vs[0].acc, acc1 = vs[1].acc, acc2 = vs[2].acc;
    prev0 = vs[0].prev, prev1 = vs[1].prev, prev2 = vs[2].prev;
    for (unsigned i = 0; i < 3; ++i) {
      out[i] = vs[i].out;
      lfsr[i] = vs[i].lfsr;
      digi[i] = vs[i].digi;
    }
    ring = ring_s[3][steps - 1];
    rise = rise_s[3][steps - 1];
    steps = 0;                               /* общий цикл ниже — не нужен */
  }

  for (unsigned s = 0; s < steps; ++s) {
    int to_nonfilt = 0, to_filt = 0;
    for (unsigned i = 0; i < 3; ++i) {
      const Voice* x = &v[i];
      uint32_t* accp = i == 0 ? &acc0 : i == 1 ? &acc1 : &acc2;
      uint32_t* prevp = i == 0 ? &prev0 : i == 1 ? &prev1 : &prev2;
      uint32_t a = *accp;
      if (RARELY(x->test || (x->sync && rise))) a = 0;           /* тест или синхронизация */
      else {
        a += x->step;
        if (RARELY(a >= ACC_RANGE)) a -= ACC_RANGE;
      }
      a &= ACC_RANGE - 1;
      const uint32_t msb = a & ACC_MSB;
      rise = msb > (*prevp & ACC_MSB);
      uint32_t w = out[i];
      switch (x->kind) {
        case WV_SAW: w = a >> 8; break;
        case WV_PULSE: w = (a >> 8) >= x->pw || x->test ? 0xFFFF : 0; break;
        case WV_TRI:
          if (MOSTLY(!real || digi[i] <= 0)) {
            const uint32_t t = a ^ (x->ring ? ring : 0);
            w = ((t ^ (t & ACC_MSB ? ACC_RANGE - 1 : 0)) >> 7) & 0xFFFF;
          } else {
            digi[i] -= CYCLES;
          }
          break;
        case WV_NOISE: {
          uint32_t t = lfsr[i];
          if (RARELY((a & NOISE_CLOCK) != (*prevp & NOISE_CLOCK))) {
            const uint32_t fb = ((t & 0x400000) ^ ((t & 0x20000) << 5)) != 0;
            t = ((t << 1) | fb | x->test) & 0x7FFFFF;
            lfsr[i] = t;
          }
          w = ((t & 0x100000) >> 5) | ((t & 0x40000) >> 4) | ((t & 0x4000) >> 1) | ((t & 0x800) << 1) |
              ((t & 0x200) << 2) | ((t & 0x20) << 5) | ((t & 0x04) << 7) | ((t & 0x01) << 8);
          break;
        }
        case WV_COMBINED: w = (uint32_t)x->table[(a >> 12) & x->mask] << 8; break;
        case WV_COMBINED_PULSE:
          w = (a >> 12) >= x->pw || x->test ? (uint32_t)x->table[(a >> 12) & x->mask] << 8 : 0;
          break;
        case WV_PULTRI: {
          const uint32_t t = a ^ (x->ring ? ring : 0);
          w = (a >> 12) >= x->pw || x->test ? (uint32_t)x->table[t >> 12] << 8 : 0;
          break;
        }
        case WV_DIGI: w = x->digi_out; digi[i] = DIGI_HOLD; break;
        case WV_ZERO: w = 0; break;
        default: break;                                          /* WV_HOLD: ЦАП держит */
      }
      out[i] = w;
      *prevp = a;
      *accp = a;
      ring = msb;
      if (x->dest == 2) to_filt += ((int)w - WAVE_MID) * x->env / ENV_DIV;
      else if (x->dest == 1) to_nonfilt += ((int)w - WAVE_MID) * x->env / ENV_DIV;
    }
    /* Чебышёв 2-го порядка ~18 кГц: output += (input + output*3 - prev*4) >> 3 */
    int t = prev_nonfilt;
    prev_nonfilt = nonfilt;
    nonfilt += (to_nonfilt + nonfilt * 3 - (t << 2)) >> 3;
    t = prev_filt;
    prev_filt = filt;
    filt += (to_filt + filt * 3 - (t << 2)) >> 3;
    sum_nonfilt += nonfilt;
    sum_filt += filt;
  }
  sid->PhaseAccu[0] = (int)acc0, sid->PhaseAccu[7] = (int)acc1, sid->PhaseAccu[14] = (int)acc2;
  sid->PrevPhaseAccu[0] = (int)prev0, sid->PrevPhaseAccu[7] = (int)prev1, sid->PrevPhaseAccu[14] = (int)prev2;
  for (unsigned i = 0; i < 3; ++i) {
    sid->PrevWavGenOut[7 * i] = out[i];
    sid->PrevSounDemonDigiWF[7 * i] = (signed char)digi[i];
    sid->NoiseLFSR[7 * i] = lfsr[i];
  }
  sid->RingSourceMSB = ring;
  sid->SyncSourceMSBrise = (unsigned char)rise;
  sid->BasePtrRD[0x1B] = (unsigned char)(out[2] >> 8);           /* OSC3 */
  *nonfilt_io = nonfilt, *prev_nonfilt_io = prev_nonfilt, *filt_io = filt, *prev_filt_io = prev_filt;
  sid->NonFiltedSample = sum_nonfilt / count;
  sid->FilterInputSample = sum_filt / count;
}

/* cRSID_emulateOversampledSIDwaves + cRSID_emulateOversampledSIDoutputs (C64_SIDrouting.c) и конец
 * cRSID_generateSample (host/audio.c) — на копиях SID synth. Отсчёт int16 в pcm[0..1]. */
/* Frozen DC voices, two routed through the filter: D418's filter/voice3 bits
 * form additional DAC levels. Splitting D418 into a smoothed volume and a
 * separate 4-bit digi, as cRSID does, destroys this encoding. Match the hardware
 * setup, not a tune name. The measured table applies only to an 8580. */
static INLINE int mahoney_mode(const cRSID_SIDinstance* sid, const uint8_t* r) {
  return sid->ChipModel == 8580 && r[4] == 0x49 && r[11] == 0x49 && r[18] == 0x49 &&
         (r[6] & 0xF0) == 0xF0 && (r[13] & 0xF0) == 0xF0 && (r[20] & 0xF0) == 0xF0 &&
         (r[21] & 7) == 7 && r[22] == 0xFF && r[23] == 3;
}

static INLINE int synth_output(unsigned n) {
  cRSID_SIDinstance* sid = &synth.sid[n];
  const int ordinary = synth_cached_output(sid,&synth_params[n]); /* keep state on mode transitions */
  if (RARELY(cRSID_C64.RealSIDmode && mahoney_mode(sid, sid->BasePtr))) {
    const int signal = mahoney_dac_8580[sid->BasePtr[24]] * 4;
    /* AC coupling: keep DC out of normalization/limiting and DMA gaps.
     * One pole ~14 Hz at 44.1 kHz; Q8 retains fractional state. */
    if (!synth.dac_active[n]) synth.dac_dc[n] = signal * 256;
    synth.dac_active[n] = 1;
    synth.dac_dc[n] += (signal * 256 - synth.dac_dc[n]) / 512;
    sid->Output = signal - synth.dac_dc[n] / 256;
    return sid->Output;
  }
  synth.dac_active[n] = 0;
  return ordinary;
}

static INLINE void synth_sample(const Snap* snap, int16_t* pcm) {
  Synth* const st = &synth;
  FASTVAR int Temp;
  FASTVAR unsigned char HQsampleCount = 0;
  cRSID_SIDwavOutput w;
  const unsigned chips = st->chips;

#ifndef SID_CRSID_WAVES
  /* Шагов передискретизации в отсчёте (5 или 6) — как считает cRSID. */
  unsigned steps = 0;
  while (st->oversample_cnt <= st->sample_clock_ratio) {
    st->oversample_cnt += (CRSID_OVERSAMPLING_CYCLES << CRSID_CLOCK_FRACTIONAL_BITS);
    ++steps;
  }
  st->oversample_cnt -= st->sample_clock_ratio;
  PROF_AT(t4);
  for (unsigned n = 1; n <= chips; ++n) {
    cRSID_SIDinstance* sid = &st->sid[n];
    sid->BasePtr = (unsigned char*)snap->chip[n - 1];
    synth_chip(sid, snap->chip[n - 1], snap->chip[n - 1] + SNAP_ENV, steps, &st->nonfilt[n], &st->prev_nonfilt[n],
               &st->filt[n], &st->prev_filt[n], &synth_params[n]);
  }
  PROF_ADD(PROF_WAVES, t4);
  (void)Temp;
  (void)HQsampleCount;
  (void)w;
#else
  /* Сверка: волны самим cRSID (cRSID_emulateHQwaves на каждом шаге). */
  for (unsigned n = 1; n <= chips; ++n) {
    cRSID_SIDinstance* sid = &st->sid[n];
    sid->BasePtr = (unsigned char*)snap->chip[n - 1];
    sid->EnvelopeCounter[0] = snap->chip[n - 1][SNAP_ENV];
    sid->EnvelopeCounter[7] = snap->chip[n - 1][SNAP_ENV + 1];
    sid->EnvelopeCounter[14] = snap->chip[n - 1][SNAP_ENV + 2];
    sid->NonFiltedSample = sid->FilterInputSample = 0;
  }
  while (st->oversample_cnt <= st->sample_clock_ratio) {
    for (unsigned n = 1; n <= chips; ++n) {
      cRSID_SIDinstance* sid = &st->sid[n];
      PROF_AT(t4);
      w = cRSID_emulateHQwaves(sid, CRSID_OVERSAMPLING_CYCLES);
      PROF_ADD(PROF_WAVES, t4);
      PROF_AT(t5);
      /* Чебышёв 2-го порядка ~18 кГц: output += (input + output*3 - prev*4) >> 3 */
      Temp = st->prev_nonfilt[n];
      st->prev_nonfilt[n] = st->nonfilt[n];
      st->nonfilt[n] += (w.NonFilted + st->nonfilt[n] * 3 - (Temp << 2)) >> 3;
      Temp = st->prev_filt[n];
      st->prev_filt[n] = st->filt[n];
      st->filt[n] += (w.FilterInput + st->filt[n] * 3 - (Temp << 2)) >> 3;
      /* cRSID 1.58 четвёртой SID складывает фильтр третьей (FiltSample3) — здесь каждой свой. */
      sid->NonFiltedSample += st->nonfilt[n];
      sid->FilterInputSample += st->filt[n];
      PROF_ADD(PROF_NYQ, t5);
    }
    ++HQsampleCount;
    st->oversample_cnt += (CRSID_OVERSAMPLING_CYCLES << CRSID_CLOCK_FRACTIONAL_BITS);
  }
  st->oversample_cnt -= st->sample_clock_ratio;

  for (unsigned n = 1; n <= chips; ++n) {
    st->sid[n].NonFiltedSample /= HQsampleCount;
    st->sid[n].FilterInputSample /= HQsampleCount;
  }
#endif
  PROF_AT(t6);

  int L, R;
  if (st->stereo == CRSID_CHANNELMODE_MONO) {
    L = synth_output(1);
    for (unsigned n = 2; n <= chips; ++n) L += synth_output(n);
    R = L /= st->attenuation;
  } else {                                 /* CRSID_CHANNELMODE_NARROW: узкое стерео */
    L = R = 0;
    for (unsigned n = 1; n <= chips; ++n) {
      cRSID_SIDinstance* sid = &st->sid[n];
      const int Tmp = synth_output(n);
      const int Tmp2 = Tmp >> CRSID_CHANNELPANNING_DIVSHIFTS;
      if (sid->Channel == CRSID_CHANNEL_LEFT) {
        if (st->dac_active[n]) L += Tmp * 2; /* a stereo DAC has independent channels */
        else { L += Tmp + Tmp2; R += Tmp - Tmp2; }
      } else if (sid->Channel == CRSID_CHANNEL_RIGHT) {
        if (st->dac_active[n]) R += Tmp * 2;
        else { R += Tmp + Tmp2; L += Tmp - Tmp2; }
      } else {
        L += Tmp;
        R += Tmp;
      }
    }
    L /= st->attenuation;
    R /= st->attenuation;
  }
  PROF_ADD(PROF_OUT, t6);
  PROF_AT(t7);
  /* Конец cRSID_generateSample: цифровой звук PSID, громкость, шум дизеринга, насыщение. */
  enum { MIX_SCALING = 256 * 16, DITHERNOISE_DIVSHIFTS = 6, DITHERNOISE_MID = 2 };
  L += snap->digi;
  R += snap->digi;
  L = (L * st->volume_mul) / MIX_SCALING;
  R = (R * st->volume_mul) / MIX_SCALING;
  const int fb = ((st->lfsr & 0x800000) ^ ((st->lfsr & 0x004000) << 9));
  st->lfsr <<= 1;
  if (fb) st->lfsr |= 2;
  const int lfsr = st->lfsr;
  const signed short Insert =
      (signed char)((unsigned char)((((lfsr >> 16) & 0x99) + ((lfsr >> 8) & 0x72) + (lfsr & 0xB4) + 0x7C) &
                                    0xFF) >> DITHERNOISE_DIVSHIFTS) -
      DITHERNOISE_MID;
  L += Insert;
  R += Insert;
  if (RARELY(L >= 32767)) L = 32767;
  else if (RARELY(L <= -32768)) L = -32768;
  if (RARELY(R >= 32767)) R = 32767;
  else if (RARELY(R <= -32768)) R = -32768;
  pcm[0] = (int16_t)L;
  pcm[1] = (int16_t)R;
  PROF_ADD(PROF_POST, t7);
}
/* --- sid_source.c, строки 1048-1070 --- */
static void synth_reset(unsigned chips) {
  static int lfsr = 0x0055A5AA;            /* шум дизеринга идёт дальше, как static в cRSID */
  if (synth.chips != 0) lfsr = synth.lfsr;
  memset(&synth, 0, sizeof(synth));
  memset(synth_params,0,(chips+1)*sizeof(*synth_params));
  synth.chips = (uint8_t)chips;
  synth.stereo = chips > 1 ? cRSID.Stereo : CRSID_CHANNELMODE_MONO;
  synth.sample_clock_ratio = cRSID_C64.SampleClockRatio;
  synth.attenuation = cRSID_C64.Attenuation;
  synth.oversample_cnt = cRSID_C64.OverSampleCycleCnt;
  synth.volume_mul = (short)(cRSID.MainVolume * cRSID_C64.FadeLevel);
  synth.lfsr = lfsr;
  for (unsigned n = 1; n <= chips; ++n) {
    synth.sid[n] = cRSID_C64.SID[n];
    synth.sid[n].BasePtrRD = synth.rd[n];
  }
  /* Теневые копии звуковой задачи cRSID (cRSID_generateSound) — для кода cRSID на ядре 1. */
  cRSID_C64.RealSIDmode = cRSID.RealSIDmode;
  cRSID_C64.AudioThread_SIDchipCount = cRSID_C64.SIDchipCount;
  cRSID_C64.Stereo = synth.stereo;
  cRSID_C64.HighQualitySID = cRSID.HighQualitySID;
  cRSID_C64.HighQualityResampler = cRSID.HighQualityResampler;
}
