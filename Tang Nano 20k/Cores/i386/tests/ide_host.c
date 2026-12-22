// Проверка контроллера IDE на ПК (22.12.2026): тот же pc_ide.c, что пойдёт в слой ESP, и модель машины.
//
// МОДЕЛЬ МАШИНЫ повторяет диспетчер портов и буфер диска ПЛИС (fpga/pc_iodisp.sv) по карте портов
// tools/make_iotab.py: чтение из таблицы, запись событием в кольцо, эхо записи, живой статус диска,
// буфер с указателем и статусом «в конце блока», запись «с ожиданием».
// ПРОГРАММА ПК здесь — функции outb/inb/inw/outw и короткие «драйверы» ниже: они делают то же, что BIOS
// и DOS (выбрать устройство, записать адрес и команду, ждать статус, выбрать данные).
// ESP работает не сразу: события копятся в кольце и разбираются, только когда программа ждёт (esp_poll
// в циклах ожидания). Так проверяется главное правило схемы: всё, что программа читает сразу после
// записи, обязана выдать сама ПЛИС — «занят» после команды, новый статус после блока, эхо регистров.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_ide.h"
#include "pc_iotab.h"

static int checks = 0, errors = 0;
#define CHECK(what, got, want) do { checks++; if ((long long)(got) != (long long)(want)) { errors++; \
    printf("ОШИБКА %s: получено %llX, ждали %llX (строка %d)\n", what, (unsigned long long)(got), (unsigned long long)(want), __LINE__); } } while (0)

// ------------------------------------------------------------------ модель машины
static uint8_t  tab_val[1024];
static uint8_t  disk_status;
static uint16_t bufmem[1024];
static int      buf_ptr, buf_len, buf_active;
static uint8_t  buf_end;
static int      irqs;
static struct { uint8_t kind; uint16_t port; uint8_t data; } ring[512];
static int      ring_w, ring_r;
static pc_ide_t ide;

static int rmode(uint16_t port) { return port < 1024 ? (pc_iotab_default[port] >> 8) & 7 : PC_IO_R_NONE; }
static int wmode(uint16_t port) { return port < 1024 ? (pc_iotab_default[port] >> 11) & 7 : PC_IO_W_NONE; }
static void push(uint8_t kind, uint16_t port, uint8_t data) {
    if (((ring_w + 1) & 511) == ring_r) { printf("ОШИБКА: кольцо переполнено\n"); exit(1); }
    ring[ring_w].kind = kind; ring[ring_w].port = port; ring[ring_w].data = data;
    ring_w = (ring_w + 1) & 511;
}
// ESP разбирает кольцо
static void esp_poll(void) {
    while (ring_r != ring_w) {
        const uint8_t kind = ring[ring_r].kind, data = ring[ring_r].data;
        const uint16_t port = ring[ring_r].port;
        ring_r = (ring_r + 1) & 511;
        if (kind == 0) pc_ide_write(&ide, port, data);
        else if (kind == 2) pc_ide_block_done(&ide, data & 1);
    }
}
// что устройство делает с машиной
static void hw_tab_set(void *c, uint16_t port, uint8_t v) { (void)c; tab_val[port] = v; }
static void hw_irq(void *c, int line) { (void)c; if (line == 14) irqs++; }
static void hw_irq_drop(void *c, int line) { (void)c; (void)line; }
static void hw_status(void *c, uint8_t st) { (void)c; disk_status = st; }
static void hw_buf_put(void *c, const uint16_t *w, int n) { (void)c; memcpy(bufmem, w, (size_t)n * 2); }
static void hw_buf_get(void *c, uint16_t *w, int n) { (void)c; memcpy(w, bufmem, (size_t)n * 2); }
static void hw_buf_start(void *c, int words, uint8_t end) { (void)c; buf_len = words; buf_end = end; buf_ptr = 0; buf_active = words != 0; }

