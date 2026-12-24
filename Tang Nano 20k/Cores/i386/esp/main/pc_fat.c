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
    int files, failed, lang;
    int (*progress)(void *, const char *);
    void *ctx;
    uint32_t fat_at;                    // какой сектор таблицы старого диска сейчас в fat_buf
    uint8_t  fat_buf[512], dir_buf[512], out_buf[512], iso_buf[2048];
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

// ---- язык: правка файла запуска (описание — в pc_fat.h)
#define AUTO_MAX 4096                   // файл запуска длиннее не правим — копируем как есть
static const char RU_LINES[] = "SET LANG=RU\r\nSET DNLNG=RUS\r\n"
    "IF EXIST \\FREEDOS\\BIN\\KEYBRU.SYS \\FREEDOS\\BIN\\KEYB.EXE RU,866,\\FREEDOS\\BIN\\KEYBRU.SYS\r\n";
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
// Строка line длиной n — одна из строк языка? Сравнение без учёта регистра, пробелы и «@» в начале пропускаются.
static int lang_line(const uint8_t *line, uint32_t n) {
    static const char *const starts[] = {"SET LANG=", "SET DNLNG="};
    uint32_t at = 0;
    while (at < n && (line[at] == ' ' || line[at] == '\t' || line[at] == '@')) at++;
    for (unsigned k = 0; k < 2; k++) {
        const char *s = starts[k];
        uint32_t i = 0;
        while (s[i] && at + i < n && upper(line[at + i]) == s[i]) i++;
        if (!s[i]) return 1;
    }
    for (uint32_t i = 0; i + 4 <= n; i++)                         // команда KEYB: слово KEYB и за ним пробел или точка (KEYB.EXE)
        if (upper(line[i]) == 'K' && upper(line[i + 1]) == 'E' && upper(line[i + 2]) == 'Y' && upper(line[i + 3]) == 'B' &&
            (i + 4 == n || line[i + 4] == ' ' || line[i + 4] == '.')) return 1;
    return 0;
}
// Новый текст файла запуска: in (n байт) → out, возвращает длину. Места в out — n + sizeof RU_LINES.
static uint32_t lang_text(const uint8_t *in, uint32_t n, uint8_t *out, int lang) {
    uint32_t at = 0, len = 0;
    int first = 1;
    while (at < n) {
        uint32_t end = at;
        while (end < n && in[end] != '\n') end++;
        if (end < n) end++;                                      // строка вместе с переводом строки
        if (in[at] == 0x1A) break;                               // знак конца файла DOS
        uint32_t text = end - at;
        while (text && (in[at + text - 1] == '\n' || in[at + text - 1] == '\r')) text--;
        if (!lang_line(in + at, text)) { memcpy(out + len, in + at, end - at); len += end - at; }
        if (first) {
            first = 0;
            if (len && out[len - 1] != '\n') { out[len++] = '\r'; out[len++] = '\n'; }
            if (lang == PC_FAT_LANG_RU) { memcpy(out + len, RU_LINES, sizeof RU_LINES - 1); len += sizeof RU_LINES - 1; }
        }
        at = end;
    }
    if (first && lang == PC_FAT_LANG_RU) { memcpy(out + len, RU_LINES, sizeof RU_LINES - 1); len += sizeof RU_LINES - 1; }   // файл был пуст
    return len;
}
// Текст text (n байт) с правкой языка — в новый файл. Возвращает первый кластер, длину файла — в *size.
static uint32_t put_auto(const uint8_t *text, uint32_t n, uint32_t *size) {
    static uint8_t out[AUTO_MAX + sizeof RU_LINES + 4];
    const uint32_t len = lang_text(text, n, out, g.lang), out_bytes = g.d.spc * 512;
    uint32_t first = 0;
    for (uint32_t at = 0; at < len; at += out_bytes) {
        const uint32_t k = len - at < out_bytes ? len - at : out_bytes;
        if (g.next >= g.d.clusters + 2) { g.failed = 1; return 0; }
        memset(g.cluster, 0, out_bytes);
        memcpy(g.cluster, out + at, k);
        if (wr(&g.d, sector_of(&g.d, g.next), g.d.spc, g.cluster) != 0) { g.failed = 1; return 0; }
        if (!first) first = g.next;
        g.next++;
    }
    if (first) g.last[(g.next - 1) >> 3] |= (uint8_t)(1u << ((g.next - 1) & 7));
    *size = len;
    return first;
}
// Файл запуска с диска FAT: читает старый целиком, пишет исправленный.
static uint32_t copy_auto(uint32_t from, uint32_t *size) {
    static uint8_t text[AUTO_MAX + 32768];
    const uint32_t in_bytes = g.s.spc * 512;
    uint32_t got = 0;
    while (got < *size && is_cluster(from) && !g.failed) {
        if (rd(&g.s, sector_of(&g.s, from), g.s.spc, text + got) != 0) { g.failed = 1; return 0; }
        got += in_bytes;
        from = next_cluster(from);
    }
    if (got < *size) { g.failed = 1; return 0; }
    return put_auto(text, *size, size);
}
// Что из корня нужно для загрузки DOS (FreeDOS и MS-DOS); порядок записей сохраняется — MS-DOS его требует.
static int wanted(const uint8_t *e) {
    static const char *const names[] = {"KERNEL  SYS", "COMMAND COM", "FDCONFIGSYS", "FDAUTO  BAT", "CONFIG  SYS", "AUTOEXECBAT",
                                        "IO      SYS", "MSDOS   SYS", "DRVSPACEBIN", "FREEDOS    ", "DOS        ",
                                        "DN         "};      // DOS Navigator: его лицензия разрешает копии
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
                uint32_t size = rd32(e + 28);
                // файл запуска в корне — с правкой языка (если язык задан и файл невелик)
                if (!depth && g.lang != PC_FAT_LANG_KEEP && size <= AUTO_MAX && (is(e, "FDAUTO  BAT") || is(e, "AUTOEXECBAT"))) {
                    start = copy_auto(old, &size);
                    wr32(e + 28, size);
                } else start = copy_data(old, size);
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

// ---------------------------------------------------------------- источник — установочный компакт-диск (ISO 9660)
// Секторы образа — по 2048 байт, это четыре сектора по 512. Описатель тома — сектор 16; в нём со смещения 156 —
// запись корневого каталога. Запись каталога: байт длины записи; сектор начала (смещение 2) и длина в байтах (10);
// дата (18…23: год от 1900, месяц, день, час, минута, секунда); признаки (25: бит 1 — папка); длина имени (32) и
// имя (33…) вида «ИМЯ.РАС;1». Имена из одного байта 0 или 1 — сам каталог и его родитель. Нулевая длина записи —
// остаток сектора пуст.
// С диска на новый диск идёт всё, что лежит в корне, кроме папки BOOT: в ней загрузочный код (MBR.BIN — для
// первого сектора диска, FAT16.BIN — для раздела). Диск собирает tools/make_iso.py.
static int iso_rd(uint32_t lba, uint32_t n, uint8_t *b) { return rd(&g.s, lba * 4, n * 4, b); }
static int is_iso(const pc_blk_t *blk) {
    static uint8_t head[512];
    return blk && blk->sectors > 80 && blk->read(blk->ctx, 64, 1, head) == 0 && memcmp(head, "\x01" "CD001", 6) == 0;
}
// Запись каталога ISO → запись папки FAT (имя, вид, дата). 0 — запись не нужна («.», «..», имя не 8.3).
static int iso_entry(const uint8_t *r, uint8_t *e) {
    const uint32_t n = r[32];
    const uint8_t *name = r + 33;
    uint32_t dot = n, end = n;
    if (n == 0 || (n == 1 && name[0] < 2)) return 0;
    for (uint32_t i = 0; i < n; i++) { if (name[i] == ';') { end = i; break; } if (name[i] == '.') dot = i; }
    if (dot > end) dot = end;
    const uint32_t ext = end > dot ? end - dot - 1 : 0;
    if (dot == 0 || dot > 8 || ext > 3) return 0;
    memset(e, 0, 32);
    memset(e, ' ', 11);
    for (uint32_t i = 0; i < dot; i++) e[i] = (uint8_t)upper(name[i]);
    for (uint32_t i = 0; i < ext; i++) e[8 + i] = (uint8_t)upper(name[dot + 1 + i]);
    e[11] = (r[25] & 2) ? 0x10 : 0x20;
    const uint32_t year = r[18] + 1900u < 1980 ? 0 : r[18] + 1900u - 1980;
    wr16(e + 22, (uint32_t)r[21] << 11 | (uint32_t)r[22] << 5 | r[23] / 2u);
    wr16(e + 24, year << 9 | (uint32_t)r[19] << 5 | r[20]);
    return 1;
}
// Найти запись с именем name11 в каталоге (сектор lba, bytes байт). 0 — нашлась: её сектор и длина.
static int iso_find(uint32_t lba, uint32_t bytes, const char *name11, uint32_t *at, uint32_t *size) {
    for (uint32_t s = 0; s * 2048 < bytes; s++) {
        if (iso_rd(lba + s, 1, g.iso_buf) != 0) return -1;
        for (uint32_t p = 0; p < 2048 && g.iso_buf[p]; p += g.iso_buf[p]) {
            uint8_t e[32];
            if (p + 34 > 2048 || !iso_entry(g.iso_buf + p, e) || !is(e, name11)) continue;
            *at = rd32(g.iso_buf + p + 2); *size = rd32(g.iso_buf + p + 10);
            return 0;
        }
    }
    return -1;
}
// Загрузочный код с диска и место его корневого каталога. 0 — это установочный диск ядра.
static int iso_open(uint8_t *mbr, uint8_t *boot, uint32_t *root, uint32_t *bytes) {
    uint32_t dir = 0, dir_bytes = 0, at = 0, size = 0;
    if (iso_rd(16, 1, g.iso_buf) != 0) return -1;
    *root = rd32(g.iso_buf + 156 + 2); *bytes = rd32(g.iso_buf + 156 + 10);
    if (iso_find(*root, *bytes, "BOOT       ", &dir, &dir_bytes) != 0) return -1;
    if (iso_find(dir, dir_bytes, "MBR     BIN", &at, &size) != 0 || size != 512 || iso_rd(at, 1, g.iso_buf) != 0) return -1;
    memcpy(mbr, g.iso_buf, 512);
    if (iso_find(dir, dir_bytes, "FAT16   BIN", &at, &size) != 0 || size != 512 || iso_rd(at, 1, g.iso_buf) != 0) return -1;
    memcpy(boot, g.iso_buf, 512);
    return mbr[510] == 0x55 && mbr[511] == 0xAA && boot[510] == 0x55 && boot[511] == 0xAA ? 0 : -1;
}
// Содержимое файла: секторы компакт-диска подряд — в кластеры нового диска. Возвращает первый кластер (0 — пусто).
static uint32_t iso_copy_data(uint32_t lba, uint32_t size) {
    const uint32_t out_bytes = g.d.spc * 512;
    uint32_t first = 0, left = size;
    while (left && !g.failed) {
        const uint32_t n = left < out_bytes ? left : out_bytes, sectors = (n + 2047) / 2048;
        if (g.next >= g.d.clusters + 2 || iso_rd(lba, sectors, g.cluster) != 0) { g.failed = 1; return 0; }
        memset(g.cluster + n, 0, out_bytes - n);
        if (wr(&g.d, sector_of(&g.d, g.next), g.d.spc, g.cluster) != 0) { g.failed = 1; return 0; }
        if (!first) first = g.next;
        g.next++; lba += sectors; left -= n;
    }
    if (first) g.last[(g.next - 1) >> 3] |= (uint8_t)(1u << ((g.next - 1) & 7));
    return first;
}
// Каталог компакт-диска (сектор lba, bytes байт) — в папку нового диска; to, used, to_cluster — как у copy_dir.
static void iso_copy_dir(uint32_t lba, uint32_t bytes, uint32_t to, uint32_t used, uint32_t to_cluster, int depth) {
    static uint8_t text[AUTO_MAX + 2048];
    const uint32_t room = depth ? g.d.spc * 16 : ROOT_SECTORS * 16;
    for (uint32_t s = 0; s * 2048 < bytes; s++) {
        for (uint32_t p = 0; p < 2048; ) {
            uint8_t r[34], e[32];
            if (iso_rd(lba + s, 1, g.iso_buf) != 0) { g.failed = 1; return; }    // буфер один на все уровни: перечитываем
            const uint32_t len = g.iso_buf[p];
            if (!len) break;
            if (len < 34 || p + len > 2048) { g.failed = 1; return; }
            memcpy(r, g.iso_buf + p, 34);
            const int ok = iso_entry(g.iso_buf + p, e);
            p += len;
            if (!ok || (!depth && is(e, "BOOT       "))) continue;
            char name[16];
            text_name(e, name);
            if (g.progress && g.progress(g.ctx, name) != 0) { g.failed = 2; return; }
            if (used >= room) { g.failed = 1; return; }
            const uint32_t from = rd32(r + 2);
            uint32_t size = rd32(r + 10), start = 0;
            if (e[11] & 0x10) {
                if (depth + 1 >= MAX_DEPTH) continue;
                if (g.next >= g.d.clusters + 2) { g.failed = 1; return; }
                start = g.next++;
                g.last[start >> 3] |= (uint8_t)(1u << (start & 7));
                memset(g.cluster, 0, g.d.spc * 512);
                for (int k = 0; k < 2; k++) {                    // записи «.» и «..»
                    uint8_t *q = g.cluster + k * 32;
                    memset(q, ' ', 11); q[0] = '.'; if (k) q[1] = '.';
                    q[11] = 0x10; memcpy(q + 22, e + 22, 4);
                    wr16(q + 26, k ? to_cluster : start);
                }
                if (wr(&g.d, sector_of(&g.d, start), g.d.spc, g.cluster) != 0) { g.failed = 1; return; }
                iso_copy_dir(from, size, sector_of(&g.d, start), 2, start, depth + 1);
                size = 0;                                        // у папки в записи FAT длина — ноль
            } else {
                if (!depth && g.lang != PC_FAT_LANG_KEEP && size <= AUTO_MAX && (is(e, "FDAUTO  BAT") || is(e, "AUTOEXECBAT"))) {
                    if (size && iso_rd(from, (size + 2047) / 2048, text) != 0) { g.failed = 1; return; }
                    start = put_auto(text, size, &size);
                } else start = iso_copy_data(from, size);
                g.files++;
            }
            if (g.failed) return;
            wr16(e + 26, start); wr32(e + 28, size);
            const uint32_t at = to + used / 16;
            if (rd(&g.d, at, 1, g.out_buf) != 0) { g.failed = 1; return; }
            memcpy(g.out_buf + used % 16 * 32, e, 32);
            if (wr(&g.d, at, 1, g.out_buf) != 0) { g.failed = 1; return; }
            used++;
        }
    }
}

int pc_fat_create(const pc_blk_t *dst, const pc_blk_t *src, int lang, int (*progress)(void *, const char *), void *ctx) {
    static uint8_t mbr[512], boot[512];
    memset(&g, 0, sizeof g);
    g.progress = progress; g.ctx = ctx; g.fat_at = 0xFFFFFFFFu; g.next = 2; g.lang = lang;
    // источник — установочный компакт-диск или диск с DOS (FAT16)
    const int iso = is_iso(src);
    uint32_t iso_root = 0, iso_bytes = 0;
    int have;
    if (iso) { g.s.blk = src; have = iso_open(mbr, boot, &iso_root, &iso_bytes) == 0; }
    else have = open_source(&g.s, src, mbr, boot) == 0;
    if (!have) {                                                 // загрузочного кода взять неоткуда
        memset(mbr, 0, sizeof mbr); memset(boot, 0, sizeof boot);
        memcpy(boot, "\xEB\x3C\x90" "VDAC4   ", 11);
    }
    // раздел и размеры
    disk_t *d = &g.d;
    d->blk = dst;
    // Размер задан дорожками по 16 головок и 63 сектора (1008 секторов): так считает контроллер IDE (pc_ide.c).
    // До 1024 таких «цилиндров» (504 МБ) BIOS отдаёт диск программам как есть. Диск больше BIOS пересчитывает:
    // головок становится 32, цилиндров — вдвое меньше (режим LBA в ячейке 39h CMOS, pc_cmos.c). Загрузчик DOS
    // читает диск по числам из своего сектора, поэтому в него и в таблицу разделов идут пересчитанные числа.
    // Больше 1024 цилиндров по 32 головки (1008 МБ) BIOS не покажет, меньше 136 по 16 — уже не FAT16.
    const uint32_t tracks = dst->sectors / 1008;
    if (tracks < 136 || tracks > 2048) return PC_FAT_ERROR;
    const uint32_t heads = tracks > 1024 ? 32 : 16;
    const uint32_t cylinders = dst->sectors / (heads * 63), count = cylinders * heads * 63 - PART;
    d->spc = 32;                                                 // 16 КБ: до 1 ГБ хватает
    for (d->fatsz = 1; ((count - 1 - ROOT_SECTORS - 2 * d->fatsz) / d->spc + 2) * 2 > d->fatsz * 512; ) d->fatsz++;
    d->fat = PART + 1;
    d->root = d->fat + 2 * d->fatsz;
    d->data = d->root + ROOT_SECTORS;
    d->clusters = (PART + count - d->data) / d->spc;
    memset(mbr + 446, 0, 64);
    uint8_t *p = mbr + 446;
    p[0] = 0x80; p[1] = 1; p[2] = 1; p[3] = 0; p[4] = 0x06; p[5] = (uint8_t)(heads - 1);
    p[6] = (uint8_t)(63 | ((cylinders - 1) >> 8) << 6); p[7] = (uint8_t)(cylinders - 1);
    wr32(p + 8, PART); wr32(p + 12, count);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    wr16(boot + 11, 512); boot[13] = (uint8_t)d->spc; wr16(boot + 14, 1); boot[16] = 2; wr16(boot + 17, 512); wr16(boot + 19, 0);
    boot[21] = 0xF8; wr16(boot + 22, d->fatsz); wr16(boot + 24, 63); wr16(boot + 26, heads); wr32(boot + 28, PART); wr32(boot + 32, count);
    boot[36] = 0x80; boot[38] = 0x29; memcpy(boot + 43, "VDAC4 DISK FAT16   ", 19);
    boot[510] = 0x55; boot[511] = 0xAA;
    if (wr(d, 0, 1, mbr) != 0 || wr(d, PART, 1, boot) != 0) return PC_FAT_ERROR;
    if (wr(d, d->root, ROOT_SECTORS, g.cluster) != 0) return PC_FAT_ERROR;       // пустой корень (буфер ещё нулевой)

    if (have && iso) iso_copy_dir(iso_root, iso_bytes, d->root, 0, 0, 0);
    else if (have) copy_dir(0, d->root, 0, 0, 0);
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
