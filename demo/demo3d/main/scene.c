/* Сцена DEMO3D: тор с гладким светом и шесть кубов на наклонной орбите вокруг него — их
 * считает сопроцессор BL616 (3D-команды VDAC4, bl616/copro/ft_3d.c) в битмап 256×192
 * ARGB1555 с прозрачным фоном; под ним — звёзды «варп» точками FT812 в полном разрешении.
 *
 * Кадр — одна посылка в кольцо: 3D-команды и CMD_3D_RENDER в цель этого кадра → CMD_DLSTART
 * (ждёт прошлой смены листа) → лист: фон, звёзды, цель с увеличением ×4 → CMD_SWAP. Цели три,
 * по кругу: на экране — цель прошлого или позапрошлого кадра, BL616 пишет третью и не ждёт смены
 * листа перед счётом (с двумя целями ждал — до 20–40 мс на кадр).
 *
 * Стоимость кадра у растеризатора Tang (точка за такт, лист — заново на каждой строке): цель на
 * весь экран — 1024 точки строки, лист ~150 слов — ~14 мс из 16,9. Фон — CLEAR (бесплатно).
 */
#include <math.h>
#include <string.h>

#include "scene.h"

/* --- коды ------------------------------------------------------------------------------------ */
#define CMD_DLSTART      0xFFFFFF00u
#define CMD_SWAP         0xFFFFFF01u
#define CMD_SETBITMAP    0xFFFFFF43u
#define CMD_3D_TARGET    0xFFFFFFA0u
#define CMD_3D_PROJECT   0xFFFFFFA1u
#define CMD_3D_IDENTITY  0xFFFFFFA2u
#define CMD_3D_TRANSLATE 0xFFFFFFA3u
#define CMD_3D_ROTATE    0xFFFFFFA4u
#define CMD_3D_PUSH      0xFFFFFFA6u
#define CMD_3D_POP       0xFFFFFFA7u
#define CMD_3D_LIGHT     0xFFFFFFA8u
#define CMD_3D_CLEAR     0xFFFFFFA9u
#define CMD_3D_MESH      0xFFFFFFAAu
#define CMD_3D_RENDER    0xFFFFFFABu

#define MESH_CULL   1u
#define MESH_LIGHT  2u
#define MESH_SMOOTH 4u
#define MESH_STATIC 8u           /* сетка не меняется: BL616 держит её копию (прошивка BL616 6) */

#define DL_CLEAR_COLOR_RGB(r, g, b) (0x02000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define DL_CLEAR(c, s, t)           (0x26000000u | ((c) << 2) | ((s) << 1) | (t))
#define DL_COLOR_RGB(r, g, b)       (0x04000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define DL_COLOR_A(a)               (0x10000000u | (uint32_t)(a))
#define DL_POINT_SIZE(s)            (0x0D000000u | ((uint32_t)(s) & 0x1FFFu))
#define DL_BEGIN(p)                 (0x1F000000u | (p))
#define DL_END()                    0x21000000u
#define DL_VERTEX_FORMAT(f)         (0x27000000u | (f))
#define DL_VERTEX2F(x, y)           (0x40000000u | (((uint32_t)(x) & 0x7FFFu) << 15) | ((uint32_t)(y) & 0x7FFFu))
#define DL_BITMAP_SIZE(w, h)        (0x08000000u | (((uint32_t)(w) & 0x1FFu) << 9) | ((uint32_t)(h) & 0x1FFu))
#define DL_BITMAP_SIZE_H(w, h)      (0x29000000u | ((((uint32_t)(w) >> 9) & 3u) << 2) | (((uint32_t)(h) >> 9) & 3u))
#define DL_TRANSFORM_A(v)           (0x15000000u | ((uint32_t)(v) & 0x1FFFFu))
#define DL_TRANSFORM_E(v)           (0x19000000u | ((uint32_t)(v) & 0x1FFFFu))
#define DL_DISPLAY()                0x00000000u
#define PRIM_BITMAPS 1u
#define PRIM_POINTS  2u
#define FMT_ARGB1555 0u

/* --- ресурсы RAM_G ------------------------------------------------------------------------------- */
#define TOR_U  28
#define TOR_V  14
#define TOR_NV (TOR_U * TOR_V)        /* 392 вершины */
#define TOR_NF (2 * TOR_NV)           /* 784 грани */
#define CUBES  6

