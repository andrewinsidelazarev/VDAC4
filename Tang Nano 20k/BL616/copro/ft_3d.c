/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 3D сопроцессора — свои команды VDAC4, которых нет у FT812/BT81x (коды 0xFFFFFFA0…0xFFFFFFAF).
 * Универсальные команды версии 3 (AD/AE/AF): см. vdac3d.h и docs/3d-api-v3.md.
 *
 * Растеризатор Tang рисует дисплей-лист заново на каждой строке и косых краёв не умеет, поэтому
 * сцену считает BL616 целиком: преобразование, отсечение, свет, растеризацию с z-буфером. Итог —
 * обычный битмап в RAM_G (цель), который хост показывает сам: CMD_SETBITMAP, BITMAPS, при нужде
 * с увеличением (CMD_SCALE + CMD_SETMATRIX). Цель считается полосами (до FTC3D_STRIP байтов), и
 * каждая полоса сразу уходит в RAM_G: память BL616 — только на полосу, а размер цели — любой до
 * 1024 точек в ширину. Предел скорости — SPI к ПЛИС (~3 МБ/с): 256×192 по байту на точку —
 * ~15 мс, по два байта — ~30 мс. Пока BL616 пишет цель, её не надо показывать: две цели
 * (A, B) и смена в листе вместе с CMD_SWAP.
 *
 * Команды (параметры — слова кольца; 16.16 — число с фиксированной точкой, угол — доля оборота
 * в 1/65536, как у CMD_ROTATE):
 *   A0 CMD_3D_TARGET(addr, format, w | h << 16)   цель: RAM_G, адрес кратен 4; форматы — RGB565,
 *        ARGB1555 (фон — с альфой CMD_3D_CLEAR), RGB332, ARGB2 (с упорядоченным дизерингом), L8;
 *        w 4…1024 кратно 4, h 1…2048. Центр проекции — середина цели. format | 0x100 (версия 2)
 *        — сглаживание SSAA 2×2: 4 отсчёта на точку по повёрнутой сетке, среднее — в цель; цель
 *        и канал к ПЛИС те же, счёт точек — вчетверо. Прошивка версии 1 такой формат отвергает.
 *   A1 CMD_3D_PROJECT(focal, znear)       перспектива, 16.16: x' = w/2 + focal·x/z,
 *        y' = h/2 − focal·y/z; видно то, что дальше znear. Камера в начале координат, x вправо,
 *        y вверх, z — от зрителя.
 *   A2 CMD_3D_IDENTITY  A3 CMD_3D_TRANSLATE(x, y, z)  A4 CMD_3D_ROTATE(ax, ay, az)
 *   A5 CMD_3D_SCALE(sx, sy, sz)  A6 CMD_3D_PUSH  A7 CMD_3D_POP
 *        матрица модель-вид, как у OpenGL: каждая команда умножает её справа, т. е. последняя
 *        действует на вершины первой. ROTATE — вокруг X, затем Y, затем Z (M = M·Rz·Ry·Rx);
 *        положительный угол поворачивает X к Y, Y к Z, Z к X. Стек — FTC3D_STACK матриц.
 *   A8 CMD_3D_LIGHT(x | y << 16, z | ambient << 16 | diffuse << 24)   направление на свет
 *        в пространстве камеры (int16, любой длины), фон и рассеянный свет 0…255.
 *   A9 CMD_3D_CLEAR(argb)                 начать кадр: список треугольников пуст, фон — цвет.
 *   AA CMD_3D_MESH(vaddr, faddr, nv | nf << 16, flags)   сетка из RAM_G в кадр:
 *        вершина — int16 x, y, z, 0 (8 байтов); грань — uint16 a, b, c, цвет RGB565 (8 байтов);
 *        лицевая сторона — обход против часовой, если смотреть на неё снаружи.
 *        flags: 1 — отбросить нелицевые грани, 2 — свет по граням, 4 — гладкий свет (Гуро:
 *        нормали вершин из граней вокруг; 2 тогда не нужен); без 2 и 4 — цвет граней как есть;
 *        8 — сетка не меняется: BL616 читает её из RAM_G один раз и держит копию (FTC3D_CACHE_WORDS
 *        слов на все такие сетки) до сброса сопроцессора; без 8 сетка читается заново, копия
 *        выбрасывается. До FTC3D_MAX_VERTS вершин, FTC3D_MAX_FACES граней.
 *   AB CMD_3D_RENDER                      нарисовать кадр в цель. Команда кончается, когда
 *        цель записана: REG_CMD_READ уходит в ПЛИС после всех слов цели.
 *   AC CMD_3D_INFO(out version, out stats)   0x3D000000 | версия << 16 | FTC3D_MAX_TRIS;
 *        прошлый кадр: треугольников | мс << 16 (старшие 16 — 0xFFFF, если больше).
 * Ошибка параметров — FTC_FAULT_3D (REG_CMD_READ = 0xFFF, как любая ошибка сопроцессора).
 * У настоящего FT812 этих команд нет (ошибка): так программа и узнаёт, есть ли 3D.
 *
 * Растеризация — по центрам точек, правило «верх-лево» (общий край двух треугольников
 * закрашивается ровно один раз); глубина — znear/z по плоскости треугольника (линейна на
 * экране), z-буфер 24 бита, ближе — больше; свет Гуро — линейно по экрану. Треугольники
 * полностью текстурированного кадра сортируются от ближних к дальним; смешанный кадр —
 * в исходном порядке. В каждой точке побеждает ближний, при равной глубине — первый
 * в исходном порядке подачи.
 *
 * SSAA 2×2: те же правила, но вместо центра точки — 4 отсчёта (AA_X, AA_Y; повёрнутая сетка: у
 * почти горизонтальных и почти вертикальных краёв — 4 ступени, а не 2), у каждого свой z и цвет
 * RGB565. Среднее отсчётов — ровно центр точки, поэтому внутри граней тон тот же. Память та же:
 * полоса вчетверо ниже, z отсчётов — в zb, цвета — в полосе pix[cur], свёртка пишет итог туда же
 * (точка i читает отсчёты 4i…4i+3 раньше, чем запись доходит до них).
 */
#include <math.h>
#include <float.h>
#include <string.h>

#include "ft_copro.h"

/* Горячий код 3D — в ITCM, не из XIP flash (прошивка 36: растеризатор; 37: подготовка кадра, TEXMESH,
   разбор команд): на плате промахи кэша команд модель rvsim не видит, замер только там. */
#if defined(__riscv) && defined(FTC3D_TCM)
#define FTC3D_HOT __attribute__((section(".tcm_code.ft3d")))
#define FTC3D_RODATA __attribute__((section(".tcm_const.ft3d")))
#else
#define FTC3D_HOT
#define FTC3D_RODATA
#endif

/* Константа float в горячем коде (прошивка 37). Обычную GCC кладёт в .rodata, а она — во flash:
   полоса (z 32 КБ и точки 16 КБ) больше кэша данных (16 КБ), строку с константами вытесняет, и
   чтение идёт по QSPI. Здесь разряды числа — сразу в команде: lui и fmv.w.x, без обращения к памяти. */
#if defined(__riscv)
#define FTC3D_K(v) __extension__({ \
        const union { float f; uint32_t u; } k_ = {.f = (v)}; \
        float r_; \
        __asm__("fmv.w.x %0,%1" : "=f"(r_) : "r"(k_.u)); \
        r_; })
#else
#define FTC3D_K(v) (v)
#endif

#define CMD_3D_TARGET    0xFFFFFFA0u
#define CMD_3D_PROJECT   0xFFFFFFA1u
#define CMD_3D_IDENTITY  0xFFFFFFA2u
#define CMD_3D_TRANSLATE 0xFFFFFFA3u
#define CMD_3D_ROTATE    0xFFFFFFA4u
#define CMD_3D_SCALE     0xFFFFFFA5u
#define CMD_3D_PUSH      0xFFFFFFA6u
#define CMD_3D_POP       0xFFFFFFA7u
#define CMD_3D_LIGHT     0xFFFFFFA8u
#define CMD_3D_CLEAR     0xFFFFFFA9u
#define CMD_3D_MESH      0xFFFFFFAAu
#define CMD_3D_RENDER    0xFFFFFFABu
#define CMD_3D_INFO      0xFFFFFFACu
#define CMD_3D_TEXTURE   0xFFFFFFADu
#define CMD_3D_TEXMESH   0xFFFFFFAEu
#define CMD_3D_MATERIAL  0xFFFFFFAFu

#define MESH_CULL   1u
#define MESH_LIGHT  2u
#define MESH_SMOOTH 4u
#define MESH_STATIC 8u           /* сетка не меняется: из RAM_G — один раз, дальше из кэша */

#define GUARD 8192.0f           /* отсечение по сторонам: ±GUARD точек от центра цели */

/* SSAA 2×2: отсчёты в точке, 1/16 точки (повёрнутая сетка RGSS; среднее — центр 8, 8) */
static const int32_t AA_X[4] FTC3D_RODATA = {6, 14, 2, 10}, AA_Y[4] FTC3D_RODATA = {2, 6, 10, 14};
#define AA_MIN 2
#define AA_MAX 14

#ifdef FTC3D_PROBE              /* проверка на ПК: каждая закрашиваемая точка, высота полосы */
void ftc3d_probe(int x, int y);
extern int ftc3d_strip_lines;
int ftc3d_disable_order;
int ftc3d_exact;                /* 1 — без быстрого пути raster_tex_fast: эталон побайтно */
int ftc3d_variant = -1;         /* ≥ 0 — вариант работы с памятью вместо обычного (render_variant) */
int ftc3d_ssaa_per_sample;      /* 1 — SSAA быстрого пути прежний (прошивки 36–41): цвет у каждого отсчёта */
int ftc3d_strip_bufs;           /* 2 — полосы как до прошивки 43 (без очереди посылок) */
int ftc3d_strip_notail;         /* 1 — без мелких полос внизу (хвоста) */
int ftc3d_strip_nobg;           /* 1 — без отдельной посылки строк фона */
#endif
#ifdef FTC3D_STATS              /* счёт работы быстрого пути (проверки на ПК) */
uint64_t ftc3d_fast_rows, ftc3d_fast_segments, ftc3d_fast_tested, ftc3d_fast_shaded, ftc3d_fast_calls, ftc3d_fast_spans;
#endif
#ifdef FTC3D_PROBE
uint64_t ftc3d_hidden_spans, ftc3d_hidden_samples;
uint64_t ftc3d_vertex_transforms, ftc3d_vertex_projections;
#ifdef FTC3D_DIFFERENTIAL
int ftc3d_reference;
int ftc3d_exec_reference(ftc_t *c);
#endif
#endif

int ftc3d_params(uint32_t code)
{
    switch (code) {
    case CMD_3D_IDENTITY: case CMD_3D_PUSH: case CMD_3D_POP: case CMD_3D_RENDER:
        return 0;
    case CMD_3D_CLEAR:
        return 1;
    case CMD_3D_PROJECT: case CMD_3D_LIGHT: case CMD_3D_INFO:
        return 2;
    case CMD_3D_TARGET: case CMD_3D_TRANSLATE: case CMD_3D_ROTATE: case CMD_3D_SCALE:
        return 3;
    case CMD_3D_MESH: case CMD_3D_TEXTURE: case CMD_3D_TEXMESH:
        return 4;
    case CMD_3D_MATERIAL:
        return 5;
    default:
        return -1;
    }
}

static float fx(uint32_t v)
{
    return (float)(int32_t)v * (1.0f / 65536.0f);
}

static void identity(float *m)
{
    memset(m, 0, 12 * sizeof *m);
    m[0] = m[5] = m[10] = 1.0f;
}

static void set_light(ftc3d_t *g, float x, float y, float z)
{
    float l = sqrtf(x * x + y * y + z * z);
    if (l < 1e-6f) {
        x = 0.0f;
        y = 0.0f;
        z = -1.0f;
        l = 1.0f;
    }
    g->lx = x / l;
    g->ly = y / l;
    g->lz = z / l;
}

void ftc3d_scratch_lost(ftc3d_t *g)
{
    g->ntris = g->dropped = 0;
    g->rows_lo = INT32_MAX;
    g->rows_hi = -1;
    g->ncached = g->cache_used = 0;
    g->tex_valid = 0;
    g->zgen = FTC3D_ZGEN_MAX;       /* z-буфер затёрт чужой задачей: следующая полоса его очистит */
}

void ftc3d_reset(ftc3d_t *g)
{
    for (int i=0;i<256;i++) g->unorm[i]=(float)i/255.0f;
    identity(g->m);
    g->sp = 0;
    g->addr = g->fmt = g->w = g->h = g->aa = 0;
    g->focal = 256.0f;
    g->znear = 1.0f;
    set_light(g, -1.0f, 1.0f, -2.0f);       /* слева сверху от зрителя */
    g->ambient = 64;
    g->diffuse = 191;
    g->clear = 0;
    g->fog_near = g->fog_far = g->color_steps = 0;
    g->material = 128u << 8;
    g->fog_color = 0;
    g->ntris = g->dropped = 0;
    g->rows_lo = INT32_MAX;
    g->rows_hi = -1;
    g->last_tris = g->last_ms = 0;
    g->ncached = g->cache_used = 0;
    g->tex_valid = 0;
    g->fast_lut_steps = -1.0f;
    g->zgen = FTC3D_ZGEN_MAX;       /* содержимое z-буфера неизвестно: следующая полоса его очистит */
    g->zbase = 0;
}

/* m = m × n (обе — аффинные 3×4) */
static void mat_mul(float *m, const float *n)
{
    float r[12];
    for (int i = 0; i < 3; i++) {
        const float *a = m + 4 * i;
        for (int j = 0; j < 4; j++)
            r[4 * i + j] = a[0] * n[j] + a[1] * n[4 + j] + a[2] * n[8 + j];
        r[4 * i + 3] += a[3];
    }
    memcpy(m, r, sizeof r);
}

static void rotate(float *m, uint32_t ax, uint32_t ay, uint32_t az)
{
    const float k = 6.28318530718f / 65536.0f;
    float n[12];
    float s = sinf(k * (float)(az & 0xFFFFu)), c = cosf(k * (float)(az & 0xFFFFu));
    identity(n);
    n[0] = c; n[1] = -s; n[4] = s; n[5] = c;
    mat_mul(m, n);
    s = sinf(k * (float)(ay & 0xFFFFu));
    c = cosf(k * (float)(ay & 0xFFFFu));
    identity(n);
    n[0] = c; n[2] = s; n[8] = -s; n[10] = c;
    mat_mul(m, n);
    s = sinf(k * (float)(ax & 0xFFFFu));
    c = cosf(k * (float)(ax & 0xFFFFu));
    identity(n);
    n[5] = c; n[6] = -s; n[9] = s; n[10] = c;
    mat_mul(m, n);
}

static uint32_t fmt_bytes(uint32_t fmt)
{
    return (fmt == 0 || fmt == 7) ? 2u : 1u;    /* ARGB1555, RGB565 — по два */
}

static int fmt_ok(uint32_t fmt)
{
    return fmt == 0 || fmt == 3 || fmt == 4 || fmt == 5 || fmt == 7;
}

/* --- треугольники кадра ----------------------------------------------------------------------- */
typedef struct cv {
    float x, y, z, s;           /* камера и освещённость */
    float attr[5];             /* u, v in texels; linear RGB multipliers */
    int textured;
    uint32_t origin;           /* TEXMESH vertex index + 1; zero after clipping */
} cv_t;

static float plane_d(const ftc3d_t *g, int k, const cv_t *v)
{
    switch (k) {
    case 0: return v->z - g->znear;
    case 1: return FTC3D_K(GUARD) * v->z - g->focal * v->x;
    case 2: return FTC3D_K(GUARD) * v->z + g->focal * v->x;
    case 3: return FTC3D_K(GUARD) * v->z - g->focal * v->y;
    default: return FTC3D_K(GUARD) * v->z + g->focal * v->y;
    }
}

static int32_t to_fix(float v)
{
    float f=v*FTC3D_K(16.0f)+FTC3D_K(0.5f);
    int32_t n=(int32_t)f;
    return n-((float)n>f);     /* exact floor; guarded screen coordinates fit int32 */
}

static FTC3D_HOT void add_tri(ftc3d_t *g, const cv_t *a, const cv_t *b, const cv_t *c, uint16_t color)
{
    const cv_t *p[3] = {a, b, c};
    float cx = FTC3D_K(0.5f) * (float)g->w, cy = FTC3D_K(0.5f) * (float)g->h;
    int32_t X[3], Y[3];
    float iz[3];
    uint8_t sh[3];
    for (int i = 0; i < 3; i++) {
        uint32_t origin=p[i]->origin;
        ftc3d_vtx_t *cached=origin?&g->v[origin-1]:NULL;
        if(cached && (g->vsh[origin-1]&2)) {
            X[i]=(int32_t)cached->nx;Y[i]=(int32_t)cached->ny;iz[i]=cached->nz;
        } else {
            float inv = FTC3D_K(1.0f) / p[i]->z;
            X[i] = to_fix(cx + g->focal * p[i]->x * inv);
            Y[i] = to_fix(cy - g->focal * p[i]->y * inv);
            iz[i] = g->znear * inv;
            if (iz[i] > 1.0f) iz[i] = 1.0f;
            if(cached) {
                /* Legacy normals are scratch during TEXMESH. Guarded screen
                   coordinates fit exactly in float, so caching is lossless. */
                cached->nx=(float)X[i];cached->ny=(float)Y[i];cached->nz=iz[i];
                g->vsh[origin-1]|=2;
            }
#ifdef FTC3D_PROBE
            ftc3d_vertex_projections++;
#endif
        }
        float s = p[i]->s;
        sh[i] = (uint8_t)(s <= FTC3D_K(0.0f) ? 0 : s >= FTC3D_K(255.0f) ? 255 : (int)(s + FTC3D_K(0.5f)));
    }
    int64_t area = (int64_t)(X[1] - X[0]) * (Y[2] - Y[0]) - (int64_t)(X[2] - X[0]) * (Y[1] - Y[0]);
    if (area == 0)
        return;
    if (area < 0) {                          /* обход — по часовой на экране (y вниз) */
        int32_t t = X[1]; X[1] = X[2]; X[2] = t;
        t = Y[1]; Y[1] = Y[2]; Y[2] = t;
        float f = iz[1]; iz[1] = iz[2]; iz[2] = f;
        uint8_t u = sh[1]; sh[1] = sh[2]; sh[2] = u;
        const cv_t *pv = p[1]; p[1] = p[2]; p[2] = pv;
    }
    int32_t x0 = X[0], x1 = X[0], y0 = Y[0], y1 = Y[0];
    for (int i = 1; i < 3; i++) {
        if (X[i] < x0) x0 = X[i];
        if (X[i] > x1) x1 = X[i];
        if (Y[i] < y0) y0 = Y[i];
        if (Y[i] > y1) y1 = Y[i];
    }
    /* строки и столбцы, чьи центры (16·n + 8) внутри рамки; у SSAA — отсчёты 16·n + 2…14 */
    const int32_t olo = g->aa ? AA_MIN : 8, ohi = g->aa ? AA_MAX : 8;
    int32_t r0 = (y0 - ohi + 15) >> 4, r1 = (y1 - olo) >> 4;
    if (r0 < 0) r0 = 0;
    if (r1 > (int32_t)g->h - 1) r1 = (int32_t)g->h - 1;
    if (r0 > r1 || x1 < olo || x0 > 16 * (int32_t)g->w - (16 - ohi))
        return;
    if (g->ntris >= FTC3D_MAX_TRIS) {
        g->dropped++;
        return;
    }
    ftc3d_tri_t *t = &g->tris[g->ntris++];
    if (r0 < g->rows_lo)
        g->rows_lo = r0;
    if (r1 > g->rows_hi)
        g->rows_hi = r1;
    for (int i = 0; i < 3; i++) {
        t->x[i] = X[i];
        t->y[i] = Y[i];
        t->iz[i] = iz[i];
        t->sh[i] = sh[i];
    }
    t->pad = (uint8_t)a->textured;
    if (a->textured)
        for (int k = 0; k < 5; k++)
            for (int i = 0; i < 3; i++)
                t->attr[k][i] = p[i]->attr[k] * iz[i];
    t->color = color;
    t->y0 = (int16_t)r0;
    t->y1 = (int16_t)r1;
}

/* Треугольник камеры → отсечение (ближняя плоскость и края охранной зоны) → в кадр. */
static FTC3D_HOT void clip_tri(ftc3d_t *g, const cv_t *a, const cv_t *b, const cv_t *c, uint16_t color)
{
    int out = 0;
    const cv_t *p3[3] = {a, b, c};
    for (int k = 0; k < 5; k++) {
        int behind = 0;
        for (int i = 0; i < 3; i++)
            behind += plane_d(g, k, p3[i]) < 0.0f;
        if (behind == 3)
            return;                                  /* все три за одной плоскостью: ничего не останется */
        if (behind)
            out |= 1 << k;
    }
    if (!out) {
        add_tri(g, a, b, c, color);
        return;
    }
    cv_t buf[2][9];
    int n = 3, cur = 0;
    buf[0][0] = *a;
    buf[0][1] = *b;
    buf[0][2] = *c;
    for (int k = 0; k < 5 && n; k++) {
        if (!(out & (1 << k)))
            continue;
        const cv_t *in = buf[cur];
        cv_t *o = buf[cur ^ 1];
        int m = 0;
        for (int i = 0; i < n; i++) {
            const cv_t *p = &in[i], *q = &in[(i + 1) % n];
            float dp = plane_d(g, k, p), dq = plane_d(g, k, q);
            if (dp >= 0.0f)
                o[m++] = *p;
            if ((dp >= 0.0f) != (dq >= 0.0f)) {
                float t = dp / (dp - dq);
                o[m].x = p->x + t * (q->x - p->x);
                o[m].y = p->y + t * (q->y - p->y);
                o[m].z = p->z + t * (q->z - p->z);
                o[m].s = p->s + t * (q->s - p->s);
                o[m].textured = p->textured;
                o[m].origin = 0;
                for (int a = 0; a < 5; a++)
                    o[m].attr[a] = p->attr[a] + t * (q->attr[a] - p->attr[a]);
                if (k == 0)
                    o[m].z = g->znear;           /* точно на плоскости: znear/z = 1 */
                m++;
            }
        }
        n = m;
        cur ^= 1;
    }
    for (int i = 1; i + 1 < n; i++)
        add_tri(g, &buf[cur][0], &buf[cur][i], &buf[cur][i + 1], color);
}