// ------------------------------------------------------------------ программа ПК: порты
static void outb(uint16_t port, uint8_t v) {
    switch (wmode(port)) {
    case PC_IO_W_RING: push(0, port, v); break;
    case PC_IO_W_RING_ECHO: push(0, port, v); tab_val[port] = v; break;
    case PC_IO_W_CMD: disk_status = 0x80; push(0, port, v); break;
    case PC_IO_W_WAIT: esp_poll(); pc_ide_select(&ide, v); break;      // ESP сначала дочитывает кольцо
    default: break;
    }
}
static uint8_t inb(uint16_t port) {
    switch (rmode(port)) {
    case PC_IO_R_TAB: return tab_val[port];
    case PC_IO_R_DISK: return disk_status;
    default: return 0xFF;
    }
}
static uint16_t inw(void) {
    if (!buf_active) return 0xFFFF;
    const uint16_t v = bufmem[buf_ptr];
    if (++buf_ptr == buf_len) { buf_active = 0; disk_status = buf_end; push(2, 0x1F0, 0); }
    return v;
}
static void outw(uint16_t v) {
    if (!buf_active) return;
    bufmem[buf_ptr] = v;
    if (++buf_ptr == buf_len) { buf_active = 0; disk_status = buf_end; push(2, 0x1F0, 1); }
}

// ------------------------------------------------------------------ программа ПК: «драйвер»
// Ждать, пока устройство занято; ESP работает только здесь. Возвращает статус.
static uint8_t wait_ready(void) {
    for (int i = 0; i < 100000; i++) {
        const uint8_t st = inb(0x1F7);
        if (!(st & 0x80)) return st;
        esp_poll();
    }
    printf("ОШИБКА: устройство занято слишком долго\n");
    errors++;
    return 0xFF;
}
// Команда ATA: параметры, команда; сразу после команды статус обязан быть «занят».
static uint8_t command(uint8_t dev, uint8_t feat, uint8_t count, uint32_t lba, uint8_t cmd) {
    outb(0x1F6, dev);
    outb(0x1F1, feat); outb(0x1F2, count);
    outb(0x1F3, (uint8_t)lba); outb(0x1F4, (uint8_t)(lba >> 8)); outb(0x1F5, (uint8_t)(lba >> 16));
    outb(0x1F7, cmd);
    CHECK("сразу после команды — «занят»", inb(0x1F7), 0x80);
    return wait_ready();
}
static void read_words(uint8_t *dst, int words) {
    for (int i = 0; i < words; i++) { const uint16_t w = inw(); dst[2 * i] = (uint8_t)w; dst[2 * i + 1] = (uint8_t)(w >> 8); }
}
// Команда ATAPI: A0h, пакет 12 байт, затем ответ блоками. Возвращает длину ответа или −1 при ошибке.
static int packet(uint8_t dev, const uint8_t *c, uint16_t limit, uint8_t *reply, int max) {
    int got = 0;
    outb(0x1F6, dev);
    outb(0x1F1, 0); outb(0x1F4, (uint8_t)limit); outb(0x1F5, (uint8_t)(limit >> 8));
    outb(0x1F7, 0xA0);
    uint8_t st = wait_ready();
    CHECK("ATAPI: привод ждёт пакет", st & 0x08, 0x08);
    CHECK("ATAPI: признак «жду команду»", inb(0x1F2), 0x01);
    for (int i = 0; i < 6; i++) outw((uint16_t)(c[2 * i] | c[2 * i + 1] << 8));
    CHECK("ATAPI: после пакета — «занят»", inb(0x1F7), 0x80);
    for (;;) {
        st = wait_ready();
        if (st & 0x01) { CHECK("ATAPI: ошибка — «команда закончена»", inb(0x1F2), 0x03); return -1; }
        if (!(st & 0x08)) { CHECK("ATAPI: конец — «команда закончена»", inb(0x1F2), 0x03); return got; }
        CHECK("ATAPI: признак «данные к процессору»", inb(0x1F2), 0x02);
        const int n = inb(0x1F4) | inb(0x1F5) << 8;
        if (n > limit || got + n > max) { printf("ОШИБКА: блок %d байт при пределе %d\n", n, limit); errors++; return got; }
        read_words(reply + got, (n + 1) / 2);
        got += n;
    }
}
static int sense(uint8_t dev, uint8_t *key, uint8_t *asc) {
    static const uint8_t rs[12] = {0x03, 0, 0, 0, 18};
    uint8_t d[32];
    const int n = packet(dev, rs, 2048, d, 32);
    *key = d[2] & 0x0F; *asc = d[12];
    return n;
}