#define RAM_TOR_V  0x000000u
#define RAM_TOR_F  0x001000u          /* 784 · 8 = 6272 байта */
#define RAM_CUBE_V 0x003000u
#define RAM_CUBE_F 0x003100u          /* + 0x100 на куб */

static uint32_t tor_v[2 * TOR_NV], tor_f[2 * TOR_NF];
static uint32_t cube_v[16], cube_f[CUBES][24];
static int16_t pts[TOR_NV][3];

static const uint16_t cube_color[CUBES] = {0xF8A0, 0xFFE0, 0x47E8, 0x07FF, 0x5B5F, 0xF81F};

/* Грань наружу: у CMD_3D_MESH нормаль — (c − a) × (b − a) (система левая), поэтому
   стандартное (b − a) × (c − a) должно смотреть внутрь, против (ox, oy, oz). */
static void face(uint32_t *f, int a, int b, int c, uint16_t color, float ox, float oy, float oz)
{
    float ux = (float)(pts[b][0] - pts[a][0]), uy = (float)(pts[b][1] - pts[a][1]), uz = (float)(pts[b][2] - pts[a][2]);
    float wx = (float)(pts[c][0] - pts[a][0]), wy = (float)(pts[c][1] - pts[a][1]), wz = (float)(pts[c][2] - pts[a][2]);
    float nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
    if (nx * ox + ny * oy + nz * oz > 0.0f) {
        int t = b;
        b = c;
        c = t;
    }
    f[0] = (uint32_t)a | ((uint32_t)b << 16);
    f[1] = (uint32_t)c | ((uint32_t)color << 16);
}

static void put_points(uint32_t *v, int n)
{
    for (int i = 0; i < n; i++) {
        v[2 * i] = (uint16_t)pts[i][0] | ((uint32_t)(uint16_t)pts[i][1] << 16);
        v[2 * i + 1] = (uint16_t)pts[i][2];
    }
}

int sc_assets(sc_blob_t *out, int max)
{
    const float pi = 3.14159265f, R = 70.0f, r = 28.0f;
    if (max < 2 + 1 + CUBES)
        return 0;
    /* тор вокруг оси Y */
    for (int i = 0; i < TOR_U; i++)
        for (int j = 0; j < TOR_V; j++) {
            float u = 2 * pi * (float)i / TOR_U, v = 2 * pi * (float)j / TOR_V;
            int16_t *p = pts[i * TOR_V + j];
            p[0] = (int16_t)lroundf((R + r * cosf(v)) * cosf(u));
            p[1] = (int16_t)lroundf(r * sinf(v));
            p[2] = (int16_t)lroundf((R + r * cosf(v)) * sinf(u));
        }
    put_points(tor_v, TOR_NV);
    uint32_t *f = tor_f;
    for (int i = 0; i < TOR_U; i++)
        for (int j = 0; j < TOR_V; j++) {
            int a = i * TOR_V + j, b = ((i + 1) % TOR_U) * TOR_V + j;
            int c = ((i + 1) % TOR_U) * TOR_V + (j + 1) % TOR_V, d = i * TOR_V + (j + 1) % TOR_V;
            float u = 2 * pi * ((float)i + 0.5f) / TOR_U, v = 2 * pi * ((float)j + 0.5f) / TOR_V;
            float ox = cosf(v) * cosf(u), oy = sinf(v), oz = cosf(v) * sinf(u);
            face(f, a, b, c, 0xFD20, ox, oy, oz);      /* золотой */
            face(f + 2, a, c, d, 0xFD20, ox, oy, oz);
            f += 4;
        }
    /* куб ±16; грани — свой цвет у каждого куба */
    for (int i = 0; i < 8; i++) {
        pts[i][0] = (int16_t)((i & 1) ? 16 : -16);
        pts[i][1] = (int16_t)((i & 2) ? 16 : -16);
        pts[i][2] = (int16_t)((i & 4) ? 16 : -16);
    }
    put_points(cube_v, 8);
    static const int q[6][4] = {{0, 1, 3, 2}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}};
    static const float o[6][3] = {{0, 0, -1}, {0, 0, 1}, {0, -1, 0}, {0, 1, 0}, {-1, 0, 0}, {1, 0, 0}};
    for (int k = 0; k < CUBES; k++)
        for (int s = 0; s < 6; s++) {
            face(&cube_f[k][4 * s], q[s][0], q[s][1], q[s][2], cube_color[k], o[s][0], o[s][1], o[s][2]);
            face(&cube_f[k][4 * s + 2], q[s][0], q[s][2], q[s][3], cube_color[k], o[s][0], o[s][1], o[s][2]);
        }
    int n = 0;
    out[n++] = (sc_blob_t){RAM_TOR_V, tor_v, 2 * TOR_NV};
    out[n++] = (sc_blob_t){RAM_TOR_F, tor_f, 2 * TOR_NF};
    out[n++] = (sc_blob_t){RAM_CUBE_V, cube_v, 16};
    for (int k = 0; k < CUBES; k++)
        out[n++] = (sc_blob_t){RAM_CUBE_F + 0x100u * (uint32_t)k, cube_f[k], 24};
    return n;
}