static float shade(const ftc3d_t *g, float nx, float ny, float nz)
{
    float l = sqrtf(nx * nx + ny * ny + nz * nz);
    float d = l > 0.0f ? (nx * g->lx + ny * g->ly + nz * g->lz) / l : 0.0f;
    float s = (float)g->ambient + (d > 0.0f ? d * (float)g->diffuse : 0.0f);
    return s > 255.0f ? 255.0f : s;
}

/* Слова RAM_G [addr, addr + 4·words): из кэша (флаг MESH_STATIC), иначе чтением в tmp. Под
   нагрузкой растеризатора Tang (SDRAM занята кадром FT) чтение сетки на каждом кадре стоило
   десятки миллисекунд. Без флага кусок читается заново, а его копия в кэше выбрасывается. */
static FTC3D_HOT const uint32_t *mesh_words(ftc_t *c, uint32_t addr, uint32_t words, uint32_t *tmp, int keep)
{
    ftc3d_t *g = &c->g3d;
    for (uint32_t i = 0; i < g->ncached; i++)
        if (g->cached[i].addr == addr && g->cached[i].words == words) {
            if (keep)
                return &g->cache[g->cached[i].at];
            g->cached[i].addr = 0xFFFFFFFFu;      /* сетка могла смениться */
        }
    if (keep && g->ncached < FTC3D_CACHE_ITEMS && g->cache_used + words <= FTC3D_CACHE_WORDS) {
        ftc3d_cached_t *e = &g->cached[g->ncached++];
        e->addr = addr;
        e->words = words;
        e->at = g->cache_used;
        g->cache_used += words;
        c->bus.rd(c->bus.ctx, addr, &g->cache[e->at], words);
        return &g->cache[e->at];
    }
    c->bus.rd(c->bus.ctx, addr, tmp, words);
    return tmp;
}

static int mesh(ftc_t *c)
{
    ftc3d_t *g = &c->g3d;
    uint32_t vaddr = c->p[0], faddr = c->p[1], nv = c->p[2] & 0xFFFFu, nf = c->p[2] >> 16, flags = c->p[3];
    if (nv > FTC3D_MAX_VERTS || nf > FTC3D_MAX_FACES || (vaddr & 3u) || (faddr & 3u))
        return 0;
    if (!nv || !nf || !g->w)
        return 1;
    /* вершины: слова RAM_G — в полосу цвета (её место свободно до CMD_3D_RENDER) */
    const int keep = (flags & MESH_STATIC) != 0;
    const uint32_t *raw = mesh_words(c, vaddr & 0x3FFFFCu, 2 * nv, (uint32_t *)g->pix[0], keep);
    const float *m = g->m;
    for (uint32_t i = 0; i < nv; i++) {
        float x = (float)(int16_t)raw[2 * i], y = (float)(int16_t)(raw[2 * i] >> 16);
        float z = (float)(int16_t)raw[2 * i + 1];
        ftc3d_vtx_t *v = &g->v[i];
        v->x = m[0] * x + m[1] * y + m[2] * z + m[3];
        v->y = m[4] * x + m[5] * y + m[6] * z + m[7];
        v->z = m[8] * x + m[9] * y + m[10] * z + m[11];
        v->nx = v->ny = v->nz = 0.0f;
    }
    const uint32_t *fw = mesh_words(c, faddr & 0x3FFFFCu, 2 * nf, g->faces, keep);
    int smooth = (flags & MESH_SMOOTH) != 0;            /* гладкий свет — тоже свет */
    if (smooth) {
        for (uint32_t f = 0; f < nf; f++) {
            uint32_t ia = fw[2 * f] & 0xFFFFu, ib = fw[2 * f] >> 16, ic = fw[2 * f + 1] & 0xFFFFu;
            if (ia >= nv || ib >= nv || ic >= nv)
                continue;
            ftc3d_vtx_t *a = &g->v[ia], *b = &g->v[ib], *cc = &g->v[ic];
            float ux = cc->x - a->x, uy = cc->y - a->y, uz = cc->z - a->z;
            float wx = b->x - a->x, wy = b->y - a->y, wz = b->z - a->z;
            float nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
            a->nx += nx; a->ny += ny; a->nz += nz;
            b->nx += nx; b->ny += ny; b->nz += nz;
            cc->nx += nx; cc->ny += ny; cc->nz += nz;
        }
        for (uint32_t i = 0; i < nv; i++)
            g->vsh[i] = (uint8_t)(shade(g, g->v[i].nx, g->v[i].ny, g->v[i].nz) + 0.5f);
    }
    const int face_normal = (flags & MESH_CULL) || (!smooth && (flags & MESH_LIGHT));
    for (uint32_t f = 0; f < nf; f++) {
        uint32_t ia = fw[2 * f] & 0xFFFFu, ib = fw[2 * f] >> 16, ic = fw[2 * f + 1] & 0xFFFFu;
        uint16_t color = (uint16_t)(fw[2 * f + 1] >> 16);
        if (ia >= nv || ib >= nv || ic >= nv)
            continue;
        const ftc3d_vtx_t *a = &g->v[ia], *b = &g->v[ib], *cc = &g->v[ic];
        /* нормаль наружу: (c − a) × (b − a) — система левая (z от зрителя) */
        float ux = cc->x - a->x, uy = cc->y - a->y, uz = cc->z - a->z;
        float wx = b->x - a->x, wy = b->y - a->y, wz = b->z - a->z;
        float nx = 0, ny = 0, nz = 0;
        int front = 1;
        if (face_normal) {                              /* у гладкой сетки без отбрасывания не нужна */
            nx = uy * wz - uz * wy; ny = uz * wx - ux * wz; nz = ux * wy - uy * wx;
            front = nx * a->x + ny * a->y + nz * a->z < 0.0f;
        }
        if ((flags & MESH_CULL) && !front)
            continue;
        cv_t p[3] = {{a->x, a->y, a->z, 255.0f, {0}, 0, 0}, {b->x, b->y, b->z, 255.0f, {0}, 0, 0}, {cc->x, cc->y, cc->z, 255.0f, {0}, 0, 0}};
        if (smooth) {
            p[0].s = g->vsh[ia];
            p[1].s = g->vsh[ib];
            p[2].s = g->vsh[ic];
        } else if (flags & MESH_LIGHT) {
            float s = front ? shade(g, nx, ny, nz) : shade(g, -nx, -ny, -nz);
            p[0].s = p[1].s = p[2].s = s;
        }
        clip_tri(g, &p[0], &p[1], &p[2], color);
    }
    return 1;
}

/* All new sources must lie wholly inside RAM_G, never in registers or the ring. */
static int ram_range(uint32_t addr, uint32_t bytes)
{
    return !(addr & 3u) && addr < 0x300000u && bytes <= 0x300000u - addr;
}

static int texture(ftc_t *c)
{
    ftc3d_t *g = &c->g3d;
    uint32_t w = c->p[1] & 65535u, h = c->p[1] >> 16, fmt = c->p[2];
    uint32_t bytes = w * h * ((fmt == 1 || fmt == 2) ? 2u : 1u);
    if (g->ntris || !w || !h || w > 4095 || h > 4095 || fmt > 3 ||
        bytes > sizeof g->texture || !ram_range(c->p[0], (bytes + 3u) & ~3u)) return 0;
    if ((fmt == 0 || fmt == 3) && !ram_range(c->p[3], fmt == 3 ? 2048 : 1024)) return 0;
    c->bus.rd(c->bus.ctx, c->p[0], (uint32_t *)g->texture, (bytes + 3u) / 4u);
    if (fmt == 0 || fmt == 3)
        c->bus.rd(c->bus.ctx, c->p[3], g->palette, fmt == 3 ? 512 : 256);
    g->tex_w = w; g->tex_h = h; g->tex_format = fmt; g->tex_valid = 1;
    return 1;
}

/* Сетка без флага 8 на месте закэшированной: копия в кэше могла устареть — выбросить её (как это
   делает mesh_words без keep). */
static void mesh_forget(ftc3d_t *g, uint32_t addr, uint32_t words)
{
    for (uint32_t i = 0; i < g->ncached; i++)
        if (g->cached[i].addr == addr && g->cached[i].words == words)
            g->cached[i].addr = 0xFFFFFFFFu;
}

/* Q8.8 XYZ, unsigned Q12.4 UV, unsigned Q4.12 RGB: 16 bytes per vertex.
   Faces are three uint16 indices and a reserved zero uint16.
   flags: 1 — отбросить нелицевые грани; 8 (прошивка 42, 3D API 4) — сетка не меняется: грани и
   все вершины BL616 читает из RAM_G один раз и держит копию в кэше неизменных сеток (тот же, что у
   CMD_3D_MESH, FTC3D_CACHE_WORDS слов), дальше — из неё. Чтение по шине — 3,4 мс кадра ROOMTEST
   (замер на плате 28.11.2026: комната — две сетки, 13,4 КБ). Без 8 — как прежде: грани и нужный
   кусок вершин читаются заново, а копия в кэше (если была) выбрасывается. */
static FTC3D_HOT int texmesh(ftc_t *c)
{
    ftc3d_t *g = &c->g3d;
    uint32_t nv = c->p[2] & 65535u, nf = c->p[2] >> 16, flags = c->p[3];
    if (!g->tex_valid || !g->w || nv > FTC3D_MAX_VERTS || nf > FTC3D_MAX_FACES ||
        flags & ~(MESH_CULL | MESH_STATIC) || !ram_range(c->p[0], nv * 16) || !ram_range(c->p[1], nf * 8)) return 0;
    if(!nf)return 1;
    const int keep = (flags & MESH_STATIC) != 0;
    uint32_t *const tmp = (uint32_t *)g->pix[0];
    const uint32_t *const fw = mesh_words(c, c->p[1], nf * 2, g->faces, keep);   /* грани */
    uint32_t first=nv,last=0;
    for(uint32_t f=0;f<nf;f++) {
        uint32_t indices[3]={fw[f*2]&65535u,fw[f*2]>>16,fw[f*2+1]&65535u};
        if(fw[f*2+1]>>16)return 0;
        for(int i=0;i<3;i++) {
            if(indices[i]>=nv)return 0;
            if(indices[i]<first)first=indices[i];
            if(indices[i]>last)last=indices[i];
        }
    }
    /* Без 8 — fetch only the referenced interval, preserving the dynamic-source rules (the entire
       declared source range was still validated above). С 8 — все вершины, один раз, в кэш. */
    const uint32_t *raw;
    if (keep) {
        raw = mesh_words(c, c->p[0], nv * 4, tmp, 1);
    } else {
        mesh_forget(g, c->p[0], nv * 4);
        c->bus.rd(c->bus.ctx,c->p[0]+first*16,tmp+first*4,(last-first+1)*4);
        raw = tmp;
    }
    memset(g->vsh+first,0,last-first+1);
    for (uint32_t f = 0; f < nf; f++) {
        uint32_t ids[3] = {fw[f*2] & 65535u, fw[f*2] >> 16, fw[f*2+1] & 65535u};
        if (fw[f*2+1] >> 16) return 0;
        cv_t v[3];
        for (int i = 0; i < 3; i++) {
            if (ids[i] >= nv) return 0;
            const uint32_t *r = raw + ids[i] * 4;
            ftc3d_vtx_t *cached=&g->v[ids[i]];
            if(!g->vsh[ids[i]]) {
                const float k256=FTC3D_K(1.0f/256.0f);
                float x=(int16_t)r[0]*k256,y=(int16_t)(r[0]>>16)*k256,z=(int16_t)r[1]*k256;
                const float *m=g->m;
                cached->x=m[0]*x+m[1]*y+m[2]*z+m[3];
                cached->y=m[4]*x+m[5]*y+m[6]*z+m[7];
                cached->z=m[8]*x+m[9]*y+m[10]*z+m[11];
                g->vsh[ids[i]]=1;
#ifdef FTC3D_PROBE
                ftc3d_vertex_transforms++;
#endif
            }
            v[i].x=cached->x;v[i].y=cached->y;v[i].z=cached->z;
            v[i].s=FTC3D_K(255.0f);v[i].textured=1;v[i].origin=ids[i]+1;
        }
        if (flags & 1) {
            float ax=v[2].x-v[0].x, ay=v[2].y-v[0].y, az=v[2].z-v[0].z;
            float bx=v[1].x-v[0].x, by=v[1].y-v[0].y, bz=v[1].z-v[0].z;
            if ((ay*bz-az*by)*v[0].x+(az*bx-ax*bz)*v[0].y+(ax*by-ay*bx)*v[0].z >= 0) continue;
        }
        /* атрибуты — только у лицевых граней (прошивка 36) */
        for (int i = 0; i < 3; i++) {
            const uint32_t *r = raw + ids[i] * 4;
            const float k16=FTC3D_K(1.0f/16.0f), k4096=FTC3D_K(1.0f/4096.0f);
            v[i].attr[0] = (r[1] >> 16) * k16;
            v[i].attr[1] = (r[2] & 65535u) * k16;
            v[i].attr[2] = (r[2] >> 16) * k4096;
            v[i].attr[3] = (r[3] & 65535u) * k4096;
            v[i].attr[4] = (r[3] >> 16) * k4096;
        }
        clip_tri(g, &v[0], &v[1], &v[2], 0xffff);
    }
    return 1;
}

/* --- растеризация ------------------------------------------------------------------------------ */
static const uint8_t bayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};

/* v 0…255 в L + 1 уровней с порогом d 0…15 */
static uint32_t q(uint32_t v, uint32_t L, uint32_t d)
{
    return (v * L * 16u + d * 255u) / 4080u;
}

static uint32_t pack(uint32_t fmt, uint32_t r, uint32_t gg, uint32_t b, uint32_t d)
{
    switch (fmt) {
    case 7: return ((r >> 3) << 11) | ((gg >> 2) << 5) | (b >> 3);
    case 0: return 0x8000u | ((r >> 3) << 10) | ((gg >> 3) << 5) | (b >> 3);
    case 4: return (q(r, 7, d) << 5) | (q(gg, 7, d) << 2) | q(b, 3, d);
    case 5: return 0xC0u | (q(r, 3, d) << 4) | (q(gg, 3, d) << 2) | q(b, 3, d);
    default: return (77u * r + 150u * gg + 29u * b + 128u) >> 8;    /* L8 */
    }
}

static uint32_t pack_clear(uint32_t fmt, uint32_t argb)
{
    uint32_t a = argb >> 24, r = (argb >> 16) & 0xFF, gg = (argb >> 8) & 0xFF, b = argb & 0xFF;
    switch (fmt) {
    case 0: return ((a >= 128) ? 0x8000u : 0u) | ((r >> 3) << 10) | ((gg >> 3) << 5) | (b >> 3);
    case 4: return (((r * 7 + 127) / 255) << 5) | (((gg * 7 + 127) / 255) << 2) | ((b * 3 + 127) / 255);
    case 5: return ((a >> 6) << 6) | (((r * 3 + 127) / 255) << 4) | (((gg * 3 + 127) / 255) << 2) |
                   ((b * 3 + 127) / 255);
    default: return pack(fmt, r, gg, b, 8);
    }
}

/* float → целое в [lo, hi]; NaN — lo */
static int32_t clampi(float v, int32_t lo, int32_t hi)
{
    if (!(v > (float)lo))
        return lo;
    if (v >= (float)hi)
        return hi;
    return (int32_t)v;
}

static int64_t ceil_div(int64_t a, int64_t b)        /* b > 0 */
{
    return a >= 0 ? (a + b - 1) / b : -((-a) / b);
}

