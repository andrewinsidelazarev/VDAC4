// Новый образ жёсткого диска. Описание — в pc_fat.h.
//
// ПРОСТОЕ УСТРОЙСТВО. На чистом диске каждый файл ложится подряд, кластер за кластером. Значит, вся таблица
// FAT определяется одним: какие кластеры — последние в своём файле. Помним их битами и пишем обе копии
// таблицы одним проходом в самом конце.
#include "pc_fat.h"
#include <string.h>

#define PART 63u                        // раздел начинается со второй дорожки, как у fdisk
#define ROOT_SECTORS 32u                // корень — 512 записей
#define MAX_DEPTH 4

typedef struct disk {                   // раздел FAT16
    const pc_blk_t *blk;
    uint32_t fat, root, data, fatsz, spc, clusters, total;
} disk_t;
static struct {
    disk_t s, d;
    uint32_t next;                      // следующий свободный кластер нового диска
    int files, failed;
    int (*progress)(void *, const char *);
    void *ctx;
    uint32_t fat_at;                    // какой сектор таблицы старого диска сейчас в fat_buf
    uint8_t  fat_buf[512], dir_buf[512], out_buf[512];
    uint8_t  last[8192];                // бит на кластер: он последний в файле
    uint8_t  cluster[32768];
} g;

static uint32_t rd16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v); wr16(p + 2, v >> 16); }
static int rd(const disk_t *d, uint32_t at, uint32_t n, uint8_t *b) { return d->blk->read(d->blk->ctx, at, n, b); }
static int wr(const disk_t *d, uint32_t at, uint32_t n, const uint8_t *b) { return d->blk->write(d->blk->ctx, at, n, b); }
static uint32_t sector_of(const disk_t *d, uint32_t cluster) { return d->data + (cluster - 2) * d->spc; }

// Старый диск: первый раздел, FAT16, секторы по 512. 0 — подходит; его загрузочный сектор — в boot.
static int open_source(disk_t *d, const pc_blk_t *blk, uint8_t *mbr, uint8_t *boot) {
    if (!blk || blk->read(blk->ctx, 0, 1, mbr) != 0 || mbr[510] != 0x55 || mbr[511] != 0xAA) return -1;
    const uint32_t part = rd32(mbr + 446 + 8);
    if (!part || part >= blk->sectors || blk->read(blk->ctx, part, 1, boot) != 0) return -1;
    if (rd16(boot + 11) != 512 || memcmp(boot + 54, "FAT16", 5) != 0 || !boot[13]) return -1;
    d->blk = blk;
    d->spc = boot[13];
    d->fatsz = rd16(boot + 22);
    d->fat = part + rd16(boot + 14);
    d->root = d->fat + boot[16] * d->fatsz;
    d->data = d->root + rd16(boot + 17) * 32 / 512;
    d->total = rd16(boot + 19) ? rd16(boot + 19) : rd32(boot + 32);
    d->clusters = (part + d->total - d->data) / d->spc;
    return d->spc * 512 > sizeof g.cluster ? -1 : 0;
}
static uint32_t next_cluster(uint32_t c) {                       // по таблице старого диска
    const uint32_t at = g.s.fat + c / 256;
    if (at != g.fat_at) { if (rd(&g.s, at, 1, g.fat_buf) != 0) { g.failed = 1; return 0xFFFF; } g.fat_at = at; }
    return rd16(g.fat_buf + c % 256 * 2);
}
static int is_cluster(uint32_t c) { return c >= 2 && c < g.s.clusters + 2; }