// ------------------------------------------------------------------ носители в памяти
#define HD_SECTORS 16384u
#define CD_SECTORS 300u
static uint8_t hd[HD_SECTORS * 512], cd[CD_SECTORS * 2048];
static int hd_read(void *c, uint32_t lba, uint32_t n, uint8_t *d) { (void)c; memcpy(d, hd + lba * 512, n * 512); return 0; }
static int hd_write(void *c, uint32_t lba, uint32_t n, const uint8_t *d) { (void)c; memcpy(hd + lba * 512, d, n * 512); return 0; }
static int cd_read(void *c, uint32_t lba, uint32_t n, uint8_t *d) { (void)c; memcpy(d, cd + lba * 2048, n * 2048); return 0; }
static uint8_t hd_byte(uint32_t lba, int i) { return (uint8_t)(lba * 7 + (uint32_t)i * 3 + (lba >> 8)); }
static uint8_t cd_byte(uint32_t lba, int i) { return (uint8_t)(lba * 5 + (uint32_t)i + (uint32_t)(i >> 8) * 11); }

int main(void) {
    static uint8_t buf[8 * 2048], want[8 * 2048];
    for (uint32_t s = 0; s < HD_SECTORS; s++) for (int i = 0; i < 512; i++) hd[s * 512 + (uint32_t)i] = hd_byte(s, i);
    for (uint32_t s = 0; s < CD_SECTORS; s++) for (int i = 0; i < 2048; i++) cd[s * 2048 + (uint32_t)i] = cd_byte(s, i);
    for (int p = 0; p < 1024; p++) tab_val[p] = (uint8_t)pc_iotab_default[p];

    const pc_hw_t hw = {NULL, hw_tab_set, hw_irq, hw_irq_drop, hw_status, hw_buf_put, hw_buf_get, hw_buf_start, NULL, NULL};
    const pc_blk_t hd_blk = {NULL, HD_SECTORS, hd_read, hd_write};
    const pc_blk_t cd_blk = {NULL, CD_SECTORS, cd_read, NULL};
    pc_ide_init(&ide, &hw);
    pc_ide_attach(&ide, 0, PC_IDE_DISK, &hd_blk);
    pc_ide_reset(&ide);

    // ---------------- 1. жёсткий диск один на канале
    outb(0x1F6, 0xE0);
    CHECK("диск: статус в покое", inb(0x1F7), 0x50);
    CHECK("диск: второй статус — тот же", inb(0x3F6), 0x50);
    outb(0x1F2, 0x55); outb(0x1F3, 0xAA);                    // так BIOS ищет устройство: записать и прочитать тут же
    CHECK("диск: счётчик читается обратно сразу", inb(0x1F2), 0x55);
    CHECK("диск: адрес читается обратно сразу", inb(0x1F3), 0xAA);

    irqs = 0;
    uint8_t st = command(0xE0, 0, 0, 0, 0xEC);               // паспорт
    CHECK("паспорт: данные готовы", st, 0x58);
    CHECK("паспорт: прерывание", irqs, 1);
    read_words(buf, 256);
    CHECK("паспорт: после блока диск свободен сразу", inb(0x1F7), 0x50);
    CHECK("паспорт: несменный диск", buf[0] | buf[1] << 8, 0x0040);
    CHECK("паспорт: секторов", buf[120] | buf[121] << 8 | buf[122] << 16 | buf[123] << 24, HD_SECTORS);
    CHECK("паспорт: цилиндров", buf[2] | buf[3] << 8, HD_SECTORS / (16 * 63));
    CHECK("паспорт: имя (байты в слове переставлены)", memcmp(buf + 54, "DVCA 4AHDRIDKS", 14), 0);

    irqs = 0;
    st = command(0xE0, 0, 3, 5, 0x20);                       // три сектора с пятого
    for (int k = 0; k < 3; k++) {
        CHECK("чтение: данные готовы", st, 0x58);
        read_words(buf + k * 512, 256);
        if (k < 2) { CHECK("чтение: между секторами — «занят»", inb(0x1F7), 0x80); st = wait_ready(); }
    }
    CHECK("чтение: в конце свободен", inb(0x1F7), 0x50);
    CHECK("чтение: прерывание на каждый сектор", irqs, 3);
    CHECK("чтение: данные", memcmp(buf, hd + 5 * 512, 3 * 512), 0);

    irqs = 0;
    st = command(0xE0, 0, 2, 100, 0x30);                     // запись двух секторов
    CHECK("запись: ждёт данные", st, 0x58);
    CHECK("запись: до данных прерывания нет", irqs, 0);
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < 256; i++) outw((uint16_t)(0xA500 + k * 256 + i));
        CHECK("запись: после сектора — «занят»", inb(0x1F7), 0x80);
        st = wait_ready();
    }
    CHECK("запись: в конце свободен", st, 0x50);
    CHECK("запись: прерывание на каждый сектор", irqs, 2);
    CHECK("запись: первое слово в образе", hd[100 * 512] | hd[100 * 512 + 1] << 8, 0xA500);
    CHECK("запись: последнее слово в образе", hd[101 * 512 + 510] | hd[101 * 512 + 511] << 8, 0xA500 + 511);
    CHECK("запись: сосед цел", hd[102 * 512], hd_byte(102, 0));

    st = command(0xE0, 0, 4, 0, 0xC6);                       // блоки по 4 сектора
    CHECK("блоки: размер принят", st, 0x50);
    irqs = 0;
    st = command(0xE0, 0, 6, 10, 0xC4);                      // шесть секторов: блок 4 и блок 2
    CHECK("блоки: данные готовы", st, 0x58);
    read_words(buf, 4 * 256);
    st = wait_ready();
    read_words(buf + 4 * 512, 2 * 256);
    CHECK("блоки: свободен", inb(0x1F7), 0x50);
    CHECK("блоки: два прерывания на шесть секторов", irqs, 2);
    CHECK("блоки: данные", memcmp(buf, hd + 10 * 512, 6 * 512), 0);
    st = command(0xE0, 0, 3, 0, 0xC6);
    CHECK("блоки: размер 3 — отказ", st, 0x51);
    CHECK("блоки: причина — команда отвергнута", inb(0x1F1), 0x04);

    st = command(0xAF, 0, 63, 0, 0x91);                      // геометрия 16 головок, 63 сектора
    CHECK("геометрия: принята", st, 0x50);
    st = command(0xA1, 0, 1, 0x000001, 0x20);                // цилиндр 0, головка 1, сектор 1 — это сектор 63
    read_words(buf, 256);
    CHECK("CHS: сектор 63", memcmp(buf, hd + 63 * 512, 512), 0);
    st = command(0xA0, 0, 1, 0x000000, 0x20);                // сектора 0 в CHS не бывает
    CHECK("CHS: сектор 0 — ошибка", st, 0x51);
    CHECK("CHS: причина — сектор не найден", inb(0x1F1), 0x10);

    st = command(0xE0, 0, 1, HD_SECTORS, 0x20);
    CHECK("за концом диска — ошибка", st, 0x51);
    st = command(0xE0, 0, 2, HD_SECTORS - 1, 0x20);
    CHECK("хвост за концом диска — ошибка", st, 0x51);
    st = command(0xE0, 0, 1, HD_SECTORS - 1, 0x20);
    read_words(buf, 256);
    CHECK("последний сектор читается", memcmp(buf, hd + (HD_SECTORS - 1) * 512, 512), 0);
    st = command(0xE0, 0, 0, 0, 0xFE);
    CHECK("неизвестная команда — отказ", st, 0x51);
    st = command(0xE0, 0, 8, 200, 0x40);
    CHECK("проверка чтением", st, 0x50);

    // запрет прерываний: бит 1 порта 3F6h
    outb(0x3F6, 0x02); irqs = 0;
    st = command(0xE0, 0, 1, 0, 0x20); read_words(buf, 256);
    CHECK("запрет прерываний действует", irqs, 0);
    outb(0x3F6, 0x00);

    // ---------------- 2. ведомого устройства нет
    outb(0x1F6, 0xB0);
    CHECK("пустое место: статус 0", inb(0x1F7), 0x00);
    outb(0x1F7, 0xEC);
    st = wait_ready();
    CHECK("пустое место: на команду молчит", st, 0x00);
    outb(0x1F6, 0xA0);
    CHECK("ведущий после возврата: свободен", inb(0x1F7), 0x50);

    // ---------------- 3. привод компакт-дисков ведомым, диска в нём нет
    pc_ide_attach(&ide, 1, PC_IDE_CDROM, NULL);
    pc_ide_reset(&ide);
    outb(0x1F6, 0xB0);
    CHECK("привод: после сброса статус 0", inb(0x1F7), 0x00);
    CHECK("привод: подпись 14h", inb(0x1F4), 0x14);
    CHECK("привод: подпись EBh", inb(0x1F5), 0xEB);
    outb(0x1F6, 0xA0);
    st = command(0xB0, 0, 0, 0, 0xEC);                       // «паспорт диска» у привода
    CHECK("привод: паспорт диска — отказ", st & 0x01, 1);
    CHECK("привод: подпись после отказа", inb(0x1F4) | inb(0x1F5) << 8, 0xEB14);
    st = command(0xB0, 0, 0, 0, 0xA1);                       // паспорт привода
    CHECK("привод: паспорт готов", st, 0x58);
    read_words(buf, 256);
    CHECK("привод: тип устройства", buf[0] | buf[1] << 8, 0x85C0);

    uint8_t key, asc;
    static const uint8_t tur[12] = {0x00};
    CHECK("нет диска: «готов?» — ошибка", packet(0xB0, tur, 2048, buf, 64), -1);
    CHECK("нет диска: статус с ошибкой", inb(0x1F7), 0x41);
    CHECK("нет диска: ответ на «что случилось»", sense(0xB0, &key, &asc), 18);
    CHECK("нет диска: «не готов»", key, 0x02);
    CHECK("нет диска: «нет носителя»", asc, 0x3A);

    static const uint8_t inq[12] = {0x12, 0, 0, 0, 36};
    CHECK("кто ты: длина", packet(0xB0, inq, 2048, buf, 64), 36);
    CHECK("кто ты: привод компакт-дисков", buf[0], 0x05);
    CHECK("кто ты: имя", memcmp(buf + 8, "VDAC4   CD-ROM", 14), 0);

    // ---------------- 4. вставили диск
    pc_ide_insert(&ide, 1, &cd_blk);
    CHECK("диск сменили: первая команда — ошибка", packet(0xB0, tur, 2048, buf, 64), -1);
    sense(0xB0, &key, &asc);
    CHECK("диск сменили: «внимание»", key, 0x06);
    CHECK("диск сменили: «носитель мог смениться»", asc, 0x28);
    CHECK("диск есть: «готов?»", packet(0xB0, tur, 2048, buf, 64), 0);
    CHECK("диск есть: статус", inb(0x1F7), 0x50);

    static const uint8_t cap[12] = {0x25};
    CHECK("размер: длина", packet(0xB0, cap, 2048, buf, 64), 8);
    CHECK("размер: последний сектор", buf[0] << 24 | buf[1] << 16 | buf[2] << 8 | buf[3], CD_SECTORS - 1);
    CHECK("размер: сектор 2048 байт", buf[6] << 8 | buf[7], 2048);

    const uint8_t rd2[12] = {0x28, 0, 0, 0, 0, 16, 0, 0, 2};         // два сектора с 16-го
    irqs = 0;
    CHECK("чтение CD: два сектора", packet(0xB0, rd2, 2048, buf, sizeof buf), 4096);
    CHECK("чтение CD: данные", memcmp(buf, cd + 16 * 2048, 4096), 0);
    CHECK("чтение CD: прерывания — по блоку и на конец", irqs, 3);
    CHECK("чтение CD: предел FFFEh", packet(0xB0, rd2, 0xFFFE, buf, sizeof buf), 4096);
    CHECK("чтение CD: данные при пределе FFFEh", memcmp(buf, cd + 16 * 2048, 4096), 0);
    CHECK("чтение CD: предел 512", packet(0xB0, rd2, 512, buf, sizeof buf), 4096);
    CHECK("чтение CD: данные при пределе 512", memcmp(buf, cd + 16 * 2048, 4096), 0);
    const uint8_t rd12[12] = {0xA8, 0, 0, 0, 1, 0x2A, 0, 0, 0, 1};  // READ (12): сектор 298
    CHECK("чтение CD: READ (12)", packet(0xB0, rd12, 2048, buf, sizeof buf), 2048);
    CHECK("чтение CD: данные READ (12)", memcmp(buf, cd + 298 * 2048, 2048), 0);
    const uint8_t rdend[12] = {0x28, 0, 0, 0, 1, 0x2B, 0, 0, 2};     // 299 и 300 — за концом
    CHECK("чтение CD: за концом диска — ошибка", packet(0xB0, rdend, 2048, buf, sizeof buf), -1);
    sense(0xB0, &key, &asc);
    CHECK("чтение CD: «неверный запрос»", key, 0x05);
    CHECK("чтение CD: «адрес вне диска»", asc, 0x21);

    const uint8_t toc[12] = {0x43, 0, 0, 0, 0, 0, 0, 0, 20};
    CHECK("оглавление: длина", packet(0xB0, toc, 2048, buf, 64), 20);
    CHECK("оглавление: дорожки 1…1", buf[2] << 8 | buf[3], 0x0101);
    CHECK("оглавление: дорожка 1 — данные", buf[5], 0x14);
    CHECK("оглавление: конец диска", buf[16] << 24 | buf[17] << 16 | buf[18] << 8 | buf[19], CD_SECTORS);
    const uint8_t tocm[12] = {0x43, 2, 0, 0, 0, 0, 0, 0, 20};        // то же в минутах, секундах и кадрах
    packet(0xB0, tocm, 2048, buf, 64);
    CHECK("оглавление: начало 00:02:00", buf[9] << 16 | buf[10] << 8 | buf[11], 0x000200);
    CHECK("оглавление: конец 00:06:00", buf[17] << 16 | buf[18] << 8 | buf[19], 0x000600);

    const uint8_t ms[12] = {0x5A, 0, 0x2A, 0, 0, 0, 0, 0, 64};
    CHECK("возможности: длина", packet(0xB0, ms, 2048, buf, 64), 28);
    CHECK("возможности: страница 2Ah", buf[8], 0x2A);
    static const uint8_t bad[12] = {0xFF};
    CHECK("неизвестная команда SCSI — ошибка", packet(0xB0, bad, 2048, buf, 64), -1);
    sense(0xB0, &key, &asc);
    CHECK("неизвестная команда: «нет такой команды»", asc, 0x20);

    // ---------------- 5. вынули диск; сброс канала
    pc_ide_insert(&ide, 1, NULL);
    packet(0xB0, tur, 2048, buf, 64);                        // «внимание»
    CHECK("диск вынули: «готов?» — ошибка", packet(0xB0, tur, 2048, buf, 64), -1);
    sense(0xB0, &key, &asc);
    CHECK("диск вынули: «нет носителя»", asc, 0x3A);

    outb(0x1F6, 0xA0);
    outb(0x3F6, 0x04);
    esp_poll();
    CHECK("сброс: пока бит стоит — «занят»", inb(0x1F7), 0x80);
    outb(0x3F6, 0x00);
    st = wait_ready();
    esp_poll();
    CHECK("сброс: диск свободен", inb(0x1F7), 0x50);
    CHECK("сброс: подпись диска", inb(0x1F2) << 24 | inb(0x1F3) << 16 | inb(0x1F4) << 8 | inb(0x1F5), 0x01010000);
    st = command(0xE0, 0, 1, 7, 0x20); read_words(buf, 256);
    CHECK("после сброса диск читается", memcmp(buf, hd + 7 * 512, 512), 0);
    (void)want;

    if (errors == 0) printf("PASS ide_host: %d проверок\n", checks);
    else printf("FAIL ide_host: ошибок %d из %d\n", errors, checks);
    return errors != 0;
}