static int64_t floor_div(int64_t a, int64_t b)       /* b > 0 */
{
    /* в 32 битах — аппаратное деление RV32, частное то же */
    if (a > -0x40000000LL && a < 0x40000000LL && b < 0x40000000LL) {
        const int32_t a32 = (int32_t)a, b32 = (int32_t)b;
        return a32 >= 0 ? a32 / b32 : -((-a32 + b32 - 1) / b32);
    }
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

/* Треугольник t в строки [ys, ys + rows) полосы. */
/* Вершины и строка настолько близко к началу цели, что рёбра помещаются в int32 (как в
   tex_edges32_direct): деления аппаратные, а не __divdi3 на каждую строку (прошивка 36). */
static inline int tri_small(const ftc3d_tri_t *t)
{
    for (int i = 0; i < 3; i++)
        if (t->x[i] <= -0x2000 || t->x[i] >= 0x2000 || t->y[i] <= -0x2000 || t->y[i] >= 0x2000)
            return 0;
    return 1;
}

static void raster(ftc3d_t *g, const ftc3d_tri_t *t, int ys, int rows, uint8_t *pix, const ftc_bus_t *bus)
{
    const int w = (int)g->w;
    const uint32_t fmt = g->fmt, bytes = fmt_bytes(fmt);
    int64_t sx[3], sy[3], c0[3];
    for (int e = 0; e < 3; e++) {
        int a = e, b = (e + 1) % 3;
        int64_t dx = (int64_t)t->x[b] - t->x[a], dy = (int64_t)t->y[b] - t->y[a];
        sx[e] = -16 * dy;
        sy[e] = 16 * dx;
        c0[e] = dx * (8 - (int64_t)t->y[a]) - dy * (8 - (int64_t)t->x[a]);
        if (!(dy < 0 || (dy == 0 && dx > 0)))
            c0[e] -= 1;                          /* не верхний и не левый край: строго внутри */
    }
    /* плоскости глубины и света: значение у центра точки (x, y) = a0 + gx·(16x+8−X0) + gy·(16y+8−Y0).
       Площадь — точная целая (у иглы во float она могла бы стать 0) */
    float X10 = (float)(t->x[1] - t->x[0]), X20 = (float)(t->x[2] - t->x[0]);
    float Y10 = (float)(t->y[1] - t->y[0]), Y20 = (float)(t->y[2] - t->y[0]);
    int64_t area = (int64_t)(t->x[1] - t->x[0]) * (t->y[2] - t->y[0]) -
                   (int64_t)(t->x[2] - t->x[0]) * (t->y[1] - t->y[0]);
    /* > 0: обход выровнен в add_tri. В int32 площадь почти всегда помещается, и перевод тогда
       аппаратный: (float)int64 у RV32 идёт через программный double, тысячи тактов (прошивка 36) */
    float inv = 1.0f / (area <= 0x7fffffffLL ? (float)(int32_t)area : (float)area);
    float z1 = t->iz[1] - t->iz[0], z2 = t->iz[2] - t->iz[0];
    float zgx = (z1 * Y20 - z2 * Y10) * inv, zgy = (z2 * X10 - z1 * X20) * inv;
    int flat = t->sh[0] == t->sh[1] && t->sh[1] == t->sh[2];
    float s1 = (float)t->sh[1] - t->sh[0], s2 = (float)t->sh[2] - t->sh[0];
    float sgx = (s1 * Y20 - s2 * Y10) * inv, sgy = (s2 * X10 - s1 * X20) * inv;
    uint32_t c = t->color;
    uint32_t r8 = ((c >> 11) << 3) | (c >> 13), g8 = (((c >> 5) & 63) << 2) | ((c >> 9) & 3),
             b8 = ((c & 31) << 3) | ((c >> 2) & 7);
    int dither = fmt == 4 || fmt == 5;
    uint32_t solid = 0;
    if (flat) {
        uint32_t s = t->sh[0];
        r8 = (r8 * s * 257u + 32896u) >> 16;
        g8 = (g8 * s * 257u + 32896u) >> 16;
        b8 = (b8 * s * 257u + 32896u) >> 16;
        solid = pack(fmt, r8, g8, b8, 8);
    }
    int ya = t->y0 > ys ? t->y0 : ys, yb = t->y1 < ys + rows - 1 ? t->y1 : ys + rows - 1;
    const int small = tri_small(t) && ya >= 0 && yb < 0x800;
    const uint32_t pump_mask = g->fast_pump_mask;
    for (int y = ya; y <= yb; y++) {
        int32_t lo = 0, hi = w - 1;
        int empty = 0;
        if (small) {
            /* в int32 и аппаратным делением: границы — как в tex_edges32_direct */
            for (int e = 0; e < 3 && !empty; e++) {
                const int32_t ce = (int32_t)c0[e] + (int32_t)sy[e] * y, sx32 = (int32_t)sx[e];
                if (sx32 > 0) {
                    const int32_t n_ = -ce, v = n_ >= 0 ? (n_ + sx32 - 1) / sx32 : -((-n_) / sx32);    /* ceil_div */
                    if (v > lo) lo = v;
                } else if (sx32 < 0) {
                    const int32_t d_ = -sx32, v = ce >= 0 ? ce / d_ : -((-ce + d_ - 1) / d_);           /* floor_div */
                    if (v < hi) hi = v;
                } else if (ce < 0) {
                    empty = 1;
                }
            }
        } else
        for (int e = 0; e < 3 && !empty; e++) {
            int64_t ce = c0[e] + sy[e] * y;
            if (sx[e] > 0) {
                int64_t v = ceil_div(-ce, sx[e]);
                if (v > lo) lo = v > w ? w : (int32_t)v;
            } else if (sx[e] < 0) {
                int64_t v = floor_div(ce, -sx[e]);
                if (v < hi) hi = v < -1 ? -1 : (int32_t)v;
            } else if (ce < 0) {
                empty = 1;
            }
        }
        if (empty || lo > hi)
            continue;
        /* глубина и свет — по концам отрезка, зажатым в свои пределы: у иглы градиенты огромны,
           а шаг по отрезку из концов не выводит ни за пределы, ни за int32 */
        float pl = (float)(16 * lo + 8 - t->x[0]), ph = (float)(16 * hi + 8 - t->x[0]);
        float py = (float)(16 * y + 8 - t->y[0]);
        int32_t span = (int32_t)(hi - lo);
        float zr = t->iz[0] + zgy * py;
        int32_t z = clampi((zr + zgx * pl) * 16777216.0f, 1, 1 << 24);
        int32_t ze = clampi((zr + zgx * ph) * 16777216.0f, 1, 1 << 24);
        int32_t dz = span ? (ze - z) / span : 0;         /* оба в [1, 2^24]: разность в int32 */
        int32_t s = 0, ds = 0;
        if (!flat) {
            float sr = (float)t->sh[0] + sgy * py;
            s = clampi((sr + sgx * pl) * 256.0f, 0, 255 * 256);
            int32_t se = clampi((sr + sgx * ph) * 256.0f, 0, 255 * 256);
            ds = span ? (se - s) / span : 0;
        }
        uint32_t *zp = g->zb + (y - ys) * w;
        if (bus->pump && !((uint32_t)y & pump_mask))
            bus->pump(bus->ctx);                 /* прошлая полоса уходит, пока считается эта */
        uint8_t *row = pix + (size_t)(y - ys) * (size_t)w * bytes;
        const uint8_t *bay = bayer + 4 * (y & 3);
        const uint32_t zbase = g->zbase;
        for (int x = (int)lo; x <= (int)hi; x++, z += dz, s += ds) {
#ifdef FTC3D_PROBE
            ftc3d_probe(x, y);
#endif
            uint32_t zq = (uint32_t)z + zbase;         /* поколение полосы | 1…2^24 */
            if (zq <= zp[x])
                continue;
            zp[x] = zq;
            uint32_t v = solid;
            if (!flat) {
                int32_t sv = s >> 8;
                uint32_t k = sv < 0 ? 0u : sv > 255 ? 255u : (uint32_t)sv;
                v = pack(fmt, (r8 * k * 257u + 32896u) >> 16, (g8 * k * 257u + 32896u) >> 16,
                         (b8 * k * 257u + 32896u) >> 16, bay[x & 3]);
            } else if (dither) {
                v = pack(fmt, r8, g8, b8, bay[x & 3]);
            }
            if (bytes == 2)
                ((uint16_t *)row)[x] = (uint16_t)v;
            else
                row[x] = (uint8_t)v;
        }
    }
}

static uint16_t rgb565(uint32_t r, uint32_t gg, uint32_t b)
{
    return (uint16_t)(((r >> 3) << 11) | ((gg >> 2) << 5) | (b >> 3));
}

/* SSAA: треугольник t в отсчёты строк [ys, ys + rows) полосы. z и цвет RGB565 — по 4 на точку,
   отсчёт s точки i — 4·i + s. Те же правила, что у raster, только вместо центра (8, 8) — отсчёт
   (AA_X[s], AA_Y[s]). */
static void raster_aa(ftc3d_t *g, const ftc3d_tri_t *t, int ys, int rows, uint16_t *col, const ftc_bus_t *bus)
{
    const int w = (int)g->w;
    float X10 = (float)(t->x[1] - t->x[0]), X20 = (float)(t->x[2] - t->x[0]);
    float Y10 = (float)(t->y[1] - t->y[0]), Y20 = (float)(t->y[2] - t->y[0]);
    int64_t area = (int64_t)(t->x[1] - t->x[0]) * (t->y[2] - t->y[0]) -
                   (int64_t)(t->x[2] - t->x[0]) * (t->y[1] - t->y[0]);
    float inv = 1.0f / (area <= 0x7fffffffLL ? (float)(int32_t)area : (float)area);
    float z1 = t->iz[1] - t->iz[0], z2 = t->iz[2] - t->iz[0];
    float zgx = (z1 * Y20 - z2 * Y10) * inv, zgy = (z2 * X10 - z1 * X20) * inv;
    int flat = t->sh[0] == t->sh[1] && t->sh[1] == t->sh[2];
    float s1 = (float)t->sh[1] - t->sh[0], s2 = (float)t->sh[2] - t->sh[0];
    float sgx = (s1 * Y20 - s2 * Y10) * inv, sgy = (s2 * X10 - s1 * X20) * inv;
    uint32_t c = t->color;
    uint32_t r8 = ((c >> 11) << 3) | (c >> 13), g8 = (((c >> 5) & 63) << 2) | ((c >> 9) & 3),
             b8 = ((c & 31) << 3) | ((c >> 2) & 7);
    uint16_t solid = 0;
    if (flat) {
        uint32_t k = t->sh[0];
        solid = rgb565((r8 * k * 257u + 32896u) >> 16, (g8 * k * 257u + 32896u) >> 16,
                       (b8 * k * 257u + 32896u) >> 16);
    }
    int32_t ymin = t->y[0], ymax = t->y[0];
    for (int i = 1; i < 3; i++) {
        if (t->y[i] < ymin) ymin = t->y[i];
        if (t->y[i] > ymax) ymax = t->y[i];
    }
    for (int s = 0; s < 4; s++) {
        const int64_t ox = AA_X[s], oy = AA_Y[s];
        int64_t sx[3], sy[3], c0[3];
        for (int e = 0; e < 3; e++) {
            int a = e, b = (e + 1) % 3;
            int64_t dx = (int64_t)t->x[b] - t->x[a], dy = (int64_t)t->y[b] - t->y[a];
            sx[e] = -16 * dy;
            sy[e] = 16 * dx;
            c0[e] = dx * (oy - (int64_t)t->y[a]) - dy * (ox - (int64_t)t->x[a]);
            if (!(dy < 0 || (dy == 0 && dx > 0)))
                c0[e] -= 1;
        }
        int ya = (int)ceil_div((int64_t)ymin - oy, 16), yb = (int)floor_div((int64_t)ymax - oy, 16);
        if (ya < ys) ya = ys;
        if (yb > ys + rows - 1) yb = ys + rows - 1;
        const int small = tri_small(t) && ya >= 0 && yb < 0x800;
        const uint32_t pump_mask = g->fast_pump_mask;
        for (int y = ya; y <= yb; y++) {
            int32_t lo = 0, hi = w - 1;
            int empty = 0;
            if (small) {
                /* в int32 и аппаратным делением: границы — как в tex_edges32_direct */
                for (int e = 0; e < 3 && !empty; e++) {
                    const int32_t ce = (int32_t)c0[e] + (int32_t)sy[e] * y, sx32 = (int32_t)sx[e];
                    if (sx32 > 0) {
                        const int32_t n_ = -ce, v = n_ >= 0 ? (n_ + sx32 - 1) / sx32 : -((-n_) / sx32);    /* ceil_div */
                        if (v > lo) lo = v;
                    } else if (sx32 < 0) {
                        const int32_t d_ = -sx32, v = ce >= 0 ? ce / d_ : -((-ce + d_ - 1) / d_);           /* floor_div */
                        if (v < hi) hi = v;
                    } else if (ce < 0) {
                        empty = 1;
                    }
                }
            } else
            for (int e = 0; e < 3 && !empty; e++) {
                int64_t ce = c0[e] + sy[e] * y;
                if (sx[e] > 0) {
                    int64_t v = ceil_div(-ce, sx[e]);
                    if (v > lo) lo = v > w ? w : (int32_t)v;
                } else if (sx[e] < 0) {
                    int64_t v = floor_div(ce, -sx[e]);
                    if (v < hi) hi = v < -1 ? -1 : (int32_t)v;
                } else if (ce < 0) {
                    empty = 1;
                }
            }
            if (empty || lo > hi)
                continue;
            /* в int32: lo, hi, y — на экране, вершины не дальше ограничителя; (float)int64 — программный double */
            const int32_t ox32 = (int32_t)ox, oy32 = (int32_t)oy;
            float pl = (float)(16 * lo + ox32 - t->x[0]), ph = (float)(16 * hi + ox32 - t->x[0]);
            float py = (float)(16 * y + oy32 - t->y[0]);
            int32_t span = (int32_t)(hi - lo);
            float zr = t->iz[0] + zgy * py;
            int32_t z = clampi((zr + zgx * pl) * 16777216.0f, 1, 1 << 24);
            int32_t ze = clampi((zr + zgx * ph) * 16777216.0f, 1, 1 << 24);
            int32_t dz = span ? (ze - z) / span : 0;
            int32_t sh = 0, ds = 0;
            if (!flat) {
                float sr = (float)t->sh[0] + sgy * py;
                sh = clampi((sr + sgx * pl) * 256.0f, 0, 255 * 256);
                int32_t se = clampi((sr + sgx * ph) * 256.0f, 0, 255 * 256);
                ds = span ? (se - sh) / span : 0;
            }
            uint32_t *zp = g->zb + (size_t)(y - ys) * (size_t)w * 4u + (size_t)s;
            uint16_t *cp = col + (size_t)(y - ys) * (size_t)w * 4u + (size_t)s;
            if (bus->pump && !((uint32_t)y & pump_mask))
                bus->pump(bus->ctx);
            for (int x = (int)lo; x <= (int)hi; x++, z += dz, sh += ds) {
                uint32_t zq = (uint32_t)z + g->zbase;   /* поколение полосы | 1…2^24 */
                if (zq <= zp[4 * x])
                    continue;
                zp[4 * x] = zq;
                uint16_t v = solid;
                if (!flat) {
                    int32_t sv = sh >> 8;
                    uint32_t k = sv < 0 ? 0u : sv > 255 ? 255u : (uint32_t)sv;
                    v = rgb565((r8 * k * 257u + 32896u) >> 16, (g8 * k * 257u + 32896u) >> 16,
                               (b8 * k * 257u + 32896u) >> 16);
                }
                cp[4 * x] = v;
            }
        }
    }
}

/* SSAA: 4 отсчёта каждой из rows·w точек полосы → точка цели, в начало той же полосы. Покрытие
   отсчёта — его z (меньше поколения полосы g->zbase — фон). У прозрачного фона (ARGB1555, ARGB2 с альфой < 3) цвет — среднее
   покрытых отсчётов, альфа — по их числу; иначе — среднее всех четырёх. */
static void resolve_aa(const ftc3d_t *g, uint8_t *pix, int ys, int rows)
{
    const uint32_t w = g->w, fmt = g->fmt, n = (uint32_t)rows * w, bytes = fmt_bytes(fmt);
    const uint16_t *col = (const uint16_t *)pix;
    const uint32_t a = g->clear >> 24;
    const int clear_bg = (fmt == 0 && a < 128) || (fmt == 5 && (a >> 6) < 3);
    const uint32_t bg = pack_clear(fmt, g->clear);
    if (!clear_bg && fmt == 7) {
        /* Частый случай (прошивка 36): непрозрачный фон, RGB565 — среднее четырёх отсчётов, z и
           порог Байера не нужны. Два канала в одном слове: 0x07E0F81F разводит r, g, b. */
        uint16_t *out = (uint16_t *)pix;
        for (uint32_t i = 0; i < n; i++, col += 4) {
            const uint32_t v0 = col[0], v1 = col[1], v2 = col[2], v3 = col[3];
            const uint32_t m = 0x07E0F81Fu;
            const uint32_t sum = ((v0 | v0 << 16) & m) + ((v1 | v1 << 16) & m) + ((v2 | v2 << 16) & m) + ((v3 | v3 << 16) & m);
            /* суммы полей: b — разряды 0…6, r — 11…17, g — 21…28; друг на друга не заходят */
            const uint32_t sb = sum & 127u, sr = (sum >> 11) & 127u, sg = sum >> 21;
            out[i] = (uint16_t)((((sr + 2) >> 2) << 11) | (((sg + 2) >> 2) << 5) | ((sb + 2) >> 2));
        }
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint16_t *sp = col + 4 * i;
        const uint32_t *zp = g->zb + 4 * i;
        uint32_t sr = 0, sg = 0, sb = 0, cr = 0, cg = 0, cb = 0, k = 0;
        for (int s = 0; s < 4; s++) {
            uint32_t v = sp[s], r = v >> 11, gg = (v >> 5) & 63u, b = v & 31u;
            sr += r; sg += gg; sb += b;
            if (zp[s] >= g->zbase) {   /* отсчёт покрыт в этой полосе (меньше — прошлые поколения, фон) */
                cr += r; cg += gg; cb += b;
                k++;
            }
        }
        uint32_t x = i % w, y = (uint32_t)ys + i / w, d = bayer[4 * (y & 3u) + (x & 3u)];
        uint32_t out;
        if (clear_bg) {
            if (!k) {
                out = bg;
            } else if (fmt == 0) {
                out = (k >= 2 ? 0x8000u : 0u) | (((cr + k / 2) / k) << 10) | (((cg + k) / (2 * k)) << 5) |
                      ((cb + k / 2) / k);
            } else {                                        /* ARGB2 */
                uint32_t r = (cr * 255u + 31u * k / 2) / (31u * k), gg = (cg * 255u + 63u * k / 2) / (63u * k),
                         b = (cb * 255u + 31u * k / 2) / (31u * k), a2 = (3u * k + (a >> 6) * (4u - k) + 2u) / 4u;
                out = (a2 << 6) | (q(r, 3, d) << 4) | (q(gg, 3, d) << 2) | q(b, 3, d);
            }
        } else if (fmt == 7) {
            out = (((sr + 2) >> 2) << 11) | (((sg + 2) >> 2) << 5) | ((sb + 2) >> 2);
        } else if (fmt == 0) {
            out = 0x8000u | (((sr + 2) >> 2) << 10) | (((sg + 4) >> 3) << 5) | ((sb + 2) >> 2);
        } else {
            out = pack(fmt, (sr * 255u + 62u) / 124u, (sg * 255u + 126u) / 252u, (sb * 255u + 62u) / 124u, d);
        }
        if (bytes == 2)
            ((uint16_t *)pix)[i] = (uint16_t)out;
        else
            pix[i] = (uint8_t)out;
    }
}

/* Exact edge intersections. Divide once when starting a strip, then advance
   the quotient and nonnegative remainder. No 64-bit division per scanline.
   GUARD bounds edge slopes/divisors well inside signed 32 bits. */
typedef struct tex_edge {
    int64_t q;
    uint32_t rem, divisor, delta_rem;
    int32_t delta;
    int side;
} tex_edge_t;

static void tex_edges(const ftc3d_tri_t *t, int ox, int oy, int y, tex_edge_t edge[3])
{
    for (int e=0;e<3;e++) {
        int b=(e+1)%3;
        int64_t dx=(int64_t)t->x[b]-t->x[e], dy=(int64_t)t->y[b]-t->y[e];
        int64_t sx=-16*dy, sy=16*dx;
        int64_t ce=dx*(16*(int64_t)y+oy-t->y[e])-dy*(ox-(int64_t)t->x[e]);
        if (!(dy<0 || (dy==0 && dx>0))) ce--;
        tex_edge_t *p=&edge[e];
        p->side=sx>0?1:sx<0?-1:0;
        if (!sx) {p->q=ce;p->delta=(int32_t)sy;continue;}
        int64_t numerator=sx>0?-ce:ce;
        int32_t step=(int32_t)(sx>0?-sy:sy), divisor=(int32_t)(sx>0?sx:-sx);
        p->q=floor_div(numerator,divisor);
        p->rem=(uint32_t)(numerator-p->q*divisor);p->divisor=(uint32_t)divisor;
        p->delta=step/divisor;
        int32_t remainder=step-p->delta*divisor;
        if (remainder<0) {remainder+=divisor;p->delta--;}
        p->delta_rem=(uint32_t)remainder;
    }
}

static int tex_span(tex_edge_t edge[3], int w, int *left, int *right)
{
    int64_t lo=0,hi=w-1;
    for (int e=0;e<3;e++) {
        tex_edge_t *p=&edge[e];
        if (!p->side) {if(p->q<0)hi=-1;p->q+=p->delta;continue;}
        int64_t x=p->q+(p->side>0 && p->rem!=0);
        if (p->side>0) {if(x>lo)lo=x;} else if(x<hi)hi=x;
        p->q+=p->delta;p->rem+=p->delta_rem;
        if(p->rem>=p->divisor){p->rem-=p->divisor;p->q++;}
    }
    if(lo>hi)return 0;
    *left=(int)lo;*right=(int)hi;return 1;
}

static inline __attribute__((always_inline)) uint32_t tex_channel(float value, float light, float fog,
    uint32_t fog_color, int black_fog, float steps, float inv_steps)
{
    value*=light;
    if(black_fog)value=value*fog;
    else value=value*fog+(1-fog)*fog_color/255.0f;
    if(steps>0) {
        float q=value*steps;
        int whole=(int)q;
        if((float)whole>q)whole--;
        value=(float)whole*inv_steps;
    }
    return (uint32_t)clampi(value*255+0.5f,0,255);
}

/* Conservative upper bound for the depth produced by repeated float adds.
   n <= 1023. The error allowance exceeds gamma_n*(|z|+n*|step|), including
   rounding of the endpoint/bound itself. One depth unit covers subnormals.
   Strict comparison preserves original primitive ownership at equal Z. */
static FTC3D_HOT uint32_t tex_depth_upper(float z,float step,int n)
{
    float end=z+step*(float)n;
    /* Explicit builtins retain native FPU absolute value with -fno-builtin. */
    float magnitude=__builtin_fabsf(z)+__builtin_fabsf(step)*(float)n;
    float margin=magnitude*(FTC3D_K(4.0f*FLT_EPSILON)*(float)(n+1))+FTC3D_K(1.0f/16777216.0f);
    float upper=(z>end?z:end)+margin;
    if(!(upper>0 && upper<FTC3D_K(1.0f)))return 1u<<24;
    /* то же, что clampi(…, 1, 1 << 24), только границы — без чтения из flash */
    const float depth_upper=upper*FTC3D_K(16777216.0f);
    if(!(depth_upper>FTC3D_K(1.0f)))return 1;
    if(depth_upper>=FTC3D_K(16777216.0f))return 1u<<24;
    return (uint32_t)(int32_t)depth_upper;
}

/* Строка заведомо закрыта: везде в z-буфере уже ближе, чем самая ближняя её точка. zbase —
   поколение полосы (прошивка 42): значения меньше него — «пусто», такая строка не закрыта. */
static FTC3D_HOT int tex_hidden(const uint32_t *depth,int stride,int count,float z,float step,uint32_t zbase)
{
    if(count<8 || depth[0]<zbase || depth[(count-1)*stride]<zbase)return 0;
    uint32_t upper=tex_depth_upper(z,step,count-1)+zbase;
    if(depth[0]<=upper || depth[(count-1)*stride]<=upper)return 0;
    for(int i=1;i<count-1;i++)if(depth[i*stride]<=upper)return 0;
#ifdef FTC3D_PROBE
    ftc3d_hidden_spans++;ftc3d_hidden_samples+=(unsigned)count;
#endif
    return 1;
}

#ifdef FTC3D_PROBE
uint32_t ftc3d_depth_upper_test(float z,float step,int n){return tex_depth_upper(z,step,n);}
#endif

/* Generic textured path. Attribute planes contain attribute/z, so UV and RGB
   remain perspective correct after clipping. Transparent texels never write Z. */
static __attribute__((noinline)) void raster_tex(ftc3d_t *g, const ftc3d_tri_t *t, int ys, int rows,
                       uint8_t *pix, const ftc_bus_t *bus, uint32_t primitive, int ordered)
{
    float dx1=(float)(t->x[1]-t->x[0]), dx2=(float)(t->x[2]-t->x[0]);
    float dy1=(float)(t->y[1]-t->y[0]), dy2=(float)(t->y[2]-t->y[0]);
    int64_t area=(int64_t)(t->x[1]-t->x[0])*(t->y[2]-t->y[0])-
                 (int64_t)(t->x[2]-t->x[0])*(t->y[1]-t->y[0]);
    float inv=1.0f/(float)area, gx[6], gy[6], base[6];
    for (int k=0;k<6;k++) {
        const float *a=k ? t->attr[k-1] : t->iz;
        base[k]=a[0];
        gx[k]=((a[1]-a[0])*dy2-(a[2]-a[0])*dy1)*inv;
        gy[k]=((a[2]-a[0])*dx1-(a[1]-a[0])*dx2)*inv;
    }
    const int ns=g->aa ? 4 : 1, w=(int)g->w;
    const int bytes=(int)fmt_bytes(g->fmt);
    const uint32_t fmt=g->aa?7:g->fmt;
    const uint32_t fog_color=g->fog_color, material=g->material;
    const int black_fog=!(fog_color&0xffffffu);
    const uint32_t tex_format=g->tex_format,tex_width=g->tex_w;
    const int tex_right=(int)g->tex_w-1,tex_bottom=(int)g->tex_h-1;
    const float steps=g->color_steps,znear=g->znear,fog_far=g->fog_far;
    const float inv_fog=(g->material&1)?1.0f/(g->fog_far-g->fog_near):0;
    const float inv_steps=g->color_steps>0?1.0f/g->color_steps:0;
    int ya=t->y0>ys?t->y0:ys, yb=t->y1<ys+rows-1?t->y1:ys+rows-1;
    for (int sample=0;sample<ns;sample++) {
        int ox=g->aa?AA_X[sample]:8, oy=g->aa?AA_Y[sample]:8;
        tex_edge_t edge[3];tex_edges(t,ox,oy,ya,edge);
        for (int y=ya;y<=yb;y++) {
            int lo,hi;if(!tex_span(edge,w,&lo,&hi))continue;
            if (bus->pump) bus->pump(bus->ctx);
            float px=(float)(16*lo+ox-t->x[0]),py=(float)(16*y+oy-t->y[0]);
            float first_z=base[0]+gx[0]*px+gy[0]*py;
            if(tex_hidden(g->zb+((y-ys)*w+lo)*ns+sample,ns,hi-lo+1,first_z,gx[0]*16,g->zbase))continue;
            float a[6], step[6];
            a[0]=first_z;step[0]=gx[0]*16;
            for (int k=1;k<6;k++) {
                a[k]=base[k]+gx[k]*px+gy[k]*py;
                step[k]=gx[k]*16;
            }
            /* Scalar induction variables stay in FPU registers on RV32.
               The arrays forced six load/add/store iterations per pixel. */
            float az=a[0],au=a[1],av=a[2],ar=a[3],ag=a[4],ab=a[5];
            const float dz=step[0],du=step[1],dv=step[2],dr=step[3],dg=step[4],db=step[5];
            for (int x=(int)lo;x<=(int)hi;x++) {
                uint32_t at=(uint32_t)(((y-ys)*w+x)*ns+sample);
                uint32_t z=(uint32_t)clampi(az*16777216.0f,1,1<<24)+g->zbase;   /* поколение | 1…2^24 */
                if (az>0 && (z>g->zb[at] || (ordered && z==g->zb[at] && primitive<g->owner[at]))) {
                    float iz=1.0f/az;
                    int u=clampi(au*iz,0,tex_right);
                    int v=clampi(av*iz,0,tex_bottom);
                    uint32_t ti=(uint32_t)v*tex_width+(uint32_t)u, rgba, flags=0;
                    if (tex_format==0 || tex_format==3) {
                        uint32_t index=g->texture[ti];
                        if (tex_format==3) { rgba=g->palette[index*2]; flags=g->palette[index*2+1]; }
                        else rgba=g->palette[index];
                    } else {
                        uint32_t c=((const uint16_t *)g->texture)[ti];
                        uint32_t r,gg,b=((c&31)*255+15)/31;
                        if (tex_format==1) {
                            r=((c>>11)*255+15)/31; gg=(((c>>5)&63)*255+31)/63;
                            rgba=0xff000000u;
                        } else {
                            r=(((c>>10)&31)*255+15)/31; gg=(((c>>5)&31)*255+15)/31;
                            rgba=(c&0x8000)?0xff000000u:0;
                        }
                        rgba|=(r<<16)|(gg<<8)|b;
                    }
                    if ((rgba>>24)>=((material>>8)&255)) {
                        float fog=1;
                        if ((material&1) && !(flags&2)) {
                            fog=(fog_far-znear*iz)*inv_fog;
                            if (fog<0) fog=0; if (fog>1) fog=1;
                            if (material&2) fog=fog*fog*(3-2*fog);
                        }
                        float lr=1,lg=1,lb=1;
                        if(!(flags&1)){lr=ar*iz;lg=ag*iz;lb=ab*iz;}
                        uint32_t red=tex_channel(g->unorm[(rgba>>16)&255],lr,fog,(fog_color>>16)&255,black_fog,steps,inv_steps);
                        uint32_t green=tex_channel(g->unorm[(rgba>>8)&255],lg,fog,(fog_color>>8)&255,black_fog,steps,inv_steps);
                        uint32_t blue=tex_channel(g->unorm[rgba&255],lb,fog,fog_color&255,black_fog,steps,inv_steps);
                        uint32_t out=fmt==7?rgb565(red,green,blue):pack(fmt,red,green,blue,bayer[(y&3)*4+(x&3)]);
                        g->zb[at]=z;
                        if (ordered) g->owner[at]=(uint16_t)primitive;
                        if (g->aa || bytes==2) ((uint16_t *)pix)[at]=(uint16_t)out;
                        else pix[at]=(uint8_t)out;
                    }
                }
                az+=dz;au+=du;av+=dv;ar+=dr;ag+=dg;ab+=db;
            }
        }
    }
}

/* --- быстрый путь текстурированных треугольников (прошивка 25) ---------------------------------
 *
 * raster_tex — эталон: на каждой точке деление 1/z, около дюжины переводов float → int, туман
 * со smoothstep, квантование цвета через floor, проверки формата текстуры, цели и флагов. На
 * BL616 это ~440 тактов на точку экрана в кадре UNDERRUN. raster_tex_fast рисует то же для
 * самого частого случая — текстура с палитрой (INDEX8_ARGB8888 или INDEX8_MATERIAL), цель
 * RGB565, без SSAA, туман чёрный или выключен, не больше 255 ступеней цвета (fast_ok), — так:
 *   - глубина — точно как в эталоне (то же накопление az, то же сравнение и правило равных z):
 *     кто кого закрывает, не меняется;
 *   - перспектива — кусками до FAST_SEG точек: в начале куска 1/z и по нему u, v, свет и туман
 *     считаются точно, конец куска — начало следующего (одно деление на кусок), между ними —
 *     линейно, целыми числами. Кусок короче, где z на нём меняется больше чем на 3 %. Отличие
 *     от точной перспективы — доли текселя;
 *   - цвет канала: ступень w = floor(тексель/255 · свет · туман · ступени) — эталон считает так
 *     же (tex_channel), только во float. Здесь множитель K = свет · туман · ступени/255 · 2^20
 *     ведётся по точкам целым числом, и w = (тексель · K) >> 20: одно целое умножение на канал.
 *     Ошибка K — доли миллионной, так что граница ступени почти всегда там же, где у эталона
 *     (на ровно освещённой грани — та же ступень). Ступень → готовые биты RGB565 — таблицей
 *     fast_q565. Без квантования (ступеней 0) — так же, со «ступенями» 255 и округлением;
 *   - проверки — на кусок, а не на точку: z > 0 во всём куске, u и v внутри текстуры, ступень
 *     внутри таблицы. Тогда точки идут циклом без проверок (fast_run), иначе — осторожным
 *     (fast_run_safe, с проверками на каждой точке);
 *   - палитра — заранее одним словом на цвет (fast_pal): цвет, порог alpha, UNLIT, NO_FOG.
 *     Тексели с UNLIT или NO_FOG (лампы, индикаторы) редки: их K считает fast_rare.
 * Остальные случаи (SSAA, другие форматы, цветной туман) — через raster_tex. */
#define FAST_SEG 16
/* min и max float одной командой RV32F (fmin.s, fmax.s) без переходов: GCC без -ffast-math
   зовёт вместо них библиотечные fminf/fmaxf. На ПК — обычные fminf/fmaxf. */
#ifdef __riscv
static inline __attribute__((always_inline)) float fast_fmin(float a, float b) { float r; __asm__("fmin.s %0,%1,%2" : "=f"(r) : "f"(a), "f"(b)); return r; }
static inline __attribute__((always_inline)) float fast_fmax(float a, float b) { float r; __asm__("fmax.s %0,%1,%2" : "=f"(r) : "f"(a), "f"(b)); return r; }
#else
#define fast_fmin fminf
#define fast_fmax fmaxf
#endif
#define FAST_OPAQUE (1u << 24)
#define FAST_UNLIT  (1u << 25)
#define FAST_NOFOG  (1u << 26)
#define FAST_KSHIFT 20
#define FAST_QN     512

static int fast_ok(const ftc3d_t *g)
{
#ifdef FTC3D_PROBE
    if (ftc3d_exact) return 0;
#endif
    /* SSAA (прошивка 36): отсчёты всегда RGB565, формат цели — забота resolve_aa */
    return (g->aa || g->fmt == 7) && (g->tex_format == 0 || g->tex_format == 3) &&
           (!(g->material & 1) || !(g->fog_color & 0xffffffu)) && g->color_steps <= 255.0f;
}

/* Таблицы быстрого пути на этот RENDER. fast_q565[канал][w] — байт канала для ступени w, ровно
   как в tex_channel, уже сдвинутый на место в RGB565; дальше fast_wmax байт тот же (255).
   Строятся заново, только когда меняется color_steps. */
static void fast_tables(ftc3d_t *g)
{
    if (g->fast_lut_steps != g->color_steps) {
        const float steps = g->color_steps, inv_steps = steps > 0 ? 1.0f / steps : 0;
        const int32_t wmax = steps > 0 ? (int32_t)steps + 2 : 255;
        for (int32_t w = 0; w < FAST_QN; w++) {
            const int32_t s = w < wmax ? w : wmax;
            const uint32_t b = steps > 0 ? (uint32_t)clampi((float)s * inv_steps * 255 + 0.5f, 0, 255) : (uint32_t)s;
            g->fast_q565[0][w] = (uint16_t)((b >> 3) << 11);
            g->fast_q565[1][w] = (uint16_t)((b >> 2) << 5);
            g->fast_q565[2][w] = (uint16_t)(b >> 3);
        }
        g->fast_wmax = wmax;
        g->fast_lut_steps = g->color_steps;
    }
    const uint32_t ref = (g->material >> 8) & 255;
    for (int i = 0; i < 256; i++) {
        uint32_t rgba, flags = 0;
        if (g->tex_format == 3) { rgba = g->palette[2 * i]; flags = g->palette[2 * i + 1]; }
        else rgba = g->palette[i];
        g->fast_pal[i] = (rgba & 0xffffffu) | ((rgba >> 24) >= ref ? FAST_OPAQUE : 0) |
                         ((flags & 1u) ? FAST_UNLIT : 0) | ((flags & 2u) ? FAST_NOFOG : 0);
    }
}

/* Значения атрибутов в точке куска: u, v (тексели · 2^16), свет r, g, b и туман (float — для
   редких текселей), K r, g, b (целые, см. выше). */
typedef struct fast_end {
    float u, v, r, g, b, f;
    float kr, kg, kb;
} fast_end_t;

/* Точка куска: всё, что меняется по точкам, и постоянное кадра. */
typedef struct fast_seg {
    uint32_t *zb; uint16_t *owner, *pix;
    const uint32_t *pal; const uint8_t *tex;
    const uint16_t *qr, *qg, *qb;
    uint32_t tex_width, tex_right, tex_bottom, wmax, kr_round, primitive;
    uint32_t zbase;                /* поколение полосы (прошивка 42): прибавка к z при записи */
    /* SSAA с цветом раз на точку (прошивка 42, raster_tex_ms): z отсчёта s = z в центре точки +
       постоянная поправка — в единицах z-буфера (2^24, off24) и в долях (offz) */
    float off24[4], offz[4];
    /* покрытие строки: отсчёт s покрыт в точке x при cov_lo[s] ≤ x ≤ cov_hi[s]; в [cov_il, cov_ih]
       покрыты все четыре */
    int cov_lo[4], cov_hi[4], cov_il, cov_ih;
    float ks;
    fast_end_t *s, *e;             /* начало куска и точка через n (конец): два буфера по очереди */
    float rn;                      /* 1/n */
    /* по точкам куска: z (float, как в эталоне), u, v (16.16), K r, g, b и их шаги */
    float az, dz;
    int32_t U, dU, V, dV, dKr, dKg, dKb;
    uint32_t Kr, Kg, Kb;
} fast_seg_t;

/* Редкий тексель (UNLIT или NO_FOG): свет и туман в точке i куска — линейно по его концам.
   Вызывается прямо из цикла точек без call (inline), но на маловероятной ветке: значения
   берутся из памяти, регистры цикла не трогаются. */
#define FAST_RARE(Q, E, I, KR, KG, KB) do { \
        const float s_=(float)(I)*(Q)->rn; \
        const float fog_=((E)&FAST_NOFOG)?1.0f:(Q)->s->f+((Q)->e->f-(Q)->s->f)*s_; \
        const int lit_=!((E)&FAST_UNLIT); \
        const float lr_=lit_?(Q)->s->r+((Q)->e->r-(Q)->s->r)*s_:1.0f; \
        const float lg_=lit_?(Q)->s->g+((Q)->e->g-(Q)->s->g)*s_:1.0f; \
        const float lb_=lit_?(Q)->s->b+((Q)->e->b-(Q)->s->b)*s_:1.0f; \
        (KR)=(uint32_t)(lr_*fog_*(Q)->ks);(KG)=(uint32_t)(lg_*fog_*(Q)->ks);(KB)=(uint32_t)(lb_*fog_*(Q)->ks); \
    } while (0)