/* --- кадр -------------------------------------------------------------------------------------- */
#define STARS 160

static struct {
    float x, y, z;
} star[STARS];
static uint32_t rng = 0x3D3D3D3Du, last_ms;
static int stars_ready;

static float frand(void)                       /* −1…1 */
{
    rng = rng * 1664525u + 1013904223u;
    return (float)(int32_t)rng / 2147483648.0f;
}

static void star_new(int i, float z)
{
    star[i].x = frand();
    star[i].y = frand() * 0.75f;
    star[i].z = z;
}

static uint32_t fx(float v)                    /* 16.16 */
{
    return (uint32_t)(int32_t)lroundf(v * 65536.0f);
}

static uint32_t turn(float t, float per_s)     /* угол: оборотов в секунду → 1/65536 оборота */
{
    float a = fmodf(t * per_s, 1.0f);
    return (uint32_t)(int32_t)(a * 65536.0f) & 0xFFFFu;
}

int sc_ssaa;

uint32_t sc_frame(uint32_t *w, uint32_t frame, uint32_t t_ms)
{
    uint32_t n = 0;
#define W(v) (w[n++] = (v))
    const float t = (float)t_ms * 0.001f;
    /* Три цели по кругу, и 3D — до CMD_DLSTART: на экране — лист кадра frame − 1 или frame − 2
       (смена листа ещё может ждать), их цели — другие. BL616 считает новый кадр, пока FT812
       меняет лист; с двумя целями он ждал смены (до 20–40 мс) перед каждым кадром */
    static const uint32_t targets[3] = {SC_TARGET_A, SC_TARGET_B, SC_TARGET_C};
    const uint32_t target = targets[frame % 3u];

    /* --- 3D: BL616 ---------------------------------------------------------------------------- */
    W(CMD_3D_TARGET); W(target); W(FMT_ARGB1555 | (sc_ssaa ? 0x100u : 0u)); W(SC_W | (SC_H << 16));
    W(CMD_3D_PROJECT); W(fx(220.0f)); W(fx(8.0f));
    W(CMD_3D_LIGHT); W((uint32_t)(uint16_t)(int16_t)-70 | ((uint32_t)(uint16_t)(int16_t)90 << 16));
    W((uint32_t)(uint16_t)(int16_t)-110 | (52u << 16) | (203u << 24));
    W(CMD_3D_CLEAR); W(0x00000000u);                   /* фон цели прозрачный — под ним звёзды */
    /* тор */
    W(CMD_3D_IDENTITY);
    W(CMD_3D_TRANSLATE); W(0); W(0); W(fx(340.0f));
    W(CMD_3D_ROTATE); W(turn(t, 0.071f)); W(turn(t, 0.113f)); W(turn(t, 0.023f));
    W(CMD_3D_MESH); W(RAM_TOR_V); W(RAM_TOR_F); W(TOR_NV | ((uint32_t)TOR_NF << 16)); W(MESH_CULL | MESH_SMOOTH | MESH_STATIC);
    /* кубы на орбите: плоскость наклонена и покачивается */
    float tilt = 0.06f + 0.035f * sinf(t * 0.5f);
    W(CMD_3D_IDENTITY);
    W(CMD_3D_TRANSLATE); W(0); W(0); W(fx(340.0f));
    W(CMD_3D_ROTATE); W((uint32_t)(int32_t)(tilt * 65536.0f) & 0xFFFFu); W(0); W(turn(t, 0.011f));
    for (int k = 0; k < CUBES; k++) {
        W(CMD_3D_PUSH);
        W(CMD_3D_ROTATE); W(0); W((turn(t, 0.09f) + (uint32_t)k * 65536u / CUBES) & 0xFFFFu); W(0);
        W(CMD_3D_TRANSLATE); W(fx(128.0f)); W(0); W(0);
        W(CMD_3D_ROTATE); W(turn(t, 0.31f + 0.04f * (float)k)); W(turn(t, 0.23f)); W(0);
        W(CMD_3D_MESH); W(RAM_CUBE_V); W(RAM_CUBE_F + 0x100u * (uint32_t)k); W(8u | (12u << 16)); W(MESH_CULL | MESH_LIGHT | MESH_STATIC);
        W(CMD_3D_POP);
    }
    W(CMD_3D_RENDER);
    W(CMD_DLSTART);                                    /* лист — когда прошлый уже показан */

    /* --- лист: фон, звёзды, 3D-цель ×4 -------------------------------------------------------- */
    W(DL_CLEAR_COLOR_RGB(2, 3, 14));
    W(DL_CLEAR(1, 1, 1));
    W(DL_VERTEX_FORMAT(4));
    if (!stars_ready) {
        for (int i = 0; i < STARS; i++)
            star_new(i, 0.05f + 0.95f * (0.5f + 0.5f * frand()));
        stars_ready = 1;
        last_ms = t_ms;
    }
    float dt = (float)(t_ms - last_ms) * 0.001f;
    last_ms = t_ms;
    if (dt > 0.2f)
        dt = 0.2f;
    for (int i = 0; i < STARS; i++) {
        star[i].z -= dt * 0.28f;
        if (star[i].z < 0.05f)
            star_new(i, 1.0f);
    }
    /* три яркости: дальние — тусклые и мелкие, ближние — яркие и крупные */
    static const uint8_t bright[3] = {120, 190, 255};
    static const uint16_t size[3] = {20, 30, 44};    /* радиус, 1/16 точки */
    W(DL_BEGIN(PRIM_POINTS));
    for (int g = 0; g < 3; g++) {
        W(DL_COLOR_RGB(bright[g], bright[g], bright[g] > 200 ? 255 : bright[g] + 20));
        W(DL_POINT_SIZE(size[g]));
        for (int i = 0; i < STARS; i++) {
            float z = star[i].z;
            int grp = z > 0.6f ? 0 : z > 0.3f ? 1 : 2;
            if (grp != g)
                continue;
            float sx = 512.0f + star[i].x / z * 300.0f, sy = 384.0f + star[i].y / z * 300.0f;
            if (sx < 1.0f || sx > 1022.0f || sy < 1.0f || sy > 766.0f) {
                star_new(i, 1.0f);
                continue;
            }
            W(DL_VERTEX2F((int32_t)(sx * 16.0f), (int32_t)(sy * 16.0f)));
        }
    }
    W(DL_END());
    W(DL_COLOR_RGB(255, 255, 255));
    W(CMD_SETBITMAP); W(target); W(FMT_ARGB1555 | ((uint32_t)SC_W << 16)); W(SC_H);
    W(DL_BITMAP_SIZE_H(1024, 768));
    /* BILINEAR, BORDER: края граней и силуэт сглажены. Растеризатору ядра FT812 1.26 — ~27 мс
       на кадр (два прохода на точку), в 3 кадра FT812 (50,8 мс) укладывается; у 1.25 — ~48 мс,
       до 1.25 BILINEAR рисуется как NEAREST */
    W(DL_BITMAP_SIZE(1024, 768) | (1u << 20));
    W(DL_TRANSFORM_A(64));                             /* 1/4 в 8.8: тексель на 4 точки */
    W(DL_TRANSFORM_E(64));
    W(DL_BEGIN(PRIM_BITMAPS));
    W(DL_VERTEX2F(0, 0));
    W(DL_END());
    W(DL_DISPLAY());
    W(CMD_SWAP);
#undef W
    return n;
}