// Содержимое файла: кластеры старого диска склеиваются в кластеры нового. Возвращает первый кластер (0 — пусто).
static uint32_t copy_data(uint32_t from, uint32_t size) {
    static uint8_t in[32768];
    const uint32_t out_bytes = g.d.spc * 512, in_bytes = g.s.spc * 512;
    uint32_t first = 0, fill = 0, left = size;
    while (left && is_cluster(from) && !g.failed) {
        if (rd(&g.s, sector_of(&g.s, from), g.s.spc, in) != 0) { g.failed = 1; break; }
        uint32_t n = left < in_bytes ? left : in_bytes, at = 0;
        left -= n;
        while (n) {
            const uint32_t k = n < out_bytes - fill ? n : out_bytes - fill;
            memcpy(g.cluster + fill, in + at, k);
            fill += k; at += k; n -= k;
            if (fill == out_bytes || (!left && !n)) {
                if (g.next >= g.d.clusters + 2) { g.failed = 1; return 0; }
                memset(g.cluster + fill, 0, out_bytes - fill);
                if (wr(&g.d, sector_of(&g.d, g.next), g.d.spc, g.cluster) != 0) { g.failed = 1; return 0; }
                if (!first) first = g.next;
                g.next++; fill = 0;
            }
        }
        from = next_cluster(from);
    }
    if (left) g.failed = 1;                                      // цепочка кончилась раньше файла
    if (first) g.last[(g.next - 1) >> 3] |= (uint8_t)(1u << ((g.next - 1) & 7));
    return first;
}
static int is(const uint8_t *entry, const char *name11) { return memcmp(entry, name11, 11) == 0; }
// Что из корня нужно для загрузки DOS (FreeDOS и MS-DOS); порядок записей сохраняется — MS-DOS его требует.
static int wanted(const uint8_t *e) {
    static const char *const names[] = {"KERNEL  SYS", "COMMAND COM", "FDCONFIGSYS", "FDAUTO  BAT", "CONFIG  SYS", "AUTOEXECBAT",
                                        "IO      SYS", "MSDOS   SYS", "DRVSPACEBIN", "FREEDOS    ", "DOS        "};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (is(e, names[i])) return 1;
    return 0;
}
static void text_name(const uint8_t *e, char *t) {               // имя 8.3 для показа
    int n = 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++) t[n++] = (char)e[i];
    if (e[8] != ' ') { t[n++] = '.'; for (int i = 8; i < 11 && e[i] != ' '; i++) t[n++] = (char)e[i]; }
    t[n] = 0;
}

// Папка: from — её первый кластер на старом диске (0 — корень), to — сектор начала на новом, used — занято записей.
static void copy_dir(uint32_t from, uint32_t to, uint32_t used, uint32_t to_cluster, int depth) {
    const uint32_t room = depth ? g.d.spc * 16 : ROOT_SECTORS * 16;     // записей помещается
    uint32_t cluster = from, sector = from ? sector_of(&g.s, from) : g.s.root;
    uint32_t left = from ? g.s.spc : g.s.data - g.s.root;
    for (;;) {
        for (int i = 0; i < 16; i++) {
            uint8_t e[32];
            if (rd(&g.s, sector, 1, g.dir_buf) != 0) { g.failed = 1; return; }   // буфер один на все уровни: перечитываем
            memcpy(e, g.dir_buf + i * 32, 32);
            if (e[0] == 0) return;
            if (e[0] == 0xE5 || e[0] == '.' || e[11] == 0x0F || (e[11] & 0x08)) continue;      // стёртые, длинные имена, метка
            if (!depth && !wanted(e)) continue;
            char name[16];
            text_name(e, name);
            if (g.progress && g.progress(g.ctx, name) != 0) { g.failed = 2; return; }
            if (used >= room) { g.failed = 1; return; }
            const uint32_t old = rd16(e + 26);
            uint32_t start = 0;
            if (e[11] & 0x10) {
                if (depth + 1 >= MAX_DEPTH) continue;
                if (g.next >= g.d.clusters + 2) { g.failed = 1; return; }
                start = g.next++;
                g.last[start >> 3] |= (uint8_t)(1u << (start & 7));
                memset(g.cluster, 0, g.d.spc * 512);
                for (int k = 0; k < 2; k++) {                    // записи «.» и «..»
                    uint8_t *p = g.cluster + k * 32;
                    memset(p, ' ', 11); p[0] = '.'; if (k) p[1] = '.';
                    p[11] = 0x10; memcpy(p + 22, e + 22, 4);
                    wr16(p + 26, k ? to_cluster : start);
                }
                if (wr(&g.d, sector_of(&g.d, start), g.d.spc, g.cluster) != 0) { g.failed = 1; return; }
                copy_dir(old, sector_of(&g.d, start), 2, start, depth + 1);
            } else {
                start = copy_data(old, rd32(e + 28));
                g.files++;
            }
            if (g.failed) return;
            wr16(e + 26, start);
            const uint32_t at = to + used / 16;
            if (rd(&g.d, at, 1, g.out_buf) != 0) { g.failed = 1; return; }
            memcpy(g.out_buf + used % 16 * 32, e, 32);
            if (wr(&g.d, at, 1, g.out_buf) != 0) { g.failed = 1; return; }
            used++;
        }
        sector++;
        if (--left) continue;
        if (!from) return;
        cluster = next_cluster(cluster);
        if (!is_cluster(cluster) || g.failed) return;
        sector = sector_of(&g.s, cluster);
        left = g.s.spc;
    }
}