/* Точки куска без проверок: z > 0, u и v внутри текстуры, ступень внутри таблицы — проверено на
   весь кусок; ступеней меньше 32, значит, ступень считается без округления (kr_round = 0).
   ordered — константа: две отдельные функции (fast_run_o, fast_run_u), у каждой свои регистры —
   встроенный в большую raster_tex_fast цикл GCC держал бы половину значений на стеке.
   Возвращает z после куска (то же накопление, что в эталоне). */
static inline __attribute__((always_inline)) float fast_run(const fast_seg_t *q, uint32_t at, int n, const int ordered, const int st, const uint32_t rnd)
{
    uint32_t *zp=q->zb+at; uint16_t *pp=q->pix+at, *op=q->owner+at;
    const uint32_t *pal=q->pal; const uint8_t *tex=q->tex;
    const uint16_t *qt=q->qr;                       /* r, g, b — подряд по FAST_QN */
    const uint32_t tw=q->tex_width, primitive=q->primitive;
    /* z и шаг сразу в единицах z-буфера (прошивка 36): умножение на 2^24 меняет только порядок
       числа, поэтому сумма даёт те же разряды, что и прежняя в долях. Вызывающий ручается, что весь
       кусок лежит внутри (0, 1) с запасом: fmin.s и поправка нуля не нужны. */
    float az=q->az*FTC3D_K(16777216.0f); const float dz=q->dz*FTC3D_K(16777216.0f);
    int32_t U=q->U, V=q->V; const int32_t dU=q->dU, dV=q->dV;
    uint32_t Kr=q->Kr, Kg=q->Kg, Kb=q->Kb; const int32_t dKr=q->dKr, dKg=q->dKg, dKb=q->dKb;
    const uint32_t zbase=q->zbase;                  /* поколение полосы (прошивка 42) */
    /* Счётчика точек нет (прошивка 29): конец — по указателю, номер точки для редкого текселя
       — из него же. */
    uint16_t *const end=pp+n*st;                    /* st — шаг: 1, а у SSAA 4 (отсчёт той же точки) */
    for (;pp<end;zp+=st,pp+=st,op+=st) {
        const uint32_t z=(uint32_t)az+zbase;
        if (__builtin_expect(z>*zp || (ordered && z==*zp && primitive<*op),1)) {
            const uint32_t e=pal[tex[(uint32_t)(V>>16)*tw+(uint32_t)(U>>16)]];
            if (__builtin_expect((e&FAST_OPAQUE)!=0,1)) {
                *zp=z;
                if (ordered) *op=(uint16_t)primitive;
                if (__builtin_expect((e>>25)!=0,0)) {       /* FAST_UNLIT | FAST_NOFOG: разряды 25, 26 */
                    uint32_t kr,kg,kb;
                    const int i=(int)(n-(end-pp)/st);       /* номер точки в куске */
                    FAST_RARE(q,e,i,kr,kg,kb);
                    /* у редкого текселя свой K, он может быть больше K куска: ступень обрезается */
                    uint32_t wr=(((e>>16)&255u)*kr+rnd)>>FAST_KSHIFT, wg=(((e>>8)&255u)*kg+rnd)>>FAST_KSHIFT, wb=((e&255u)*kb+rnd)>>FAST_KSHIFT;
                    if (wr>FAST_QN-1u) wr=FAST_QN-1u;
                    if (wg>FAST_QN-1u) wg=FAST_QN-1u;
                    if (wb>FAST_QN-1u) wb=FAST_QN-1u;
                    *pp=(uint16_t)(qt[wr]|qt[FAST_QN+wg]|qt[2*FAST_QN+wb]);
                } else {
                    *pp=(uint16_t)(qt[(((e>>16)&255u)*Kr+rnd)>>FAST_KSHIFT]|qt[FAST_QN+((((e>>8)&255u)*Kg+rnd)>>FAST_KSHIFT)]|
                                   qt[2*FAST_QN+(((e&255u)*Kb+rnd)>>FAST_KSHIFT)]);
                }
#ifdef FTC3D_STATS
                ftc3d_fast_shaded++;
#endif
            }
        }
        az+=dz;U+=dU;V+=dV;Kr+=(uint32_t)dKr;Kg+=(uint32_t)dKg;Kb+=(uint32_t)dKb;
    }
    return az*FTC3D_K(1.0f/16777216.0f);
}
/* Варианты: порядок, шаг отсчёта и округление ступени. С ним — цвет без квантования: rnd = kr_round
   (прошивка 36, раньше такие кадры шли через fast_run_safe с проверкой на каждой точке). */
#define FAST_RND (1u<<(FAST_KSHIFT-1))
static FTC3D_HOT __attribute__((noinline)) float fast_run_o(const fast_seg_t *q, uint32_t at, int n) { return fast_run(q, at, n, 1, 1, 0); }
static FTC3D_HOT __attribute__((noinline)) float fast_run_u(const fast_seg_t *q, uint32_t at, int n) { return fast_run(q, at, n, 0, 1, 0); }
static FTC3D_HOT __attribute__((noinline)) float fast_run_o4(const fast_seg_t *q, uint32_t at, int n) { return fast_run(q, at, n, 1, 4, 0); }
static FTC3D_HOT __attribute__((noinline)) float fast_run_u4(const fast_seg_t *q, uint32_t at, int n) { return fast_run(q, at, n, 0, 4, 0); }
static FTC3D_HOT __attribute__((noinline)) float fast_run_or(const fast_seg_t *q, uint32_t at, int n) { return fast_run(q, at, n, 1, 1, FAST_RND); }
static FTC3D_HOT __attribute__((noinline)) float fast_run_ur(const fast_seg_t *q, uint32_t at, int n) { return fast_run(q, at, n, 0, 1, FAST_RND); }
static FTC3D_HOT __attribute__((noinline)) float fast_run_o4r(const fast_seg_t *q, uint32_t at, int n) { return fast_run(q, at, n, 1, 4, FAST_RND); }
static FTC3D_HOT __attribute__((noinline)) float fast_run_u4r(const fast_seg_t *q, uint32_t at, int n) { return fast_run(q, at, n, 0, 4, FAST_RND); }

/* Точки куска с проверками на каждой: z > 0, края текстуры, ступень. */
static __attribute__((noinline)) float fast_run_safe(const fast_seg_t *q, uint32_t at, int n, int ordered, int st)
{
    const uint32_t wmax=FAST_QN-1;
    float az=q->az; const float dz=q->dz;
    int32_t U=q->U, V=q->V; const int32_t dU=q->dU, dV=q->dV;
    uint32_t Kr=q->Kr, Kg=q->Kg, Kb=q->Kb; const int32_t dKr=q->dKr, dKg=q->dKg, dKb=q->dKb;
    for (int i=0;i<n;i++,at+=(uint32_t)st) {
        if (az>0) {
            uint32_t z=(uint32_t)(fast_fmin(az,1.0f)*16777216.0f);
            z+=(z==0);
            z+=q->zbase;                                /* поколение полосы (прошивка 42) */
            if (z>q->zb[at] || (ordered && z==q->zb[at] && q->primitive<q->owner[at])) {
                uint32_t ui=(uint32_t)(U>>16), vi=(uint32_t)(V>>16);
                if (ui>q->tex_right) ui=U<0?0:q->tex_right;
                if (vi>q->tex_bottom) vi=V<0?0:q->tex_bottom;
                const uint32_t e=q->pal[q->tex[vi*q->tex_width+ui]];
                if (e&FAST_OPAQUE) {
                    uint32_t kr=(int32_t)Kr<0?0:Kr,kg=(int32_t)Kg<0?0:Kg,kb=(int32_t)Kb<0?0:Kb;
                    if (e&(FAST_UNLIT|FAST_NOFOG)) FAST_RARE(q,e,i,kr,kg,kb);
                    uint32_t wr=(((e>>16)&255u)*kr+q->kr_round)>>FAST_KSHIFT;
                    uint32_t wg=(((e>>8)&255u)*kg+q->kr_round)>>FAST_KSHIFT;
                    uint32_t wb=((e&255u)*kb+q->kr_round)>>FAST_KSHIFT;
                    if (wr>wmax) wr=wmax;
                    if (wg>wmax) wg=wmax;
                    if (wb>wmax) wb=wmax;
                    q->zb[at]=z;
                    if (ordered) q->owner[at]=(uint16_t)q->primitive;
                    q->pix[at]=(uint16_t)(q->qr[wr]|q->qg[wg]|q->qb[wb]);
#ifdef FTC3D_STATS
                    ftc3d_fast_shaded++;
#endif
                }
            }
        }
        az+=dz;U+=dU;V+=dV;Kr+=(uint32_t)dKr;Kg+=(uint32_t)dKg;Kb+=(uint32_t)dKb;
    }
    return az;
}

/* Рёбра в 32 битах: та же арифметика, что в tex_span, когда все значения на строках этой полосы
   заведомо помещаются в int32 (у треугольников в кадре — почти всегда). Покрытие то же. */
typedef struct tex_edge32 {
    int32_t q, delta;
    uint32_t rem, divisor, delta_rem;
    int side;
} tex_edge32_t;

static int tex_edges32(const tex_edge_t edge[3], int rows, tex_edge32_t out[3])
{
    for (int e=0;e<3;e++) {
        const tex_edge_t *p=&edge[e];
        const int64_t q=p->q<0?-p->q:p->q, d=p->delta<0?-(int64_t)p->delta:(int64_t)p->delta;
        if (q+(d+1)*(int64_t)(rows+1)>=0x40000000LL) return 0;
        out[e].q=(int32_t)p->q;out[e].delta=p->delta;out[e].rem=p->rem;out[e].divisor=p->divisor;
        out[e].delta_rem=p->delta_rem;out[e].side=p->side;
        if (!p->side) {out[e].rem=0;out[e].delta_rem=0;out[e].divisor=0xFFFFFFFFu;}   /* см. ниже */
    }
    return 1;
}

/* Рёбра сразу в 32 битах (прошивка 29): та же арифметика, что tex_edges + tex_edges32, когда все
   вершины ближе 2^13 (1/16 точки, т. е. 512 точек) к началу цели, а строка y < 2^11: тогда
   |dx|, |dy| < 2^14, слагаемые ce < 2^27, ce < 2^28 и частные помещаются в int32 с запасом —
   64-битные произведения и деления tex_edges не нужны, результат побитно тот же. У ребра без
   наклона (side 0) остаток 0, шаг остатка 0, делитель 0xFFFFFFFF: общий шаг строки
   (tex_span32) тогда не переносит в q ничего лишнего. Дальних (отсечённых у znear) вершин —
   0: путь через tex_edges. */
static FTC3D_HOT int tex_direct_ok(const ftc3d_tri_t *t, int y)
{
    for (int i=0;i<3;i++)
        if (t->x[i]<=-0x2000||t->x[i]>=0x2000||t->y[i]<=-0x2000||t->y[i]>=0x2000) return 0;
    return y>=0&&y<0x800;
}

/* Одно ребро e (от вершины e к следующей) на строке y; 0 — на rows строках не помещается в int32 */
static FTC3D_HOT int tex_edge32_direct(const ftc3d_tri_t *t, int e, int ox, int oy, int y, int rows, tex_edge32_t *p)
{
    const int b=(e+1)%3;
    const int32_t dx=t->x[b]-t->x[e], dy=t->y[b]-t->y[e];
    const int32_t sx=-16*dy, sy=16*dx;
    int32_t ce=dx*(16*y+oy-t->y[e])-dy*(ox-t->x[e]);
    if (!(dy<0 || (dy==0 && dx>0))) ce--;
    p->side=sx>0?1:sx<0?-1:0;
    if (!sx) {
        p->q=ce;p->delta=sy;p->rem=0;p->delta_rem=0;p->divisor=0xFFFFFFFFu;
    } else {
        const int32_t numerator=sx>0?-ce:ce, step=sx>0?-sy:sy, divisor=sx>0?sx:-sx;
        const int32_t q=numerator>=0?numerator/divisor:-((-numerator+divisor-1)/divisor);   /* floor_div */
        p->q=q;p->rem=(uint32_t)(numerator-q*divisor);p->divisor=(uint32_t)divisor;
        p->delta=step/divisor;
        int32_t remainder=step-p->delta*divisor;
        if (remainder<0) {remainder+=divisor;p->delta--;}
        p->delta_rem=(uint32_t)remainder;
    }
    /* та же граница, что в tex_edges32: q и шаги на строках полосы — в int32 */
    const int64_t aq=p->q<0?-(int64_t)p->q:p->q, ad=p->delta<0?-(int64_t)p->delta:(int64_t)p->delta;
    return aq+(ad+1)*(int64_t)(rows+1)<0x40000000LL;
}

static FTC3D_HOT int tex_edges32_direct(const ftc3d_tri_t *t, int ox, int oy, int y, int rows, tex_edge32_t out[3])
{
    if (!tex_direct_ok(t,y)) return 0;
    for (int e=0;e<3;e++)
        if (!tex_edge32_direct(t,e,ox,oy,y,rows,&out[e])) return 0;
    return 1;
}

/* Два ребра на строку (прошивка 37). Вершины по высоте: A ≤ B ≤ C. Длинное ребро AC есть на каждой
   строке, короткое — AB до высоты B и BC после неё; третье считать незачем, и в счёт, и в шаг.
   Почему покрытие то же самое: E1, E2, E3 — целые функции рёбер, точка внутри, когда все ≥ 0 (у
   «неправого» ребра E − 1 ≥ 0). Пусть отсчёт строки S лежит в высоте треугольника, но вне высоты
   ребра e3. Тогда сечение клина E1 ≥ 0, E2 ≥ 0 на этой строке — это и есть сечение самого
   треугольника, а на e3 его точек нет: E3 > 0, то есть E3 − 1 ≥ 0, и условие e3 выполнено само.
   Нужна площадь > 0: у вырожденного клин не сводится к сечению (его ведёт старый путь).
   Отсчёт ровно на высоте B лежит на всех трёх рёбрах: на этой строке работают оба коротких.
   Строки вне высоты треугольника всегда пусты: они и не считаются. */
typedef struct tex_two {
    int first, last;               /* строки с отсчётом в высоте треугольника */
    int mid, both;                 /* на строке mid короткое ребро сменится на lower; both — S = B */
    tex_edge32_t lng, sh, lower;
} tex_two_t;

/* 0 — не подходит (остаётся путь с тремя рёбрами); first > last — строк нет. */
static FTC3D_HOT int tex_two_setup(const ftc3d_tri_t *t, int ox, int oy, int ya, int yb, tex_two_t *p)
{
    if (!tex_direct_ok(t,ya)) return 0;
    int ia=0,ib=1,ic=2,s;
    if (t->y[ia]>t->y[ib]) {s=ia;ia=ib;ib=s;}
    if (t->y[ib]>t->y[ic]) {s=ib;ib=ic;ic=s;}
    if (t->y[ia]>t->y[ib]) {s=ia;ia=ib;ib=s;}
    const int ytop=(t->y[ia]-oy+15)>>4, ybot=(t->y[ic]-oy)>>4, mid=(t->y[ib]-oy+15)>>4;
    p->first=ytop>ya?ytop:ya;
    p->last=ybot<yb?ybot:yb;
    if (p->first>p->last) return 1;
    p->both=16*mid+oy==t->y[ib];
    p->mid=0x7fffffff;
    const int rows=p->last-p->first+1;
    /* ребро напротив вершины k — от вершины k + 1 */
    if (!tex_edge32_direct(t,(ib+1)%3,ox,oy,p->first,rows,&p->lng)) return 0;
    if (p->first<mid || (p->first==mid && p->both)) {
        if (!tex_edge32_direct(t,(ic+1)%3,ox,oy,p->first,rows,&p->sh)) return 0;
        if (mid<=p->last) {
            if (!tex_edge32_direct(t,(ia+1)%3,ox,oy,mid,p->last-mid+1,&p->lower)) return 0;
            p->mid=mid;
        }
    } else if (!tex_edge32_direct(t,(ia+1)%3,ox,oy,p->first,rows,&p->sh)) return 0;
    return 1;
}

/* Ребро на строке (прошивка 29) — то же, что шаг tex_span: левое ребро (side > 0) поднимает lo,
   правое опускает hi, ребро без наклона при q < 0 гасит строку; затем шаг на строку. Шаг общий
   для всех рёбер: у ребра без наклона остаток и его шаг 0, а делитель 0xFFFFFFFF — переноса не
   бывает, q растёт на delta, как в tex_span. Q и R — переменные (в регистрах), E — ребро. */
#define FAST_EDGE(Q, R, E, LO, HI) do { \
        if ((E).side > 0) { const int32_t x_ = (Q) + ((R) != 0); if (x_ > (LO)) (LO) = x_; } \
        else if ((E).side < 0) { if ((Q) < (HI)) (HI) = (Q); } \
        else if ((Q) < 0) (HI) = -1; \
        const uint32_t r_ = (R) + (E).delta_rem, c_ = r_ >= (E).divisor; \
        (R) = r_ - (c_ ? (E).divisor : 0u); (Q) += (E).delta + (int32_t)c_; \
    } while (0)

/* Строка y при двух рёбрах: Q0, R0 — длинное, Q1, R1 — короткое */
#define FAST_TWO_ROW(TW, Q0, R0, Q1, R1, Y, LO, HI) do { \
        if ((Y) == (TW).mid) { \
            if ((TW).both) FAST_EDGE(Q1, R1, (TW).sh, LO, HI); \
            (TW).sh = (TW).lower; (Q1) = (TW).lower.q; (R1) = (TW).lower.rem; \
        } \
        FAST_EDGE(Q0, R0, (TW).lng, LO, HI); FAST_EDGE(Q1, R1, (TW).sh, LO, HI); \
    } while (0)

#ifdef FTC3D_PROBE
/* Проверка на ПК: границы строк ya…yb двумя и тремя рёбрами; пустая строка — lo > hi. Возвращает
   1, если путь двух рёбер подошёл (для площади > 0 и близких вершин). */
int ftc3d_two_edges_probe(const ftc3d_tri_t *t, int ox, int oy, int ya, int yb, int w, int *lo2, int *hi2, int *lo3, int *hi3)
{
    tex_two_t tw;
    tex_edge32_t e[3];
    if (!tex_two_setup(t,ox,oy,ya,yb,&tw) || !tex_edges32_direct(t,ox,oy,ya,yb-ya+1,e)) return 0;
    int32_t q0=0,q1=0;
    uint32_t r0=0,r1=0;
    if (tw.first<=tw.last) {q0=tw.lng.q;q1=tw.sh.q;r0=tw.lng.rem;r1=tw.sh.rem;}
    int32_t a0=e[0].q,a1=e[1].q,a2=e[2].q;
    uint32_t b0=e[0].rem,b1=e[1].rem,b2=e[2].rem;
    for (int y=ya;y<=yb;y++) {
        int32_t lo=0,hi=w-1;
        FAST_EDGE(a0,b0,e[0],lo,hi);FAST_EDGE(a1,b1,e[1],lo,hi);FAST_EDGE(a2,b2,e[2],lo,hi);
        lo3[y-ya]=lo;hi3[y-ya]=hi;
        lo=0;hi=w-1;
        if (y<tw.first||y>tw.last) hi=-1;
        else FAST_TWO_ROW(tw,q0,r0,q1,r1,y,lo,hi);
        lo2[y-ya]=lo;hi2[y-ya]=hi;
    }
    return 1;
}
#endif

/* Границы z куска для fast_run: с запасом на ошибку накопления, чтобы z остался внутри [1, 2^24) */
#define FAST_Z_MIN FTC3D_K(2e-7f)
#define FAST_Z_MAX FTC3D_K(0.999f)

/* 1/n для куска из n точек */
static const float fast_rcp[FAST_SEG + 1] FTC3D_RODATA = {
    0, 1.0f, 1.0f / 2, 1.0f / 3, 1.0f / 4, 1.0f / 5, 1.0f / 6, 1.0f / 7, 1.0f / 8,
    1.0f / 9, 1.0f / 10, 1.0f / 11, 1.0f / 12, 1.0f / 13, 1.0f / 14, 1.0f / 15, 1.0f / 16};

static FTC3D_HOT __attribute__((noinline)) void raster_tex_fast(ftc3d_t *g, const ftc3d_tri_t *t, int ys, int rows,
                       uint16_t *pix, const ftc_bus_t *bus, uint32_t primitive, int ordered)
{
    /* Плоскости атрибутов — как в raster_tex: z (= znear/z) и u, v, r, g, b, делённые на z. */
    float dx1=(float)(t->x[1]-t->x[0]), dx2=(float)(t->x[2]-t->x[0]);
    float dy1=(float)(t->y[1]-t->y[0]), dy2=(float)(t->y[2]-t->y[0]);
    int64_t area=(int64_t)(t->x[1]-t->x[0])*(t->y[2]-t->y[0])-
                 (int64_t)(t->x[2]-t->x[0])*(t->y[1]-t->y[0]);
    /* площадь — во float; в int32 она почти всегда помещается, и перевод тогда аппаратный */
    float inv=FTC3D_K(FTC3D_K(1.0f))/(area>=-0x7fffffffLL && area<=0x7fffffffLL?(float)(int32_t)area:(float)area), gx[6], gy[6], base[6];
    for (int k=0;k<6;k++) {
        const float *a=k ? t->attr[k-1] : t->iz;
        base[k]=a[0];
        gx[k]=((a[1]-a[0])*dy2-(a[2]-a[0])*dy1)*inv;
        gy[k]=((a[2]-a[0])*dx1-(a[1]-a[0])*dx2)*inv;
    }
    const int w=(int)g->w;
    const float znear=g->znear, fog_far=g->fog_far;
    const int fog_on=(g->material&1)!=0, smooth=(g->material&2)!=0;
    const float inv_fog=fog_on?FTC3D_K(FTC3D_K(1.0f))/(g->fog_far-g->fog_near):0;
    /* K = свет · туман · S/255 · 2^20, где S — ступеней (без квантования — 255 и округление:
       прибавка kr_round перед сдвигом). Свет ≤ 16, S ≤ 255: тексель · K < 2^32. Если 16 · S + 1 <
       FAST_QN, ступень всегда внутри таблицы, и обрезать её не нужно. */
    const float S=g->color_steps>0?g->color_steps:FTC3D_K(FTC3D_K(255.0f));
    fast_seg_t q;
    fast_end_t ends[2];
    q.s=&ends[0];q.e=&ends[1];
    q.zb=g->zb;q.owner=g->owner;q.pix=pix;q.pal=g->fast_pal;q.tex=g->texture;q.zbase=g->zbase;
    q.qr=g->fast_q565[0];q.qg=g->fast_q565[1];q.qb=g->fast_q565[2];
    q.tex_width=g->tex_w;q.tex_right=g->tex_w-1;q.tex_bottom=g->tex_h-1;
    q.wmax=(uint32_t)g->fast_wmax;q.kr_round=g->color_steps>0?0u:1u<<(FAST_KSHIFT-1);q.primitive=primitive;
    q.ks=S/FTC3D_K(FTC3D_K(255.0f))*FTC3D_K((float)(1u<<FAST_KSHIFT));
    const int wfits=FTC3D_K(FTC3D_K(16.0f))*S+FTC3D_K(FTC3D_K(1.0f))<FTC3D_K((float)FAST_QN);
    /* Иначе (цвет без квантования) — проверка на кусок: (255·K + rnd) >> 20 ≤ FAST_QN − 1 при K < kmax */
    const uint32_t kmax=(((uint32_t)FAST_QN-1u)<<FAST_KSHIFT)/255u-4096u;
    /* вариант цикла точек — один на весь треугольник */
    float (*const run_fn)(const fast_seg_t *, uint32_t, int)=q.kr_round
        ?(g->aa?(ordered?fast_run_o4r:fast_run_u4r):(ordered?fast_run_or:fast_run_ur))
        :(g->aa?(ordered?fast_run_o4:fast_run_u4):(ordered?fast_run_o:fast_run_u));
    const int32_t umax=(int32_t)(q.tex_right<<16|0xffffu), vmax=(int32_t)(q.tex_bottom<<16|0xffffu);
    const float UV=FTC3D_K(FTC3D_K(65536.0f));   /* u, v — тексели · 2^16 */
    int ya=t->y0>ys?t->y0:ys, yb=t->y1<ys+rows-1?t->y1:ys+rows-1;
    const uint32_t pump_mask=g->fast_pump_mask;
    void (*const pump)(void *)=bus->pump;
    void *const pump_ctx=bus->ctx;
    /* SSAA (прошивка 36): четыре прохода, по одному на отсчёт, с его смещением; отсчёт s точки i —
       в буферах под номером 4·i + s, как в raster_tex */
    const int ns=g->aa?4:1;
    const unsigned ns_shift=g->aa?2u:0u;
    for (int sample=0;sample<ns;sample++) {
    const int ox=g->aa?AA_X[sample]:8, oy=g->aa?AA_Y[sample]:8;
    /* Рёбра: обычно сразу в 32 битах; дальние вершины — через 64 бита (tex_edges), а если и в
       полосе значения не помещаются в int32 — шаг строк тоже в 64 битах (tex_span). */
    tex_edge_t edge[3];
    tex_edge32_t e32[3];
    tex_two_t tw;
    const int two=area>0&&tex_two_setup(t,ox,oy,ya,yb,&tw);
    int narrow=0,row_a=ya,row_b=yb;
    /* то, что меняется по строкам (q и остаток), — в переменных, а не в массиве в памяти */
    int32_t q0=0,q1=0,q2=0;
    uint32_t r0=0,r1=0,r2=0;
    if (two) {
        row_a=tw.first;row_b=tw.last;
        if (row_a<=row_b) {q0=tw.lng.q;r0=tw.lng.rem;q1=tw.sh.q;r1=tw.sh.rem;}
    } else {
        narrow=tex_edges32_direct(t,ox,oy,ya,yb-ya+1,e32);
        if (!narrow) {tex_edges(t,ox,oy,ya,edge);narrow=tex_edges32(edge,yb-ya+1,e32);}
        if (narrow) {q0=e32[0].q;q1=e32[1].q;q2=e32[2].q;r0=e32[0].rem;r1=e32[1].rem;r2=e32[2].rem;}
    }
#ifdef FTC3D_STATS
    ftc3d_fast_calls++;
#endif
    for (int y=row_a;y<=row_b;y++) {
        int lo,hi;
        if (two) {
            int32_t lo_=0,hi_=w-1;
            FAST_TWO_ROW(tw,q0,r0,q1,r1,y,lo_,hi_);
            if (lo_>hi_) continue;
            lo=lo_;hi=hi_;
        }
        else if (narrow) {
            int32_t lo_=0,hi_=w-1;
            FAST_EDGE(q0,r0,e32[0],lo_,hi_);FAST_EDGE(q1,r1,e32[1],lo_,hi_);FAST_EDGE(q2,r2,e32[2],lo_,hi_);
            if (lo_>hi_) continue;
            lo=lo_;hi=hi_;
        }
        else if(!tex_span(edge,w,&lo,&hi))continue;
        if (pump && !((uint32_t)y&pump_mask)) pump(pump_ctx);
#ifdef FTC3D_STATS
        ftc3d_fast_spans++;
#endif
        float px=(float)(16*lo+ox-t->x[0]),py=(float)(16*y+oy-t->y[0]);
        float first_z=base[0]+gx[0]*px+gy[0]*py;
        const uint32_t row=(uint32_t)((y-ys)*w);
        if(hi-lo>=7 && tex_hidden(q.zb+((row+(uint32_t)lo)<<ns_shift)+(uint32_t)sample,ns,hi-lo+1,first_z,gx[0]*FTC3D_K(16.0f),q.zbase))continue;
#ifdef FTC3D_STATS
        ftc3d_fast_rows++;ftc3d_fast_tested+=(unsigned)(hi-lo+1);
#endif
        float az=first_z,au=base[1]+gx[1]*px+gy[1]*py,av=base[2]+gx[2]*px+gy[2]*py;
        float ar=base[3]+gx[3]*px+gy[3]*py,ag=base[4]+gx[4]*px+gy[4]*py,ab=base[5]+gx[5]*px+gy[5]*py;
        const float dz=gx[0]*FTC3D_K(16.0f),du=gx[1]*FTC3D_K(16.0f),dv=gx[2]*FTC3D_K(16.0f),dr=gx[3]*FTC3D_K(16.0f),dg=gx[4]*FTC3D_K(16.0f),db=gx[5]*FTC3D_K(16.0f);
        /* Значения в точке по атрибутам/z и z (z > 0) */
#define FAST_AT(P, Z, A_U, A_V, A_R, A_G, A_B) do { \
            const float iz_=FTC3D_K(FTC3D_K(1.0f))/(Z); \
            const float r_=fast_fmax(FTC3D_K(0.0f),fast_fmin(FTC3D_K(16.0f),(A_R)*iz_)); \
            const float g_=fast_fmax(FTC3D_K(0.0f),fast_fmin(FTC3D_K(16.0f),(A_G)*iz_)); \
            const float b_=fast_fmax(FTC3D_K(0.0f),fast_fmin(FTC3D_K(16.0f),(A_B)*iz_)); \
            float f_=FTC3D_K(FTC3D_K(1.0f)); \
            if (fog_on) { f_=fast_fmax(FTC3D_K(0.0f),fast_fmin(FTC3D_K(1.0f),(fog_far-znear*iz_)*inv_fog)); if (smooth) f_=f_*f_*(FTC3D_K(3.0f)-FTC3D_K(2.0f)*f_); } \
            (P)->u=(A_U)*iz_*UV; (P)->v=(A_V)*iz_*UV; (P)->r=r_; (P)->g=g_; (P)->b=b_; (P)->f=f_; \
            const float fk_=f_*q.ks; \
            (P)->kr=r_*fk_; (P)->kg=g_*fk_; (P)->kb=b_*fk_; } while (0)
        /* Строка — один кусок (прошивка 43). У мелких треугольников строка короче FAST_SEG точек
           (у комнаты WALL-E — в среднем 7), и общий цикл кусков ниже тратил на неё больше, чем сами
           точки: деление куска, буферы концов по меняющимся указателям, учёт «начало уже есть».
           Здесь — те же действия с плавающей точкой в том же порядке (картинка та же), только
           напрямую. Условия — ровно те, при которых общий цикл сделал бы один кусок на всю строку:
           строка не длиннее FAST_SEG, z > 0 на обоих концах и меняется на ней не больше чем на 3 %. */
        if (ns==1) {
            const int n=hi-lo+1;
            const float azE=az+dz*(float)n;
            const float zm=az<azE?az:azE, zd=azE-az;
            if (n<=FAST_SEG && az>0 && azE>0 && (n<=2 || (zd<0?-zd:zd)<=FTC3D_K(FTC3D_K(0.03f))*zm)) {
#ifdef FTC3D_STATS
                ftc3d_fast_segments++;
#endif
                const float fn=(float)n, azL=az+dz*(fn-FTC3D_K(1.0f));
                fast_end_t *const s=&ends[0], *const e=&ends[1];
                FAST_AT(s, az, au, av, ar, ag, ab);
                FAST_AT(e, azE, au+du*fn, av+dv*fn, ar+dr*fn, ag+dg*fn, ab+db*fn);
                const float rn=fast_rcp[n];
                q.s=s;q.e=e;q.rn=rn;
                const int32_t U=(int32_t)s->u, dU=(int32_t)((e->u-s->u)*rn);
                const int32_t V=(int32_t)s->v, dV=(int32_t)((e->v-s->v)*rn);
                q.az=az;q.dz=dz;q.U=U;q.dU=dU;q.V=V;q.dV=dV;
                q.Kr=(uint32_t)s->kr;q.Kg=(uint32_t)s->kg;q.Kb=(uint32_t)s->kb;
                q.dKr=(int32_t)((e->kr-s->kr)*rn);q.dKg=(int32_t)((e->kg-s->kg)*rn);q.dKb=(int32_t)((e->kb-s->kb)*rn);
                const int32_t UL=U+dU*(n-1), VL=V+dV*(n-1);
                const uint32_t at=row+(uint32_t)lo;
                int kfits=wfits;
                if (!kfits) {
                    const uint32_t KrL=q.Kr+(uint32_t)q.dKr*(uint32_t)(n-1), KgL=q.Kg+(uint32_t)q.dKg*(uint32_t)(n-1), KbL=q.Kb+(uint32_t)q.dKb*(uint32_t)(n-1);
                    kfits=q.Kr<kmax && q.Kg<kmax && q.Kb<kmax && KrL<kmax && KgL<kmax && KbL<kmax;
                }
                if (az>=FAST_Z_MIN && azL>=FAST_Z_MIN && az<=FAST_Z_MAX && azL<=FAST_Z_MAX && kfits && (uint32_t)U<=(uint32_t)umax && (uint32_t)UL<=(uint32_t)umax &&
                    (uint32_t)V<=(uint32_t)vmax && (uint32_t)VL<=(uint32_t)vmax)
                    run_fn(&q,at,n);
                else
                    fast_run_safe(&q,at,n,ordered,1);
                continue;
            }
        }
        int have_start=0;
        for (int x=lo;x<=hi;) {
            int n=hi-x+1;if(n>FAST_SEG)n=FAST_SEG;
            /* Линейное приближение перспективы точно, пока z на куске почти не меняется: кусок
               делится пополам, пока z (= znear/z) меняется на нём больше чем на 3 %. В кадре
               UNDERRUN кусок почти всегда — все 16 точек или весь остаток строки. */
            /* azE — z в точке x + n (конец куска); то же выражение, что и после деления */
            float azE=az+dz*(float)n;
            while (n>2) {
                const float m=az<azE?az:azE, dd=azE-az;
                if (!(m>0) || (dd<0?-dd:dd)<=FTC3D_K(FTC3D_K(0.03f))*m) break;
                n=(n+1)>>1;
                azE=az+dz*(float)n;
            }
#ifdef FTC3D_STATS
            ftc3d_fast_segments++;
#endif
            const float fn=(float)n, azL=az+dz*(fn-FTC3D_K(1.0f));
            /* атрибуты в конце куска — они же начало следующего: считаются один раз */
            const float auE=au+du*fn, avE=av+dv*fn, arE=ar+dr*fn, agE=ag+dg*fn, abE=ab+db*fn;
            if (!(az>0) && !(azL>0)) {
                /* z ≤ 0 во всём куске (он линеен) — эталон тут ничего не рисует */
                for (int i=0;i<n;i++) az+=dz;
                au=auE;av=avE;ar=arE;ag=agE;ab=abE;
                have_start=0;x+=n;continue;
            }
            if (!have_start) {
                const float zs=az>0?az:azL;
                FAST_AT(q.s, zs, au, av, ar, ag, ab);
            }
            /* Конец — в точке x + n, он же начало следующего куска. Если там z ≤ 0 (за краем
               треугольника, у горизонта), конец берётся в последней точке куска. */
            int span=n;
            if (azE>0) {
                FAST_AT(q.e, azE, auE, avE, arE, agE, abE);
            } else {
                const float fl=fn-FTC3D_K(1.0f), zl=azL>0?azL:az;
                FAST_AT(q.e, zl, au+du*fl, av+dv*fl, ar+dr*fl, ag+dg*fl, ab+db*fl);
                span=n>1?n-1:1;
            }
            q.rn=fast_rcp[span];
            const int32_t U=(int32_t)q.s->u, dU=(int32_t)((q.e->u-q.s->u)*q.rn);
            const int32_t V=(int32_t)q.s->v, dV=(int32_t)((q.e->v-q.s->v)*q.rn);
            q.az=az;q.dz=dz;q.U=U;q.dU=dU;q.V=V;q.dV=dV;
            q.Kr=(uint32_t)q.s->kr;q.Kg=(uint32_t)q.s->kg;q.Kb=(uint32_t)q.s->kb;
            q.dKr=(int32_t)((q.e->kr-q.s->kr)*q.rn);q.dKg=(int32_t)((q.e->kg-q.s->kg)*q.rn);q.dKb=(int32_t)((q.e->kb-q.s->kb)*q.rn);
            /* Проверки на весь кусок: u, v в последней точке (между — линейно) и z */
            const int32_t UL=U+dU*(n-1), VL=V+dV*(n-1);
            const uint32_t at=((row+(uint32_t)x)<<ns_shift)+(uint32_t)sample;
            /* 0 ≤ U ≤ umax одним беззнаковым сравнением (umax ≥ 0), так же V */
            /* Ступень — в таблице на всём куске: K линеен, значит, хватает концов; (uint32_t) отсекает и K < 0 */
            int kfits=wfits;
            if (!kfits) {
                const uint32_t KrL=q.Kr+(uint32_t)q.dKr*(uint32_t)(n-1), KgL=q.Kg+(uint32_t)q.dKg*(uint32_t)(n-1), KbL=q.Kb+(uint32_t)q.dKb*(uint32_t)(n-1);
                kfits=q.Kr<kmax && q.Kg<kmax && q.Kb<kmax && KrL<kmax && KgL<kmax && KbL<kmax;
            }
            if (az>=FAST_Z_MIN && azL>=FAST_Z_MIN && az<=FAST_Z_MAX && azL<=FAST_Z_MAX && kfits && (uint32_t)U<=(uint32_t)umax && (uint32_t)UL<=(uint32_t)umax &&
                (uint32_t)V<=(uint32_t)vmax && (uint32_t)VL<=(uint32_t)vmax)
                az=run_fn(&q,at,n);
            else
                az=fast_run_safe(&q,at,n,ordered,ns);
            au=auE;av=avE;ar=arE;ag=agE;ab=abE;
            if (azE>0 && span==n) {fast_end_t *t_=q.s;q.s=q.e;q.e=t_;have_start=1;} else have_start=0;
            x+=n;
        }
#undef FAST_AT
    }
    }
}