int pc_fat_create(const pc_blk_t *dst, const pc_blk_t *src, int (*progress)(void *, const char *), void *ctx) {
    static uint8_t mbr[512], boot[512];
    memset(&g, 0, sizeof g);
    g.progress = progress; g.ctx = ctx; g.fat_at = 0xFFFFFFFFu; g.next = 2;
    const int have = open_source(&g.s, src, mbr, boot) == 0;
    if (!have) {                                                 // загрузочного кода взять неоткуда
        memset(mbr, 0, sizeof mbr); memset(boot, 0, sizeof boot);
        memcpy(boot, "\xEB\x3C\x90" "VDAC4   ", 11);
    }
    // раздел и размеры
    disk_t *d = &g.d;
    d->blk = dst;
    const uint32_t cylinders = dst->sectors / 1008, count = cylinders * 1008 - PART;
    if (cylinders < 136 || cylinders > 1024) return PC_FAT_ERROR;       // меньше — не FAT16, больше — не увидит BIOS
    d->spc = 32;                                                 // 16 КБ: до 1 ГБ хватает
    for (d->fatsz = 1; ((count - 1 - ROOT_SECTORS - 2 * d->fatsz) / d->spc + 2) * 2 > d->fatsz * 512; ) d->fatsz++;
    d->fat = PART + 1;
    d->root = d->fat + 2 * d->fatsz;
    d->data = d->root + ROOT_SECTORS;
    d->clusters = (PART + count - d->data) / d->spc;
    memset(mbr + 446, 0, 64);
    uint8_t *p = mbr + 446;
    p[0] = 0x80; p[1] = 1; p[2] = 1; p[3] = 0; p[4] = 0x06; p[5] = 15;
    p[6] = (uint8_t)(63 | ((cylinders - 1) >> 8) << 6); p[7] = (uint8_t)(cylinders - 1);
    wr32(p + 8, PART); wr32(p + 12, count);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    wr16(boot + 11, 512); boot[13] = (uint8_t)d->spc; wr16(boot + 14, 1); boot[16] = 2; wr16(boot + 17, 512); wr16(boot + 19, 0);
    boot[21] = 0xF8; wr16(boot + 22, d->fatsz); wr16(boot + 24, 63); wr16(boot + 26, 16); wr32(boot + 28, PART); wr32(boot + 32, count);
    boot[36] = 0x80; boot[38] = 0x29; memcpy(boot + 43, "VDAC4 DISK FAT16   ", 19);
    boot[510] = 0x55; boot[511] = 0xAA;
    if (wr(d, 0, 1, mbr) != 0 || wr(d, PART, 1, boot) != 0) return PC_FAT_ERROR;
    if (wr(d, d->root, ROOT_SECTORS, g.cluster) != 0) return PC_FAT_ERROR;       // пустой корень (буфер ещё нулевой)

    if (have) copy_dir(0, d->root, 0, 0, 0);
    if (g.failed == 1) return PC_FAT_ERROR;
    if (g.failed == 2) return PC_FAT_STOPPED;

    // таблица FAT, обе копии: кластер → следующий, у последнего в файле — FFFFh
    for (int copy = 0; copy < 2; copy++)
        for (uint32_t s = 0; s < d->fatsz; s++) {
            for (uint32_t i = 0; i < 256; i++) {
                const uint32_t c = s * 256 + i;
                uint32_t v = c == 0 ? 0xFFF8 : c == 1 ? 0xFFFF : c >= g.next ? 0 : (g.last[c >> 3] >> (c & 7) & 1) ? 0xFFFF : c + 1;
                wr16(g.out_buf + i * 2, v);
            }
            if (wr(d, d->fat + (uint32_t)copy * d->fatsz + s, 1, g.out_buf) != 0) return PC_FAT_ERROR;
        }
    return g.files;
}