/* --- SSAA с цветом раз на точку (прошивка 42) -----------------------------------------------------
 *
 * Было (прошивки 36–41): быстрый путь SSAA проходил треугольник четыре раза — по разу на отсчёт
 * (AA_X, AA_Y): заново рёбра, строки, куски перспективы, и в каждой точке каждого отсчёта — тексель,
 * свет и цвет. На плате (ROOMTEST 256×192, 28.11.2026) растеризация — 70,3 мс на кадр против 14,5
 * без SSAA. Пользователь выбрал «цвет раз на точку» — так же устроено MSAA видеокарт:
 *   - рёбра считаются для всех четырёх отсчётов сразу (четыре набора ms_edges_t, по строкам
 *     вместе): у каждого отсчёта на строке свой отрезок [lo, hi]; объединение [L, H] — точки, где
 *     треугольник задевает хоть один отсчёт, пересечение [IL, IH] — точки, где все четыре;
 *   - цвет точки один: u, v, свет и туман — в центре точки (8, 8), как без SSAA, тексель
 *     выбирается один раз. Глубина у каждого отсчёта своя: z в центре плюс постоянная поправка
 *     отсчёта (z = znear/z линейна на экране), сравнение — у каждого отдельно, как прежде;
 *   - покрытые отсчёты получают этот цвет, свёртка (resolve_aa) усредняет четыре отсчёта точки:
 *     края сглажены, как прежде, а внутри треугольника все четыре отсчёта одного цвета — текстура
 *     не усредняется по четырём местам точки (чуть резче, чем у прежнего SSAA);
 *   - строка [L, H] идёт кусками перспективы, как в raster_tex_fast. В середине строки [IL, IH]
 *     покрыты все четыре отсчёта; у крайних точек (отсчёты точки ближе 1 точки друг к другу, так
 *     что крайних — не больше пары с каждой стороны) маска покрытия считается по отрезкам
 *     отсчётов прямо в цикле точек. Куски, прошедшие проверки, — циклом ms_run, остальные —
 *     осторожным ms_run_safe с проверками на каждой точке. У крайней точки центр может лежать вне
 *     треугольника: u и v там продолжены за край (и зажимаются в текстуру в ms_run_safe).
 *     Первый вариант (прошивка 42 в работе) резал строку на края и середину отдельными кусками:
 *     у мелких треугольников комнаты это втрое больше делений перспективы и почти треть точек в
 *     осторожном цикле — в модели rvsim медленнее на ~20 %. */
typedef struct ms_edges {
    int mode;                      /* 1 — два ребра (tex_two), 2 — три в 32 битах, 3 — tex_span */
    int first, last;               /* строки, где у этого отсчёта могут быть точки */
    int32_t q0, q1, q2;            /* то, что меняется по строкам (как в raster_tex_fast) */
    uint32_t r0, r1, r2;
    tex_two_t tw;
    tex_edge32_t e32[3];
    tex_edge_t edge[3];
} ms_edges_t;

/* Рёбра отсчёта (ox, oy) для строк ya…yb — тот же выбор пути, что в raster_tex_fast. */
static FTC3D_HOT void ms_setup(const ftc3d_tri_t *t, int64_t area, int ox, int oy, int ya, int yb, ms_edges_t *m)
{
    m->first=ya;m->last=yb;
    if (area>0&&tex_two_setup(t,ox,oy,ya,yb,&m->tw)) {
        m->mode=1;m->first=m->tw.first;m->last=m->tw.last;
        if (m->first<=m->last) {m->q0=m->tw.lng.q;m->r0=m->tw.lng.rem;m->q1=m->tw.sh.q;m->r1=m->tw.sh.rem;}
        return;
    }
    int narrow=tex_edges32_direct(t,ox,oy,ya,yb-ya+1,m->e32);
    if (!narrow) {tex_edges(t,ox,oy,ya,m->edge);narrow=tex_edges32(m->edge,yb-ya+1,m->e32);}
    if (narrow) {
        m->mode=2;
        m->q0=m->e32[0].q;m->q1=m->e32[1].q;m->q2=m->e32[2].q;
        m->r0=m->e32[0].rem;m->r1=m->e32[1].rem;m->r2=m->e32[2].rem;
    } else
        m->mode=3;
}

/* Отрезок отсчёта на строке y: 1 и [lo, hi] — точки есть. Звать подряд по строкам first…last
   (состояние рёбер шагает на строку), вне их — 0, состояние не трогается. */
static inline __attribute__((always_inline)) int ms_row(ms_edges_t *m, int y, int w, int *lo, int *hi)
{
    if (y<m->first||y>m->last) return 0;
    int32_t lo_=0,hi_=w-1;
    if (m->mode==1) {
        FAST_TWO_ROW(m->tw,m->q0,m->r0,m->q1,m->r1,y,lo_,hi_);
    } else if (m->mode==2) {
        FAST_EDGE(m->q0,m->r0,m->e32[0],lo_,hi_);FAST_EDGE(m->q1,m->r1,m->e32[1],lo_,hi_);FAST_EDGE(m->q2,m->r2,m->e32[2],lo_,hi_);
    } else {
        int l,h;
        if (!tex_span(m->edge,w,&l,&h)) return 0;
        lo_=l;hi_=h;
    }
    *lo=lo_;*hi=hi_;
    return lo_<=hi_;
}

/* Цвет точки RGB565 из текселя e (палитра fast_pal) и K куска; i — номер точки в куске (для редкого
   текселя UNLIT/NO_FOG, см. fast_run). */
#define MS_COLOR(Q, E, I, KR, KG, KB, RND, OUT) do { \
        if (__builtin_expect(((E)>>25)!=0,0)) { \
            uint32_t kr_,kg_,kb_; FAST_RARE(Q,E,I,kr_,kg_,kb_); \
            uint32_t wr_=((((E)>>16)&255u)*kr_+(RND))>>FAST_KSHIFT, wg_=((((E)>>8)&255u)*kg_+(RND))>>FAST_KSHIFT, wb_=(((E)&255u)*kb_+(RND))>>FAST_KSHIFT; \
            if (wr_>FAST_QN-1u) wr_=FAST_QN-1u; \
            if (wg_>FAST_QN-1u) wg_=FAST_QN-1u; \
            if (wb_>FAST_QN-1u) wb_=FAST_QN-1u; \
            (OUT)=(uint16_t)((Q)->qr[wr_]|(Q)->qr[FAST_QN+wg_]|(Q)->qr[2*FAST_QN+wb_]); \
        } else { \
            (OUT)=(uint16_t)((Q)->qr[((((E)>>16)&255u)*(KR)+(RND))>>FAST_KSHIFT]|(Q)->qr[FAST_QN+(((((E)>>8)&255u)*(KG)+(RND))>>FAST_KSHIFT)]| \
                             (Q)->qr[2*FAST_QN+((((E)&255u)*(KB)+(RND))>>FAST_KSHIFT)]); \
        } \
    } while (0)

/* Отсчёт s точки: z (уже с поколением) ближе того, что в буфере (или равен и треугольник раньше в
   порядке подачи) — бит s маски */
#define MS_TEST(S, Z) ((Z)>zp[S] || (ordered && (Z)==zp[S] && primitive<op[S]))

/* Кусок строки, прошедший проверки (z, u, v, ступень — как у fast_run). at — номер первого отсчёта
   первой точки (4 · точка), x — сама точка. В середине строки [cov_il, cov_ih] покрыты все четыре
   отсчёта; у крайних точек (не больше пары с каждой стороны) маска покрытия — по отрезкам
   отсчётов. Сначала глубина отсчётов: если все закрыты — тексель не нужен (треугольники идут от
   ближних к дальним, и так отсекается много). Возвращает z в центре после куска. */
static inline __attribute__((always_inline)) float ms_run(const fast_seg_t *q, uint32_t at, int n, int x, const int ordered, const uint32_t rnd)
{
    uint32_t *zp=q->zb+at; uint16_t *pp=q->pix+at, *op=q->owner+at;
    const uint32_t *pal=q->pal; const uint8_t *tex=q->tex;
    const uint32_t tw=q->tex_width, primitive=q->primitive, zbase=q->zbase;
    float az=q->az*FTC3D_K(16777216.0f); const float dz=q->dz*FTC3D_K(16777216.0f);
    const float o0=q->off24[0], o1=q->off24[1], o2=q->off24[2], o3=q->off24[3];
    int32_t U=q->U, V=q->V; const int32_t dU=q->dU, dV=q->dV;
    uint32_t Kr=q->Kr, Kg=q->Kg, Kb=q->Kb; const int32_t dKr=q->dKr, dKg=q->dKg, dKb=q->dKb;
    const int il=q->cov_il, ih=q->cov_ih;
    uint16_t *const end=pp+4*n;
    for (;pp<end;zp+=4,pp+=4,op+=4,x++) {
        uint32_t cov=15u, ui=(uint32_t)(U>>16), vi=(uint32_t)(V>>16);
        if (__builtin_expect(x<il || x>ih,0)) {
            /* крайняя точка: маска покрытия; центр может быть за краем треугольника — u и v,
               продолженные туда, зажимаются в текстуру (проверка куска их не охватывает) */
            const int *lo=q->cov_lo, *hi=q->cov_hi;
            cov=(uint32_t)(x>=lo[0]&&x<=hi[0])|(uint32_t)(x>=lo[1]&&x<=hi[1])<<1|
                (uint32_t)(x>=lo[2]&&x<=hi[2])<<2|(uint32_t)(x>=lo[3]&&x<=hi[3])<<3;
            if (ui>q->tex_right) ui=U<0?0:q->tex_right;
            if (vi>q->tex_bottom) vi=V<0?0:q->tex_bottom;
        }
        const uint32_t z0=(uint32_t)(az+o0)+zbase, z1=(uint32_t)(az+o1)+zbase;
        const uint32_t z2=(uint32_t)(az+o2)+zbase, z3=(uint32_t)(az+o3)+zbase;
        const uint32_t m=cov&((uint32_t)MS_TEST(0,z0)|(uint32_t)MS_TEST(1,z1)<<1|(uint32_t)MS_TEST(2,z2)<<2|(uint32_t)MS_TEST(3,z3)<<3);
        if (__builtin_expect(m!=0,1)) {
            const uint32_t e=pal[tex[vi*tw+ui]];
            if (__builtin_expect((e&FAST_OPAQUE)!=0,1)) {
                uint16_t c;
                MS_COLOR(q,e,(int)(n-(end-pp)/4),Kr,Kg,Kb,rnd,c);
                if (m&1u) {zp[0]=z0;if (ordered) op[0]=(uint16_t)primitive;pp[0]=c;}
                if (m&2u) {zp[1]=z1;if (ordered) op[1]=(uint16_t)primitive;pp[1]=c;}
                if (m&4u) {zp[2]=z2;if (ordered) op[2]=(uint16_t)primitive;pp[2]=c;}
                if (m&8u) {zp[3]=z3;if (ordered) op[3]=(uint16_t)primitive;pp[3]=c;}
            }
        }
        az+=dz;U+=dU;V+=dV;Kr+=(uint32_t)dKr;Kg+=(uint32_t)dKg;Kb+=(uint32_t)dKb;
    }
    return az*FTC3D_K(1.0f/16777216.0f);
}
static FTC3D_HOT __attribute__((noinline)) float ms_run_o(const fast_seg_t *q, uint32_t at, int n, int x) { return ms_run(q, at, n, x, 1, 0); }
static FTC3D_HOT __attribute__((noinline)) float ms_run_u(const fast_seg_t *q, uint32_t at, int n, int x) { return ms_run(q, at, n, x, 0, 0); }
static FTC3D_HOT __attribute__((noinline)) float ms_run_or(const fast_seg_t *q, uint32_t at, int n, int x) { return ms_run(q, at, n, x, 1, FAST_RND); }
static FTC3D_HOT __attribute__((noinline)) float ms_run_ur(const fast_seg_t *q, uint32_t at, int n, int x) { return ms_run(q, at, n, x, 0, FAST_RND); }

/* Кусок, не прошедший проверок: x — первая точка куска; покрытие — как в ms_run. Проверки на
   каждой точке, как в fast_run_safe: z > 0 у отсчёта, u и v зажаты в текстуру (у крайней точки
   центр может быть вне треугольника), ступень обрезана по таблице. */
static __attribute__((noinline)) float ms_run_safe(const fast_seg_t *q, uint32_t at, int n, int ordered, int x)
{
    const int *const lo=q->cov_lo, *const hi=q->cov_hi;
    const uint32_t wmax=FAST_QN-1, primitive=q->primitive;
    float az=q->az; const float dz=q->dz;
    int32_t U=q->U, V=q->V; const int32_t dU=q->dU, dV=q->dV;
    uint32_t Kr=q->Kr, Kg=q->Kg, Kb=q->Kb; const int32_t dKr=q->dKr, dKg=q->dKg, dKb=q->dKb;
    for (int i=0;i<n;i++,at+=4u,x++) {
        uint32_t *zp=q->zb+at; uint16_t *op=q->owner+at;
        uint32_t m=0, zs[4];
        for (int s=0;s<4;s++) {
            const float a=az+q->offz[s];
            if (x<lo[s] || x>hi[s] || !(a>0)) continue;
            uint32_t z=(uint32_t)(fast_fmin(a,1.0f)*16777216.0f);
            z+=(z==0);
            z+=q->zbase;
            zs[s]=z;
            if (MS_TEST(s,z)) m|=1u<<s;
        }
        if (m) {
            uint32_t ui=(uint32_t)(U>>16), vi=(uint32_t)(V>>16);
            if (ui>q->tex_right) ui=U<0?0:q->tex_right;
            if (vi>q->tex_bottom) vi=V<0?0:q->tex_bottom;
            const uint32_t e=q->pal[q->tex[vi*q->tex_width+ui]];
            if (e&FAST_OPAQUE) {
                uint32_t kr=(int32_t)Kr<0?0:Kr,kg=(int32_t)Kg<0?0:Kg,kb=(int32_t)Kb<0?0:Kb;
                if (e&(FAST_UNLIT|FAST_NOFOG)) FAST_RARE(q,e,i,kr,kg,kb);
                uint32_t wr=(((e>>16)&255u)*kr+q->kr_round)>>FAST_KSHIFT;
                uint32_t wg=(((e>>8)&255u)*kg+q->kr_round)>>FAST_KSHIFT;
                uint32_t wb=((e&255u)*kb+q->kr_round)>>FAST_KSHIFT;
                if (wr>wmax) wr=wmax;
                if (wg>wmax) wg=wmax;
                if (wb>wmax) wb=wmax;
                const uint16_t c=(uint16_t)(q->qr[wr]|q->qg[wg]|q->qb[wb]);
                for (int s=0;s<4;s++)
                    if (m&(1u<<s)) {zp[s]=zs[s];if (ordered) op[s]=(uint16_t)primitive;q->pix[at+(uint32_t)s]=c;}
            }
        }
        az+=dz;U+=dU;V+=dV;Kr+=(uint32_t)dKr;Kg+=(uint32_t)dKg;Kb+=(uint32_t)dKb;
    }
    return az;
}

/* Строка заведомо закрыта: все 4 · count отсчётов в z-буфере уже ближе, чем самый ближний отсчёт
   строки (z в центре — от z до z + step · (count − 1), отсчёты — не дальше offmax от центра). */
static FTC3D_HOT int ms_hidden(const uint32_t *depth, int count, float z, float step, float offmax, uint32_t zbase)
{
    const int nz=4*count;
    if (count<2 || depth[0]<zbase || depth[nz-1]<zbase) return 0;
    const uint32_t upper=tex_depth_upper(z+offmax,step,count-1)+zbase;
    for (int i=0;i<nz;i++) if (depth[i]<=upper) return 0;
#ifdef FTC3D_PROBE
    ftc3d_hidden_spans++;ftc3d_hidden_samples+=(unsigned)nz;
#endif
    return 1;
}

static FTC3D_HOT __attribute__((noinline)) void raster_tex_ms(ftc3d_t *g, const ftc3d_tri_t *t, int ys, int rows,
                       uint16_t *pix, const ftc_bus_t *bus, uint32_t primitive, int ordered)
{
    /* Плоскости атрибутов — как в raster_tex_fast */
    float dx1=(float)(t->x[1]-t->x[0]), dx2=(float)(t->x[2]-t->x[0]);
    float dy1=(float)(t->y[1]-t->y[0]), dy2=(float)(t->y[2]-t->y[0]);
    int64_t area=(int64_t)(t->x[1]-t->x[0])*(t->y[2]-t->y[0])-
                 (int64_t)(t->x[2]-t->x[0])*(t->y[1]-t->y[0]);
    float inv=FTC3D_K(FTC3D_K(1.0f))/(area>=-0x7fffffffLL && area<=0x7fffffffLL?(float)(int32_t)area:(float)area), gx[6], gy[6], base[6];
    for (int k=0;k<6;k++) {
        const float *a=k ? t->attr[k-1] : t->iz;
        base[k]=a[0];
        gx[k]=((a[1]-a[0])*dy2-(a[2]-a[0])*dy1)*inv;
        gy[k]=((a[2]-a[0])*dx1-(a[1]-a[0])*dx2)*inv;
    }
    const int w=(int)g->w;
    const float znear=g->znear, fog_far=g->fog_far;
    const int fog_on=(g->material&1)!=0, smooth=(g->material&2)!=0;
    const float inv_fog=fog_on?FTC3D_K(FTC3D_K(1.0f))/(g->fog_far-g->fog_near):0;
    const float S=g->color_steps>0?g->color_steps:FTC3D_K(FTC3D_K(255.0f));
    fast_seg_t q;
    fast_end_t ends[2];
    q.s=&ends[0];q.e=&ends[1];
    q.zb=g->zb;q.owner=g->owner;q.pix=pix;q.pal=g->fast_pal;q.tex=g->texture;q.zbase=g->zbase;
    q.qr=g->fast_q565[0];q.qg=g->fast_q565[1];q.qb=g->fast_q565[2];
    q.tex_width=g->tex_w;q.tex_right=g->tex_w-1;q.tex_bottom=g->tex_h-1;
    q.wmax=(uint32_t)g->fast_wmax;q.kr_round=g->color_steps>0?0u:1u<<(FAST_KSHIFT-1);q.primitive=primitive;
    q.ks=S/FTC3D_K(FTC3D_K(255.0f))*FTC3D_K((float)(1u<<FAST_KSHIFT));
    const int wfits=FTC3D_K(FTC3D_K(16.0f))*S+FTC3D_K(FTC3D_K(1.0f))<FTC3D_K((float)FAST_QN);
    const uint32_t kmax=(((uint32_t)FAST_QN-1u)<<FAST_KSHIFT)/255u-4096u;
    float (*const run_fn)(const fast_seg_t *, uint32_t, int, int)=q.kr_round?(ordered?ms_run_or:ms_run_ur):(ordered?ms_run_o:ms_run_u);
    const int32_t umax=(int32_t)(q.tex_right<<16|0xffffu), vmax=(int32_t)(q.tex_bottom<<16|0xffffu);
    const float UV=FTC3D_K(FTC3D_K(65536.0f));
    /* Поправки z отсчётов к z в центре: смещение отсчёта от (8, 8), в 1/16 точки, на градиент */
    float offmin=0, offmax=0;
    for (int s=0;s<4;s++) {
        const float o=gx[0]*(float)(AA_X[s]-8)+gy[0]*(float)(AA_Y[s]-8);
        q.offz[s]=o;q.off24[s]=o*FTC3D_K(16777216.0f);
        if (s==0||o<offmin) offmin=o;
        if (s==0||o>offmax) offmax=o;
    }
    int ya=t->y0>ys?t->y0:ys, yb=t->y1<ys+rows-1?t->y1:ys+rows-1;
    const uint32_t pump_mask=g->fast_pump_mask;
    ms_edges_t me[4];
    int y0=yb+1, y1=ya-1;
    for (int s=0;s<4;s++) {
        ms_setup(t,area,AA_X[s],AA_Y[s],ya,yb,&me[s]);
        if (me[s].first<=me[s].last) {
            if (me[s].first<y0) y0=me[s].first;
            if (me[s].last>y1) y1=me[s].last;
        }
    }
    for (int y=y0;y<=y1;y++) {
        int *const lo=q.cov_lo, *const hi=q.cov_hi;
        int L=w,H=-1,IL=0,IH=w-1;
        for (int s=0;s<4;s++) {
            if (ms_row(&me[s],y,w,&lo[s],&hi[s])) {
                if (lo[s]<L) L=lo[s];
                if (hi[s]>H) H=hi[s];
                if (lo[s]>IL) IL=lo[s];
                if (hi[s]<IH) IH=hi[s];
            } else {
                lo[s]=1;hi[s]=0;          /* пусто */
                IL=w;IH=-1;               /* все четыре здесь не покрыты нигде */
            }
        }
        if (L>H) continue;
        q.cov_il=IL;q.cov_ih=IH;
        if (bus->pump && !((uint32_t)y&pump_mask)) bus->pump(bus->ctx);
        const float px=(float)(16*L+8-t->x[0]),py=(float)(16*y+8-t->y[0]);
        const float first_z=base[0]+gx[0]*px+gy[0]*py;
        const uint32_t row=(uint32_t)((y-ys)*w);
        if (ms_hidden(q.zb+((row+(uint32_t)L)<<2),H-L+1,first_z,gx[0]*FTC3D_K(16.0f),offmax,q.zbase)) continue;
        float az=first_z,au=base[1]+gx[1]*px+gy[1]*py,av=base[2]+gx[2]*px+gy[2]*py;
        float ar=base[3]+gx[3]*px+gy[3]*py,ag=base[4]+gx[4]*px+gy[4]*py,ab=base[5]+gx[5]*px+gy[5]*py;
        const float dz=gx[0]*FTC3D_K(16.0f),du=gx[1]*FTC3D_K(16.0f),dv=gx[2]*FTC3D_K(16.0f),dr=gx[3]*FTC3D_K(16.0f),dg=gx[4]*FTC3D_K(16.0f),db=gx[5]*FTC3D_K(16.0f);
#define MS_AT(P, Z, A_U, A_V, A_R, A_G, A_B) do { \
            const float iz_=FTC3D_K(FTC3D_K(1.0f))/(Z); \
            const float r_=fast_fmax(FTC3D_K(0.0f),fast_fmin(FTC3D_K(16.0f),(A_R)*iz_)); \
            const float g_=fast_fmax(FTC3D_K(0.0f),fast_fmin(FTC3D_K(16.0f),(A_G)*iz_)); \
            const float b_=fast_fmax(FTC3D_K(0.0f),fast_fmin(FTC3D_K(16.0f),(A_B)*iz_)); \
            float f_=FTC3D_K(FTC3D_K(1.0f)); \
            if (fog_on) { f_=fast_fmax(FTC3D_K(0.0f),fast_fmin(FTC3D_K(1.0f),(fog_far-znear*iz_)*inv_fog)); if (smooth) f_=f_*f_*(FTC3D_K(3.0f)-FTC3D_K(2.0f)*f_); } \
            (P)->u=(A_U)*iz_*UV; (P)->v=(A_V)*iz_*UV; (P)->r=r_; (P)->g=g_; (P)->b=b_; (P)->f=f_; \
            const float fk_=f_*q.ks; \
            (P)->kr=r_*fk_; (P)->kg=g_*fk_; (P)->kb=b_*fk_; } while (0)
        int have_start=0;
        for (int x=L;x<=H;) {
            int n=H-x+1;if(n>FAST_SEG)n=FAST_SEG;
            float azE=az+dz*(float)n;
            while (n>2) {
                const float m=az<azE?az:azE, dd=azE-az;
                if (!(m>0) || (dd<0?-dd:dd)<=FTC3D_K(FTC3D_K(0.03f))*m) break;
                n=(n+1)>>1;
                azE=az+dz*(float)n;
            }
            const float fn=(float)n, azL=az+dz*(fn-FTC3D_K(1.0f));
            const float auE=au+du*fn, avE=av+dv*fn, arE=ar+dr*fn, agE=ag+dg*fn, abE=ab+db*fn;
            if (!(az>0) && !(azL>0)) {
                /* z в центре ≤ 0 во всём куске (за горизонтом) — как в raster_tex_fast: не рисуется */
                for (int i=0;i<n;i++) az+=dz;
                au=auE;av=avE;ar=arE;ag=agE;ab=abE;
                have_start=0;x+=n;continue;
            }
            if (!have_start) {
                const float zs=az>0?az:azL;
                MS_AT(q.s, zs, au, av, ar, ag, ab);
            }
            int span=n;
            if (azE>0) {
                MS_AT(q.e, azE, auE, avE, arE, agE, abE);
            } else {
                const float fl=fn-FTC3D_K(1.0f), zl=azL>0?azL:az;
                MS_AT(q.e, zl, au+du*fl, av+dv*fl, ar+dr*fl, ag+dg*fl, ab+db*fl);
                span=n>1?n-1:1;
            }
            q.rn=fast_rcp[span];
            const int32_t U=(int32_t)q.s->u, dU=(int32_t)((q.e->u-q.s->u)*q.rn);
            const int32_t V=(int32_t)q.s->v, dV=(int32_t)((q.e->v-q.s->v)*q.rn);
            q.az=az;q.dz=dz;q.U=U;q.dU=dU;q.V=V;q.dV=dV;
            q.Kr=(uint32_t)q.s->kr;q.Kg=(uint32_t)q.s->kg;q.Kb=(uint32_t)q.s->kb;
            q.dKr=(int32_t)((q.e->kr-q.s->kr)*q.rn);q.dKg=(int32_t)((q.e->kg-q.s->kg)*q.rn);q.dKb=(int32_t)((q.e->kb-q.s->kb)*q.rn);
            const uint32_t at=(row+(uint32_t)x)<<2;
            {
                int kfits=wfits;
                if (!kfits) {
                    const uint32_t KrL=q.Kr+(uint32_t)q.dKr*(uint32_t)(n-1), KgL=q.Kg+(uint32_t)q.dKg*(uint32_t)(n-1), KbL=q.Kb+(uint32_t)q.dKb*(uint32_t)(n-1);
                    kfits=q.Kr<kmax && q.Kg<kmax && q.Kb<kmax && KrL<kmax && KgL<kmax && KbL<kmax;
                }
                /* u и v — только на точках середины [IL, IH] этого куска (u, v линейны): крайние ms_run
                   зажимает в текстуру сама, у них центр бывает за краем треугольника */
                const int ia=(x>IL?x:IL)-x, ib=(x+n-1<IH?x+n-1:IH)-x;
                int uv=1;
                if (ia<=ib) {
                    const int32_t Ua=U+dU*ia, Ub=U+dU*ib, Va=V+dV*ia, Vb=V+dV*ib;
                    uv=(uint32_t)Ua<=(uint32_t)umax && (uint32_t)Ub<=(uint32_t)umax &&
                       (uint32_t)Va<=(uint32_t)vmax && (uint32_t)Vb<=(uint32_t)vmax;
                }
                /* z каждого отсчёта — внутри (0, 1) с запасом на концах куска (z линейна) */
                const int ok=az+offmin>=FAST_Z_MIN && azL+offmin>=FAST_Z_MIN && az+offmax<=FAST_Z_MAX && azL+offmax<=FAST_Z_MAX &&
                   kfits && uv;
                az=ok?run_fn(&q,at,n,x):ms_run_safe(&q,at,n,ordered,x);
            }
            au=auE;av=avE;ar=arE;ag=agE;ab=abE;
            if (azE>0 && span==n) {fast_end_t *t_=q.s;q.s=q.e;q.e=t_;have_start=1;} else have_start=0;
            x+=n;
        }
#undef MS_AT
    }
}
#undef MS_TEST
#undef MS_COLOR

/* Front-to-back ordering reduces expensive shading of hidden texels. Stable
   radix sorting is bounded; original primitive IDs preserve first-wins Z ties.
   Mixed legacy/textured frames retain their original submission order. */
static FTC3D_HOT int order_textured(ftc3d_t *g)
{
#ifdef FTC3D_PROBE
    if (ftc3d_disable_order) return 0;
#endif
    for (uint32_t i=0;i<g->ntris;i++) if (!g->tris[i].pad) return 0;
    for (uint32_t i=0;i<g->ntris;i++) {
        float z=g->tris[i].iz[0]+g->tris[i].iz[1]+g->tris[i].iz[2];
        uint32_t bits;memcpy(&bits,&z,4);g->sort_key[i]=~bits;g->order[i]=(uint16_t)i;
    }
    /* Четыре прохода меняют массивы местами чётное число раз: итог — снова в order, копия не нужна */
    uint16_t *from=g->order,*to=g->sort_tmp;
    for (unsigned shift=0;shift<32;shift+=8) {
        uint32_t counts[256]={0},total=0;
        for (uint32_t i=0;i<g->ntris;i++) counts[(g->sort_key[from[i]]>>shift)&255]++;
        for (unsigned i=0;i<256;i++) {uint32_t n=counts[i];counts[i]=total;total+=n;}
        for (uint32_t i=0;i<g->ntris;i++) {uint16_t id=from[i];to[counts[(g->sort_key[id]>>shift)&255]++]=id;}
        uint16_t *swap=from;from=to;to=swap;
    }
    return 1;
}

/* Замер на плате (прошивка 26). Программа пишет FTC3D_DIAG_RESET по FTC3D_DIAG_ADDR: суммы
   обнуляются, метка становится FTC3D_DIAG_RUN. Дальше после каждого RENDER за меткой — 15 слов:
   число RENDER; мкс всего, подготовки (сортировка, таблицы), очистки полос, растеризации,
   ожидания передачи прошлой полосы, хвоста; простоя шины без места в очереди ПЛИС и чтения из
   ПЛИС (за всё время, не только в RENDER); мкс и число TEXMESH; треугольников; кусков чтения,
   опросов готовности чтения, частота слов чтения, Гц (с прошивки 27); с прошивки 28 — по
   вариантам работы с памятью (render_variant) v = 0…7 слова 16 + 4v…: число RENDER, мкс всего,
   очистки, растеризации. Без метки — ни слова: чужую память RAM_G сопроцессор не трогает. */
static void ftc3d_diag(ftc_t *c, uint32_t total, uint32_t prep, uint32_t clear, uint32_t raster,
                       uint32_t wait, uint32_t tail, uint32_t var)
{
    ftc3d_t *g = &c->g3d;
    uint32_t magic = 0;
    c->bus.rd(c->bus.ctx, FTC3D_DIAG_ADDR, &magic, 1);
    uint32_t link[5] = {0};   /* room, read мкс; кусков чтения; опросов готовности; частота данных */
    if (c->bus.link_us)
        c->bus.link_us(c->bus.ctx, link);
    const uint32_t room = link[0], read = link[1];
    if (magic == FTC3D_DIAG_RESET) {
        memset(g->diag, 0, sizeof g->diag);
        g->diag_texmesh_us = g->diag_texmesh_n = 0;
        g->diag_room0 = room;
        g->diag_read0 = read;
        g->diag_chunks0 = link[2];
        g->diag_snaps0 = link[3];
        /* просьба перебора вариантов: 0x3D1A60nn, nn = 1…8; иначе — обычный вариант */
        uint32_t mode = 0;
        c->bus.rd(c->bus.ctx, FTC3D_DIAG_MODE, &mode, 1);
        g->var_n = (mode & ~0xFFu) == FTC3D_DIAG_RESET && (mode & 0xFFu) <= FTC3D_VARIANTS ? mode & 0xFFu : 0;
        g->var_i = 0;
        g->diag[0] = FTC3D_DIAG_RUN;
        c->bus.wr(c->bus.ctx, FTC3D_DIAG_ADDR, g->diag, 1);
        return;
    }
    if (magic != FTC3D_DIAG_RUN)
        return;
    uint32_t *d = g->diag;
    d[0] = FTC3D_DIAG_RUN;
    d[1]++; d[2] += total; d[3] += prep; d[4] += clear; d[5] += raster; d[6] += wait; d[7] += tail;
    d[8] = room - g->diag_room0; d[9] = read - g->diag_read0;
    d[10] = g->diag_texmesh_us; d[11] = g->diag_texmesh_n; d[12] += g->ntris;
    d[13] = link[2] - g->diag_chunks0; d[14] = link[3] - g->diag_snaps0; d[15] = link[4];
    uint32_t *const dv = d + 16 + 4 * (var % FTC3D_VARIANTS);
    dv[0]++; dv[1] += total; dv[2] += clear; dv[3] += raster;
    c->bus.wr(c->bus.ctx, FTC3D_DIAG_ADDR, d, FTC3D_DIAG_WORDS);
}

/* Заливка n слов значением v, по 8 слов за проход. memset SDK BL616 (nuttx, без
   CONFIG_MEMSET_OPTSPEED) пишет по байту: полосы и z-буфер кадра — 512 КБ, и на плате это было
   11 мс из 59 мс RENDER (замер прошивки 26). Указатель выровнен на слово, n — любое. */
static FTC3D_HOT void fill32(uint32_t *p, uint32_t v, uint32_t n)
{
    uint32_t *const end8 = p + (n & ~7u);
    while (p < end8) {
        p[0] = v; p[1] = v; p[2] = v; p[3] = v; p[4] = v; p[5] = v; p[6] = v; p[7] = v;
        p += 8;
    }
    for (n &= 7u; n; n--)
        *p++ = v;
}

/* Размещение строки в кэше данных при записи — бит WA (3) регистра MHCR 0x7C1 ядра E907
   (руководство E906, 17.6.2; у BL616 — 16 КБ, 2 пути, строки по 32 байта). WA = 1 (так включает
   SDK): запись мимо кэша сперва читает всю строку из SRAM, а вытесненная изменённая строка
   пишется назад — на плате это ~110 тактов на строку. WA = 0: запись мимо кэша идёт прямо в
   память, строка не читается; попадания в кэш пишутся в кэш, как всегда, — данные согласованы
   при любом бите. На ПК — ничего; симулятор rvsim понимает тот же регистр. */
static inline void cache_wa(int on)
{
#if defined(__riscv)
    __asm__ volatile("fence" ::: "memory");
    if (on)
        __asm__ volatile("csrs 0x7c1, %0" ::"r"(8u) : "memory");
    else
        __asm__ volatile("csrc 0x7c1, %0" ::"r"(8u) : "memory");
#else
    (void)on;
#endif
}

/* Вариант работы с памятью для этого RENDER (прошивка 28): разряд 0 — очистка полос без
   размещения строк (WA = 0), разряд 1 — растеризация без размещения, разряд 2 — быстрый путь
   зовёт pump (передачу прошлой полосы) на каждой 4-й строке, а не на каждой. Обычно —
   FTC3D_VARIANT; замер на плате может перебирать варианты по кадрам: программа пишет просьбу
   по FTC3D_DIAG_MODE перед меткой сброса (ftc3d_diag), и кадр k идёт с вариантом k mod n.
   Прошивка 29: обычный — 7 (все три разряда). Замер прошивки 28 на плате (UNDERRUN, варианты
   по кадрам вперемешку): вариант 0 — RENDER 46,8 мс (очистка 4,1, растеризация 39,6), 7 — 40,3
   (1,5 и 35,5): очистка мимо кэша экономит 2,6 мс, растеризация мимо кэша — 3…3,5, pump реже —
   0,6…1. */
#ifndef FTC3D_VARIANT
#define FTC3D_VARIANT 7u
#endif
static uint32_t render_variant(ftc3d_t *g)
{
#ifdef FTC3D_PROBE
    if (ftc3d_variant >= 0)
        return (uint32_t)ftc3d_variant;
#endif
    if (g->var_n)
        return g->var_i++ % g->var_n;
    return FTC3D_VARIANT;
}

/* План полос (прошивка 43). Полоса — строки цели, которые считаются в один буфер и уходят в RAM_G
   одной посылкой. Область полос — строки [y0, y0 + h): сверху неполная полоса (остаток деления; её
   может не быть), дальше — обычные по lines строк, внизу — хвост: полосы растут снизу вверх от
   FTC3D_TAIL_MIN строк примерно в 1,4 раза, пока не дорастут до lines.
   Зачем хвост. Последняя полоса уходит в RAM_G, когда считать уже нечего: на плате (WALL-E 256×192,
   полоса 16 КБ) это 1,9 мс простоя на кадр. Короткая последняя полоса уходит быстро; каждая полоса
   хвоста меньше прошлой в 1,4 раза, потому что на плате строка уходит примерно за 0,7 времени своего
   счёта, — полоса считается примерно столько же, сколько уходит предыдущая. */
#define FTC3D_STRIPS_MAX 128u
#define FTC3D_TAIL_MIN 4u
#define FTC3D_TAIL_MAX 12u
typedef struct strip_plan {
    uint32_t y0;                   /* первая строка области полос */
    uint32_t n;                    /* полос всего */
    uint32_t top;                  /* строк в верхней неполной полосе; 0 — её нет */
    uint32_t lines;                /* строк в обычной полосе */
    uint32_t uni_end;              /* строк от y0 до хвоста */
    uint32_t first_tail;           /* номер первой полосы хвоста */
    uint32_t nt;                   /* полос в хвосте */
    uint8_t t[FTC3D_TAIL_MAX];     /* высоты полос хвоста снизу вверх: t[0] — последняя полоса */
} strip_plan_t;

static void strip_plan(strip_plan_t *p, uint32_t y0, uint32_t h, uint32_t lines, int tail)
{
    uint32_t sum = 0;
    p->y0 = y0;
    p->nt = 0;
    if (tail)
        for (uint32_t r = FTC3D_TAIL_MIN; r < lines && sum + r <= h && p->nt < FTC3D_TAIL_MAX;
             r += r * 2 / 5 ? r * 2 / 5 : 1u) {
            p->t[p->nt++] = (uint8_t)r;           /* r < 255: за 12 шагов от 4 — до 113 */
            sum += r;
        }
    const uint32_t rest = h - sum;
    p->lines = lines;
    p->top = rest % lines;
    p->uni_end = rest;
    p->first_tail = (p->top ? 1u : 0u) + rest / lines;
    p->n = p->first_tail + p->nt;
}

/* Номер полосы, где строка y (y0 ≤ y < y0 + h) */
static inline uint32_t strip_of(const strip_plan_t *p, uint32_t y)
{
    y -= p->y0;
    if (y < p->uni_end)
        return y < p->top ? 0u : (p->top ? 1u : 0u) + (y - p->top) / p->lines;
    uint32_t k = p->first_tail, at = p->uni_end;
    for (uint32_t i = p->nt; i-- > 0; k++) {
        at += p->t[i];
        if (y < at)
            return k;
    }
    return p->n - 1;
}

/* Списки треугольников по полосам (прошивка 36): номера подряд в sort_tmp, в порядке рисования,
   начало полосы s — start[s]. Обход полосы больше не смотрит на все треугольники. Не вошло — 0: тогда
   обход старым способом. Полосы — по плану p (прошивка 43: разной высоты; строки всех треугольников
   — внутри его области). */
static FTC3D_HOT int strip_lists(ftc3d_t *g, int ordered, uint32_t h, const strip_plan_t *p, uint16_t *start)
{
    const uint32_t nstrips = p->n;
    if (nstrips > FTC3D_STRIPS_MAX)
        return 0;
    uint32_t count[FTC3D_STRIPS_MAX + 1];
    memset(count, 0, (nstrips + 1) * sizeof count[0]);
    uint32_t total = 0;
    for (uint32_t i = 0; i < g->ntris; i++) {
        const ftc3d_tri_t *t = &g->tris[ordered ? g->order[i] : i];
        if (t->y1 < 0 || t->y0 >= (int)h)
            continue;
        const uint32_t s0 = strip_of(p, t->y0 < 0 ? 0u : (uint32_t)t->y0);
        const uint32_t s1 = strip_of(p, t->y1 >= (int)h ? h - 1u : (uint32_t)t->y1);
        for (uint32_t s = s0; s <= s1; s++)
            count[s]++;
        total += s1 - s0 + 1;
    }
    if (total > FTC3D_MAX_TRIS)
        return 0;
    uint32_t at = 0;
    for (uint32_t s = 0; s < nstrips; s++) {
        const uint32_t n = count[s];
        start[s] = (uint16_t)at;
        count[s] = at;
        at += n;
    }
    start[nstrips] = (uint16_t)at;
    for (uint32_t i = 0; i < g->ntris; i++) {
        const uint32_t id = ordered ? g->order[i] : i;
        const ftc3d_tri_t *t = &g->tris[id];
        if (t->y1 < 0 || t->y0 >= (int)h)
            continue;
        const uint32_t s0 = strip_of(p, t->y0 < 0 ? 0u : (uint32_t)t->y0);
        const uint32_t s1 = strip_of(p, t->y1 >= (int)h ? h - 1u : (uint32_t)t->y1);
        for (uint32_t s = s0; s <= s1; s++)
            g->sort_tmp[count[s]++] = (uint16_t)id;
    }
    return 1;
}

/* Строки фона [ya, yb) цели — в очередь посылок из буфера фона bgb (в нём bgrows строк цвета фона):
   одна посылка с повтором и, если строк не кратно bgrows, ещё одна на остаток */
static void bg_rows(ftc_t *c, const uint8_t *bgb, uint32_t addr, uint32_t row, uint32_t bgrows,
                    uint32_t ya, uint32_t yb)
{
    if (ya >= yb)
        return;
    const uint32_t r = yb - ya, full = r / bgrows, rem = r % bgrows;
    if (full)
        c->bus.wr_queue(c->bus.ctx, addr + ya * row, (const uint32_t *)bgb, bgrows * row / 4, full);
    if (rem)
        c->bus.wr_queue(c->bus.ctx, addr + (ya + full * bgrows) * row, (const uint32_t *)bgb, rem * row / 4, 1);
}

static FTC3D_HOT int render(ftc_t *c)
{
    ftc3d_t *g = &c->g3d;
    if (!g->w)
        return 0;
    uint32_t t0 = c->bus.ms ? c->bus.ms(c->bus.ctx) : 0;
    /* замер фаз (прошивка 26): мкс по шине, если она их даёт */
    uint32_t (*const us)(void *) = c->bus.us;
    void *const uctx = c->bus.ctx;
    const uint32_t u0 = us ? us(uctx) : 0;
    uint32_t u_clear = 0, u_raster = 0, u_wait = 0, u_tail = 0;
    const int ordered=order_textured(g);
    const uint32_t w = g->w, h = g->h, bytes = fmt_bytes(g->fmt), row = w * bytes;
    /* Полосы. Пока одна полоса уходит в RAM_G (DMA, запись без ожидания), следующая считается.
       С очередью посылок шины (wr_queue, прошивка 43) — три буфера по FTC3D_BUFQ байтов, строки
       фона отдельно и хвост мелких полос (см. ниже), если полоса выходит не меньше FTC3D_LINESQ
       строк; иначе — как прежде: два буфера по FTC3D_STRIP байтов, полосы по lines строк. */
    uint32_t lines = FTC3D_BUFQ / ((g->aa ? 8u : 2u) * w);   /* байтов буфера на точку: 2, у SSAA — 4 отсчёта по 2 */
    int qmode = c->bus.wr_queue && c->bus.wr_until && c->bus.wr_wait && lines >= FTC3D_LINESQ;
    int tail = 1, bgfirst = !g->aa;          /* у SSAA фон в цели — после свёртки отсчётов: полосой */
#ifdef FTC3D_PROBE
    if (ftc3d_strip_bufs == 2)
        qmode = 0;
    if (ftc3d_strip_notail)
        tail = 0;
    if (ftc3d_strip_nobg)
        bgfirst = 0;
#endif
    if (!qmode)
        lines = (FTC3D_STRIP / 2) / (g->aa ? 4 * w : w);
#ifdef FTC3D_PROBE
    if (ftc3d_strip_lines > 0 && (uint32_t)ftc3d_strip_lines < lines)
        lines = (uint32_t)ftc3d_strip_lines;
#endif
    if (lines > h)
        lines = h;
    uint32_t bg = pack_clear(g->fmt, g->clear);
    const uint16_t bg565 = rgb565((g->clear >> 16) & 0xFFu, (g->clear >> 8) & 0xFFu, g->clear & 0xFFu);
    /* без очереди: два буфера — пока одна полоса уходит (wr_async), другая считается; без
       wr_async — по очереди */
    const int async = c->bus.wr_async && c->bus.wr_wait;
    int pending = 0;
    /* Область полос — строки [ga, ge). С очередью — только строки, которые задевают треугольники
       (rows_lo…rows_hi, их копит add_tri): строки выше и ниже — чистый фон, он уходит в RAM_G из
       буфера фона первым, пока считаются полосы (WALL-E: 5 полос из 10 — только фон, а уходили они
       последними, когда считать уже нечего). Внизу области полосы мельче (хвост). */
    uint32_t ga = 0, ge = h;
    if (qmode && bgfirst) {
        if (g->rows_hi < g->rows_lo) {
            ga = ge = h;                         /* треугольников нет — вся цель — фон */
        } else {
            ga = (uint32_t)g->rows_lo;
            ge = (uint32_t)g->rows_hi + 1u;
        }
    }
    strip_plan_t plan;
    strip_plan(&plan, ga, ge - ga, lines, qmode && tail);
    /* Быстрый путь текстурированных треугольников, если кадр под него подходит (прошивка 25) */
    const int fast = fast_ok(g);
    if (fast)
        fast_tables(g);
    /* SSAA быстрого пути — с цветом раз на точку (прошивка 42, raster_tex_ms) */
#ifdef FTC3D_PROBE
    const int ssaa_ms = g->aa && !ftc3d_ssaa_per_sample;
#else
    const int ssaa_ms = g->aa != 0;
#endif
    const uint32_t var = render_variant(g);
    const int nwa_clear = (int)(var & 1u), nwa_raster = (int)((var >> 1) & 1u);
    g->fast_pump_mask = (var & 4u) ? 3u : 0u;
    /* Строки треугольников подряд, в порядке рисования: y0 — младшие 16 бит, y1 — старшие.
       Обход полосы читает отсюда 4 байта на треугольник, а не его запись (108 байтов, своя
       строка кэша на каждый): 670 треугольников на каждую из 8 полос вытесняли из кэша
       z-буфер и точки (прошивка 28). Ключи сортировки к этому времени уже не нужны. */
    uint32_t *const yr = g->sort_key;
    uint16_t strip_start[FTC3D_STRIPS_MAX + 1];
    const int listed = strip_lists(g, ordered, h, &plan, strip_start);
    if (!listed)
        for (uint32_t i = 0; i < g->ntris; i++) {
            const ftc3d_tri_t *t = &g->tris[ordered ? g->order[i] : i];
            yr[i] = (uint32_t)(uint16_t)t->y0 | (uint32_t)(uint16_t)t->y1 << 16;
        }
    const uint32_t u_prep = us ? us(uctx) - u0 : 0;
    uint32_t seq_buf[3] = {0, 0, 0};          /* очередь: номер посылки, которая последней брала буфер */
    if (qmode && (ga > 0 || ge < h)) {
        /* Буфер фона — в конце области pix: строк — сколько влезает в одну посылку ПЛИС (до 511
           слов), но не меньше одной (строка 1024 точек по 2 байта — 2048 байтов, весь буфер). */
        uint8_t *const bgb = g->pix[0] + 3u * FTC3D_BUFQ;
        uint32_t bgrows = 2044u / row;
        if (bgrows == 0)
            bgrows = 1;
        if (bytes == 2)
            fill32((uint32_t *)bgb, (uint32_t)(uint16_t)bg * 0x10001u, bgrows * row / 4);
        else
            fill32((uint32_t *)bgb, (uint32_t)(uint8_t)bg * 0x01010101u, bgrows * row / 4);
        bg_rows(c, bgb, g->addr, row, bgrows, 0, ga);
        bg_rows(c, bgb, g->addr, row, bgrows, ge, h);
        pending = 1;
    }
    uint32_t tail_i = plan.nt, rows = 0, kbuf = 0;
    for (uint32_t k = 0, ys = ga; ys < ge; k++, ys += rows) {
        const uint32_t yk = ys - ga;
        rows = yk < plan.top ? plan.top : yk < plan.uni_end ? plan.lines : plan.t[--tail_i];
        uint8_t *pix = g->pix[0] + kbuf * (qmode ? FTC3D_BUFQ : FTC3D_STRIP);
        uint32_t ua = us ? us(uctx) : 0;
        if (qmode && seq_buf[kbuf]) {
            c->bus.wr_until(c->bus.ctx, seq_buf[kbuf]);   /* буфер ещё уходит прошлой полосой */
            if (us) { const uint32_t ub = us(uctx); u_wait += ub - ua; ua = ub; }
        }
        /* Очистка словами (fill32): w кратно 4, так что точек всегда чётно, а байтов — кратно 4.
           owner не чистится (прошивка 28): он читается только при z, равном z-буферу, а в z
           каждой записи — поколение полосы (см. ниже), значит, равенство бывает только там, где
           эта полоса уже писала, и owner там записан вместе с z.
           z-буфер не чистится (прошивка 42): полоса берёт следующее поколение (FTC3D_ZGEN_SHIFT),
           и всё, что в буфере от прошлых полос, меньше любого её z — как будто там 0. Очистка
           z-буфера была 2/3 всей очистки: у SSAA на плате 7,0 мс на кадр 256×192 из 79,6.
           Поколения кончились (или буфер неизвестен) — буфер чистится целиком, счёт — с 1. */
        if (nwa_clear)
            cache_wa(0);
        if (++g->zgen > FTC3D_ZGEN_MAX) {
            fill32(g->zb, 0, FTC3D_STRIP / 2);
            g->zgen = 1;
        }
        g->zbase = g->zgen << FTC3D_ZGEN_SHIFT;
        if (g->aa) {
            fill32((uint32_t *)pix, (uint32_t)bg565 * 0x10001u, 2 * rows * w);   /* 4 · rows · w по 16 бит */
        } else {
            if (bytes == 2)
                fill32((uint32_t *)pix, (uint32_t)(uint16_t)bg * 0x10001u, rows * w / 2);
            else
                fill32((uint32_t *)pix, (uint32_t)(uint8_t)bg * 0x01010101u, rows * w / 4);
        }
        if (nwa_clear != nwa_raster)
            cache_wa(!nwa_raster);
        if (c->bus.pump)
            c->bus.pump(c->bus.ctx);                 /* прошлая полоса, пока растеризатор не начал */
        if (us) { const uint32_t ub = us(uctx); u_clear += ub - ua; ua = ub; }
        const uint32_t list_at = listed ? strip_start[k] : 0;
        const uint32_t list_n = listed ? strip_start[k + 1] - list_at : g->ntris;
        for (uint32_t i = 0; i < list_n; i++) {
            const uint32_t r = listed ? 0 : yr[i];
            if (listed || ((int16_t)(r >> 16) >= (int)ys && (int16_t)r < (int)(ys + rows))) {
                const uint32_t id = listed ? g->sort_tmp[list_at + i] : ordered ? g->order[i] : i;
                const ftc3d_tri_t *t = &g->tris[id];
                /* на почти пустых полосах растеризатор зовёт pump редко, и хвост досылался бы в wr_wait */
                if (c->bus.pump && !(i & 7u))
                    c->bus.pump(c->bus.ctx);
                if (t->pad && fast && ssaa_ms)
                    raster_tex_ms(g, t, (int)ys, (int)rows, (uint16_t *)pix, &c->bus,id,ordered);
                else if (t->pad && fast)
                    raster_tex_fast(g, t, (int)ys, (int)rows, (uint16_t *)pix, &c->bus,id,ordered);
                else if (t->pad)
                    raster_tex(g, t, (int)ys, (int)rows, pix, &c->bus,id,ordered);
                else if (g->aa)
                    raster_aa(g, t, (int)ys, (int)rows, (uint16_t *)pix, &c->bus);
                else
                    raster(g, t, (int)ys, (int)rows, pix, &c->bus);
            }
        }
        if (nwa_raster)
            cache_wa(1);                             /* остальное — как включил SDK */
        if (g->aa)
            resolve_aa(g, pix, (int)ys, (int)rows);
        if (us) { const uint32_t ub = us(uctx); u_raster += ub - ua; ua = ub; }
        if (qmode) {
            seq_buf[kbuf] = c->bus.wr_queue(c->bus.ctx, g->addr + ys * row, (const uint32_t *)pix, rows * row / 4, 1);
            if (us) { const uint32_t ub = us(uctx); u_wait += ub - ua; ua = ub; }
            pending = 1;
        } else if (async) {
            if (pending)
                c->bus.wr_wait(c->bus.ctx);          /* другой буфер свободен */
            if (us) { const uint32_t ub = us(uctx); u_wait += ub - ua; ua = ub; }
            c->bus.wr_async(c->bus.ctx, g->addr + ys * row, (const uint32_t *)pix, rows * row / 4);
            pending = 1;
        } else {
            c->bus.wr(c->bus.ctx, g->addr + ys * row, (const uint32_t *)pix, rows * row / 4);
        }
        kbuf = kbuf + 1 == (qmode ? 3u : 2u) ? 0 : kbuf + 1;
    }
    {
        const uint32_t ua = us ? us(uctx) : 0;
        if (pending)
            c->bus.wr_wait(c->bus.ctx);
        if (us) u_tail = us(uctx) - ua;
    }
    uint32_t ms = (c->bus.ms ? c->bus.ms(c->bus.ctx) : 0) - t0;
    g->last_tris = g->ntris;
    g->last_ms = ms > 0xFFFFu ? 0xFFFFu : ms;
    if (us)
        ftc3d_diag(c, us(uctx) - u0, u_prep, u_clear, u_raster, u_wait, u_tail, var);
    return 1;
}

/* --- команды ----------------------------------------------------------------------------------- */
FTC3D_HOT int ftc3d_exec(ftc_t *c)
{
#ifdef FTC3D_DIFFERENTIAL
    if(ftc3d_reference)return ftc3d_exec_reference(c);
#endif
    ftc3d_t *g = &c->g3d;
    const uint32_t *p = c->p;
    float n[12];
    switch (c->cmd) {
    case CMD_3D_TARGET: {
        uint32_t w = p[2] & 0xFFFFu, h = p[2] >> 16, fmt = p[1] & 0xFFu;
        if ((p[1] & ~0x1FFu) || !fmt_ok(fmt) || w < 4 || w > 1024 || (w & 3u) || h < 1 || h > 2048 ||
            (p[0] & 3u) || p[0] >= 0x300000u || p[0] + w * h * fmt_bytes(fmt) > 0x300000u)
            return 0;
        g->addr = p[0];
        g->fmt = fmt;
        g->aa = (p[1] >> 8) & 1u;
        g->w = w;
        g->h = h;
        g->ntris = g->dropped = 0;
        g->rows_lo = INT32_MAX;
        g->rows_hi = -1;
        return 1;
    }
    case CMD_3D_PROJECT:
        if ((int32_t)p[0] <= 0 || (int32_t)p[1] <= 0)
            return 0;
        g->focal = fx(p[0]);
        g->znear = fx(p[1]);
        return 1;
    case CMD_3D_IDENTITY:
        identity(g->m);
        return 1;
    case CMD_3D_TRANSLATE:
        identity(n);
        n[3] = fx(p[0]);
        n[7] = fx(p[1]);
        n[11] = fx(p[2]);
        mat_mul(g->m, n);
        return 1;
    case CMD_3D_ROTATE:
        rotate(g->m, p[0], p[1], p[2]);
        return 1;
    case CMD_3D_SCALE:
        identity(n);
        n[0] = fx(p[0]);
        n[5] = fx(p[1]);
        n[10] = fx(p[2]);
        mat_mul(g->m, n);
        return 1;
    case CMD_3D_PUSH:
        if (g->sp < FTC3D_STACK)
            memcpy(g->stack[g->sp++], g->m, sizeof g->m);
        return 1;
    case CMD_3D_POP:
        if (g->sp > 0)
            memcpy(g->m, g->stack[--g->sp], sizeof g->m);
        return 1;
    case CMD_3D_LIGHT:
        set_light(g, (float)(int16_t)p[0], (float)(int16_t)(p[0] >> 16), (float)(int16_t)p[1]);
        g->ambient = (p[1] >> 16) & 0xFFu;
        g->diffuse = p[1] >> 24;
        return 1;
    case CMD_3D_CLEAR:
        g->clear = p[0];
        g->ntris = g->dropped = 0;
        g->rows_lo = INT32_MAX;
        g->rows_hi = -1;
        return 1;
    case CMD_3D_MESH:
        return mesh(c);
    case CMD_3D_TEXTURE:
        return texture(c);
    case CMD_3D_TEXMESH: {
        const uint32_t t0 = c->bus.us ? c->bus.us(c->bus.ctx) : 0;
        const int ok = texmesh(c);
        if (c->bus.us) { g->diag_texmesh_us += c->bus.us(c->bus.ctx) - t0; g->diag_texmesh_n++; }
        return ok;
    }
    case CMD_3D_MATERIAL:
        if (g->ntris || (p[4] & ~0xff03u) || (int32_t)p[3] < 0 ||
            ((p[4] & 1u) && ((int32_t)p[0] < 0 || (int32_t)p[1] <= (int32_t)p[0]))) return 0;
        g->fog_near = fx(p[0]); g->fog_far = fx(p[1]);
        g->fog_color = p[2]; g->color_steps = fx(p[3]); g->material = p[4];
        return 1;
    case CMD_3D_RENDER:
        return render(c);
    case CMD_3D_INFO:
        ftc_result(c, 0, 0x3D000000u | ((uint32_t)FTC3D_VERSION << 16) | FTC3D_MAX_TRIS);
        ftc_result(c, 1, (g->last_tris & 0xFFFFu) | (g->last_ms << 16));
        return 1;
    default:
        return 0;
    }
}
