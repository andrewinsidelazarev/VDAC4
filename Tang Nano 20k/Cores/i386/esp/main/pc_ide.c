// Контроллер IDE ПК: жёсткий диск (ATA) и привод компакт-дисков (ATAPI). Описание — в pc_ide.h.
//
// КАК ИДЁТ КОМАНДА ЧТЕНИЯ ДИСКА (READ SECTORS):
//   процессор пишет счётчик и адрес (события), затем команду — ПЛИС сразу ставит статус «занят»;
//   мы читаем сектор из образа, кладём 256 слов в буфер ПЛИС, говорим, каким статус станет в конце
//   блока, ставим «данные готовы» и даём прерывание;
//   процессор выбирает 256 слов — ПЛИС меняет статус и шлёт событие «блок закончен»;
//   если секторы ещё есть — кладём следующий, иначе команда кончилась сама: статус уже «свободен».
// Запись — наоборот: сначала процессор наполняет буфер, потом мы забираем блок и пишем в образ.
//
// ATAPI (привод компакт-дисков): команда A0h, затем процессор пишет в буфер пакет из 12 байт — это
// команда SCSI (прочитать секторы, спросить размер…). Ответ уходит блоками, как секторы диска.
#include "pc_ide.h"
#include <string.h>

// Биты статуса
#define ST_BSY  0x80        // занят
#define ST_DRDY 0x40        // готов
#define ST_DSC  0x10        // головки на месте
#define ST_DRQ  0x08        // ждёт или отдаёт данные
#define ST_ERR  0x01        // ошибка (у ATAPI — «проверь состояние»)
#define ST_IDLE (ST_DRDY | ST_DSC)
// Биты регистра ошибки
#define ER_ABRT 0x04        // команда отвергнута
#define ER_IDNF 0x10        // сектор не найден
// Порты
#define P_ERROR 0x1F1
#define P_COUNT 0x1F2
#define P_LBA0  0x1F3
#define P_LBA1  0x1F4
#define P_LBA2  0x1F5
#define P_DEV   0x1F6
#define P_CMD   0x1F7
#define P_CTL   0x3F6
// Чем занят канал
enum { PH_IDLE = 0, PH_ATA_IN, PH_ATA_OUT, PH_PACKET, PH_ATAPI_IN };
// Сколько секторов диска входит в буфер ПЛИС (1024 слова)
#define MAX_BLOCK 4

static pc_ide_unit_t *cur(pc_ide_t *ide) { return &ide->unit[ide->sel]; }
static void set_status(pc_ide_t *ide, uint8_t st) { ide->hw.disk_status(ide->hw.ctx, st); }
static void reg(pc_ide_t *ide, uint16_t port, uint8_t v) { ide->hw.tab_set(ide->hw.ctx, port, v); }

// Прерывание IRQ 14 — если процессор его не запретил (бит 1 порта 3F6h).
static void raise_irq(pc_ide_t *ide) {
    if (!(ide->control & 0x02)) ide->hw.irq(ide->hw.ctx, 14);
}

// Положить в буфер ПЛИС блок из bytes байт: слово — два байта, младший первым.
static void send_block(pc_ide_t *ide, const uint8_t *data, uint32_t bytes, uint8_t end_status) {
    const int words = (int)((bytes + 1) / 2);
    for (int i = 0; i < words; i++) {
        const uint8_t hi = (uint32_t)(2 * i + 1) < bytes ? data[2 * i + 1] : 0;
        ide->words[i] = (uint16_t)(data[2 * i] | hi << 8);
    }
    ide->hw.buf_put(ide->hw.ctx, ide->words, words);
    ide->hw.buf_start(ide->hw.ctx, words, end_status);
}

// Команда закончена: ошибка 0 — успех.
static void finish(pc_ide_t *ide, uint8_t error) {
    ide->phase = PH_IDLE;
    reg(ide, P_ERROR, error);
    set_status(ide, error ? (uint8_t)(ST_IDLE | ST_ERR) : ST_IDLE);
    raise_irq(ide);
}

// Подпись устройства после сброса: по ней программа отличает диск от привода.
static void signature(pc_ide_t *ide) {
    const pc_ide_unit_t *u = cur(ide);
    reg(ide, P_ERROR, 0x01);                        // самопроверка прошла
    reg(ide, P_COUNT, 0x01);
    reg(ide, P_LBA0, 0x01);
    reg(ide, P_LBA1, u->type == PC_IDE_CDROM ? 0x14 : 0x00);
    reg(ide, P_LBA2, u->type == PC_IDE_CDROM ? 0xEB : 0x00);
}

// ------------------------------------------------------------------------------------------ ATA

// Адрес сектора из регистров: LBA (бит 6 порта 1F6h) или цилиндр/головка/сектор.
static int ata_address(pc_ide_t *ide, uint32_t *lba) {
    const pc_ide_unit_t *u = cur(ide);
    if (ide->device & 0x40) {
        *lba = (uint32_t)(ide->device & 0x0F) << 24 | (uint32_t)ide->lba2 << 16 | (uint32_t)ide->lba1 << 8 | ide->lba0;
        return 1;
    }
    const uint32_t cyl = (uint32_t)ide->lba2 << 8 | ide->lba1, head = ide->device & 0x0F, sec = ide->lba0;
    if (sec == 0 || sec > u->spt || head >= u->heads) return 0;
    *lba = (cyl * u->heads + head) * u->spt + sec - 1;
    return 1;
}

static void ata_read_next(pc_ide_t *ide) {
    pc_ide_unit_t *u = cur(ide);
    uint32_t n = ide->left < ide->block ? ide->left : ide->block;
    static uint8_t sectors[MAX_BLOCK * 512];
    if (u->blk.read(u->blk.ctx, ide->lba, n, sectors) != 0) { finish(ide, ER_ABRT); return; }
    ide->lba += n;
    ide->left -= n;
    // последний блок: в его конце диск свободен; иначе — «занят», пока не положим следующий
    send_block(ide, sectors, n * 512, ide->left ? ST_BSY : ST_IDLE);
    set_status(ide, ST_IDLE | ST_DRQ);
    raise_irq(ide);
}

static void ata_write_start(pc_ide_t *ide) {
    const uint32_t n = ide->left < ide->block ? ide->left : ide->block;
    ide->hw.buf_start(ide->hw.ctx, (int)(n * 256), ST_BSY);
    set_status(ide, ST_IDLE | ST_DRQ);
}

static void ata_write_block(pc_ide_t *ide) {
    pc_ide_unit_t *u = cur(ide);
    const uint32_t n = ide->left < ide->block ? ide->left : ide->block;
    static uint8_t sectors[MAX_BLOCK * 512];
    ide->hw.buf_get(ide->hw.ctx, ide->words, (int)(n * 256));
    for (uint32_t i = 0; i < n * 256; i++) {
        sectors[2 * i] = (uint8_t)ide->words[i];
        sectors[2 * i + 1] = (uint8_t)(ide->words[i] >> 8);
    }
    if (!u->blk.write || u->blk.write(u->blk.ctx, ide->lba, n, sectors) != 0) { finish(ide, ER_ABRT); return; }
    ide->lba += n;
    ide->left -= n;
    if (ide->left) { ata_write_start(ide); raise_irq(ide); }
    else finish(ide, 0);
}

// Строка в «паспорте» устройства: байты в словах переставлены, хвост — пробелы.
static void id_string(uint16_t *w, const char *text, int words) {
    const int len = (int)strlen(text);
    for (int i = 0; i < words; i++) {
        const char a = 2 * i < len ? text[2 * i] : ' ', b = 2 * i + 1 < len ? text[2 * i + 1] : ' ';
        w[i] = (uint16_t)((uint8_t)a << 8 | (uint8_t)b);
    }
}

// «Паспорт» устройства (IDENTIFY): 256 слов.
static void identify(pc_ide_t *ide, int packet) {
    const pc_ide_unit_t *u = cur(ide);
    uint16_t *w = ide->words;
    memset(w, 0, 512);
    id_string(w + 10, "VDAC4-0001", 10);
    id_string(w + 23, "1.0", 4);
    w[49] = 0x0200;                                 // адресация LBA
    w[51] = 0x0200;                                 // режим обмена PIO 2
    if (packet) {
        w[0] = 0x85C0;                              // ATAPI, привод компакт-дисков, сменный носитель, пакет 12 байт
        id_string(w + 27, "VDAC4 CD-ROM", 20);
    } else {
        const uint32_t chs = (uint32_t)u->cyls * u->heads * u->spt;
        w[0] = 0x0040;                              // несменный диск
        w[1] = u->cyls; w[3] = u->heads; w[6] = u->spt;
        id_string(w + 27, "VDAC4 HARDDISK", 20);
        w[47] = 0x8000 | MAX_BLOCK;                 // столько секторов за блок умеет READ MULTIPLE
        w[53] = 0x0001;                             // слова 54…58 верны
        w[54] = u->cyls; w[55] = u->heads; w[56] = u->spt;
        w[57] = (uint16_t)chs; w[58] = (uint16_t)(chs >> 16);
        w[59] = u->multiple ? (uint16_t)(0x0100 | u->multiple) : 0;
        w[60] = (uint16_t)u->blk.sectors; w[61] = (uint16_t)(u->blk.sectors >> 16);
    }
    ide->hw.buf_put(ide->hw.ctx, w, 256);
    ide->hw.buf_start(ide->hw.ctx, 256, ST_IDLE);
    ide->phase = PH_ATA_IN;
    ide->left = 0;
    set_status(ide, ST_IDLE | ST_DRQ);
    raise_irq(ide);
}

static void ata_command(pc_ide_t *ide, uint8_t cmd) {
    pc_ide_unit_t *u = cur(ide);
    const uint32_t count = ide->count ? ide->count : 256;
    uint32_t lba = 0;
    switch (cmd) {
    case 0xEC: identify(ide, 0); return;
    case 0x20: case 0x21: case 0xC4:                // чтение секторов; C4h — блоками
    case 0x30: case 0x31: case 0xC5:                // запись секторов; C5h — блоками
    case 0x40: case 0x41:                           // проверка чтением
        if ((cmd == 0xC4 || cmd == 0xC5) && !u->multiple) { finish(ide, ER_ABRT); return; }
        if (!ata_address(ide, &lba) || lba + count > u->blk.sectors) { finish(ide, ER_IDNF); return; }
        if (cmd == 0x40 || cmd == 0x41) { finish(ide, 0); return; }
        ide->lba = lba;
        ide->left = count;
        ide->block = (cmd == 0xC4 || cmd == 0xC5) ? u->multiple : 1;
        if (cmd == 0x20 || cmd == 0x21 || cmd == 0xC4) { ide->phase = PH_ATA_IN; ata_read_next(ide); }
        else { ide->phase = PH_ATA_OUT; ata_write_start(ide); }
        return;
    case 0xC6:                                      // сколько секторов в блоке
        if (ide->count > MAX_BLOCK || (ide->count & (ide->count - 1))) { finish(ide, ER_ABRT); return; }
        u->multiple = ide->count;
        finish(ide, 0);
        return;
    case 0x91:                                      // геометрия: головок и секторов на дорожке
        if (ide->count == 0) { finish(ide, ER_ABRT); return; }
        u->heads = (uint16_t)((ide->device & 0x0F) + 1);
        u->spt = ide->count;
        u->cyls = (uint16_t)(u->blk.sectors / ((uint32_t)u->heads * u->spt) > 16383 ? 16383
                              : u->blk.sectors / ((uint32_t)u->heads * u->spt));
        finish(ide, 0);
        return;
    case 0xEF:                                      // свойства: принимаем режим обмена, прочее — отказ
        finish(ide, ide->features == 0x03 ? 0 : ER_ABRT);
        return;
    case 0x90:                                      // самопроверка
        signature(ide);
        ide->phase = PH_IDLE;
        set_status(ide, ST_IDLE);
        raise_irq(ide);
        return;
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE6: case 0xE7:   // питание и сброс кэша: нечего делать
        finish(ide, 0);
        return;
    case 0xE5:                                      // «не спишь?» — диск всегда в работе
        reg(ide, P_COUNT, 0xFF);
        finish(ide, 0);
        return;
    default:
        if ((cmd & 0xF0) == 0x10 || (cmd & 0xF0) == 0x70) { finish(ide, 0); return; }   // к дорожке 0, поиск
        finish(ide, ER_ABRT);
        return;
    }
}

// ------------------------------------------------------------------------------------------ ATAPI

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// Завершение команды ATAPI: key 0 — успех, иначе ошибка запоминается для REQUEST SENSE.
static void atapi_done(pc_ide_t *ide, uint8_t key, uint8_t asc) {
    pc_ide_unit_t *u = cur(ide);
    u->sense_key = key; u->asc = asc; u->ascq = 0;
    ide->phase = PH_IDLE;
    reg(ide, P_COUNT, 0x03);                        // «команда закончена, данных нет»
    reg(ide, P_ERROR, key ? (uint8_t)(key << 4 | ER_ABRT) : 0);
    set_status(ide, key ? (uint8_t)(ST_DRDY | ST_ERR) : ST_IDLE);
    raise_irq(ide);
}

// Отдать очередную часть ответа: не больше, чем просил процессор (limit) и чем входит в буфер.
static void atapi_send(pc_ide_t *ide) {
    uint32_t n = ide->data_len - ide->data_pos;
    if (n > ide->limit) n = ide->limit;
    reg(ide, P_LBA1, (uint8_t)n);                   // сколько байт в этом блоке
    reg(ide, P_LBA2, (uint8_t)(n >> 8));
    reg(ide, P_COUNT, 0x02);                        // «данные к процессору»
    send_block(ide, ide->data + ide->data_pos, n, ST_BSY);
    ide->data_pos += n;
    ide->phase = PH_ATAPI_IN;
    set_status(ide, ST_IDLE | ST_DRQ);
    raise_irq(ide);
}

// Ответ длиной len лежит в ide->data; alloc — сколько байт процессор готов принять.
static void atapi_reply(pc_ide_t *ide, uint32_t len, uint32_t alloc) {
    ide->data_len = len < alloc ? len : alloc;
    ide->data_pos = 0;
    ide->left = 0;
    if (ide->data_len == 0) atapi_done(ide, 0, 0);
    else atapi_send(ide);
}

// Очередной сектор компакт-диска — в ide->data.
static void atapi_read_sector(pc_ide_t *ide) {
    pc_ide_unit_t *u = cur(ide);
    if (u->blk.read(u->blk.ctx, ide->lba, 1, ide->data) != 0) { atapi_done(ide, 0x03, 0x11); return; }   // сбой чтения
    ide->lba++;
    ide->left--;
    ide->data_len = 2048;
    ide->data_pos = 0;
    atapi_send(ide);
}

// Страницы режима (MODE SENSE): привод только читает данные, звук не играет.
static uint32_t mode_pages(uint8_t *p, uint8_t page) {
    uint32_t n = 0;
    if (page == 0x01 || page == 0x3F) { static const uint8_t pg[8] = {0x01, 6, 0, 3, 0, 0, 0, 0}; memcpy(p + n, pg, 8); n += 8; }
    if (page == 0x0D || page == 0x3F) { static const uint8_t pg[8] = {0x0D, 6, 0, 0, 0, 60, 0, 75}; memcpy(p + n, pg, 8); n += 8; }
    if (page == 0x0E || page == 0x3F) {
        static const uint8_t pg[16] = {0x0E, 14, 0x04, 0, 0, 0, 0, 75, 1, 0xFF, 2, 0xFF, 0, 0, 0, 0};
        memcpy(p + n, pg, 16); n += 16;
    }
    if (page == 0x2A || page == 0x3F) {
        // возможности: читает CD-R и CD-RW, лоток, скорость 8x (1378 КБ/с), буфер 128 КБ
        static const uint8_t pg[20] = {0x2A, 18, 0x03, 0, 0x00, 0, 0x29, 0, 0x05, 0x62, 0, 2, 0, 0x80, 0x05, 0x62, 0, 0, 0, 0};
        memcpy(p + n, pg, 20); n += 20;
    }
    return n;
}

// Команда SCSI из пакета.
static void atapi_packet(pc_ide_t *ide, const uint8_t *c) {
    pc_ide_unit_t *u = cur(ide);
    uint8_t *d = ide->data;
    const uint8_t op = c[0];
    uint32_t n;

    // О смене диска программа узнаёт на первой же команде, кроме двух «справочных».
    if (u->attention && op != 0x12 && op != 0x03) {
        u->attention = 0;
        atapi_done(ide, 0x06, 0x28);                // внимание: носитель мог смениться
        return;
    }
    // Командам, которым нужен диск, без него — «нет носителя».
    const int needs_media = op == 0x00 || op == 0x25 || op == 0x28 || op == 0xA8 || op == 0x2B || op == 0x43 ||
                            op == 0xBE || op == 0x42;
    if (needs_media && !u->has_media) { atapi_done(ide, 0x02, 0x3A); return; }

    switch (op) {
    case 0x00:                                      // TEST UNIT READY
    case 0x1B:                                      // START STOP UNIT
    case 0x1E:                                      // PREVENT ALLOW MEDIUM REMOVAL
    case 0x2B:                                      // SEEK
        atapi_done(ide, 0, 0);
        return;
    case 0x03:                                      // REQUEST SENSE: что случилось в прошлой команде
        memset(d, 0, 18);
        d[0] = 0x70; d[2] = u->sense_key; d[7] = 10; d[12] = u->asc; d[13] = u->ascq;
        u->sense_key = 0; u->asc = 0; u->ascq = 0;
        atapi_reply(ide, 18, c[4]);
        return;
    case 0x12:                                      // INQUIRY: кто ты
        memset(d, 0, 36);
        d[0] = 0x05; d[1] = 0x80; d[3] = 0x21; d[4] = 31;
        memcpy(d + 8, "VDAC4   CD-ROM          1.0 ", 28);
        atapi_reply(ide, 36, c[4]);
        return;
    case 0x25:                                      // READ CAPACITY: последний сектор и размер сектора
        put32(d, u->blk.sectors - 1);
        put32(d + 4, 2048);
        atapi_reply(ide, 8, 8);
        return;
    case 0x28: case 0xA8: case 0xBE: {              // READ (10), READ (12), READ CD: секторы данных
        const uint32_t lba = get32(c + 2);
        n = op == 0x28 ? get16(c + 7) : op == 0xA8 ? get32(c + 6) : (uint32_t)c[6] << 16 | get16(c + 7);
        if (op == 0xBE && (c[9] & 0xF8) != 0x10) { atapi_done(ide, 0x05, 0x24); return; }   // только данные сектора
        if (lba + n > u->blk.sectors) { atapi_done(ide, 0x05, 0x21); return; }              // адрес вне диска
        if (n == 0) { atapi_done(ide, 0, 0); return; }
        ide->lba = lba;
        ide->left = n;
        atapi_read_sector(ide);
        return;
    }
    case 0x42:                                      // READ SUB-CHANNEL: звук не играет
        memset(d, 0, 4);
        d[1] = 0x15;
        atapi_reply(ide, 4, get16(c + 7));
        return;
    case 0x43: {                                    // READ TOC: одна дорожка с данными на весь диск
        const int msf = c[1] & 0x02;
        const uint8_t format = (uint8_t)((c[9] >> 6) ? (c[9] >> 6) : (c[2] & 0x0F));
        memset(d, 0, 20);
        if (format == 1) {                          // сведения о сеансе
            put16(d, 10); d[2] = 1; d[3] = 1; d[5] = 0x14; d[6] = 1;
            atapi_reply(ide, 12, get16(c + 7));
            return;
        }
        if (format != 0 || (c[6] > 1 && c[6] != 0xAA)) { atapi_done(ide, 0x05, 0x24); return; }
        n = 4;
        if (c[6] <= 1) {                            // дорожка 1
            d[n + 1] = 0x14; d[n + 2] = 1;
            if (msf) d[n + 6] = 2;                  // 00:02:00
            n += 8;
        }
        d[n + 1] = 0x14; d[n + 2] = 0xAA;           // конец диска
        if (msf) {
            const uint32_t f = u->blk.sectors + 150;
            d[n + 5] = (uint8_t)(f / 4500); d[n + 6] = (uint8_t)(f / 75 % 60); d[n + 7] = (uint8_t)(f % 75);
        } else put32(d + n + 4, u->blk.sectors);
        n += 8;
        put16(d, n - 2); d[2] = 1; d[3] = 1;
        atapi_reply(ide, n, get16(c + 7));
        return;
    }
    case 0x46:                                      // GET CONFIGURATION: профиль «CD-ROM»
        memset(d, 0, 8);
        put32(d, 4); d[7] = 0x08;
        atapi_reply(ide, 8, get16(c + 7));
        return;
    case 0x5A:                                      // MODE SENSE (10)
        memset(d, 0, 8);
        n = mode_pages(d + 8, c[2] & 0x3F);
        if (n == 0) { atapi_done(ide, 0x05, 0x24); return; }
        put16(d, n + 6);
        d[2] = u->has_media ? 0x01 : 0x70;          // вид носителя: диск с данными или привод пуст
        atapi_reply(ide, n + 8, get16(c + 7));
        return;
    case 0xBD:                                      // MECHANISM STATUS
        memset(d, 0, 8);
        atapi_reply(ide, 8, get16(c + 8));
        return;
    default:
        atapi_done(ide, 0x05, 0x20);                // такой команды нет
        return;
    }
}

static void atapi_command(pc_ide_t *ide, uint8_t cmd) {
    pc_ide_unit_t *u = cur(ide);
    u->idle_status = ST_IDLE;                       // после первой команды привод «готов» (после сброса — 0)
    switch (cmd) {
    case 0xA0:                                      // PACKET: дальше процессор пришлёт 12 байт команды
        // сколько байт он берёт за блок, записано в регистры адреса; чётное, не больше буфера
        ide->limit = (uint16_t)(ide->lba2 << 8 | ide->lba1);
        if (ide->limit == 0 || ide->limit > 2048) ide->limit = 2048;
        ide->limit &= ~1u;
        if (ide->limit == 0) ide->limit = 2;
        reg(ide, P_COUNT, 0x01);                    // «жду команду»
        ide->hw.buf_start(ide->hw.ctx, 6, ST_BSY);
        ide->phase = PH_PACKET;
        set_status(ide, ST_IDLE | ST_DRQ);
        return;
    case 0xA1: identify(ide, 1); return;
    case 0x08:                                      // сброс устройства
        signature(ide);
        u->idle_status = 0x00;
        ide->phase = PH_IDLE;
        set_status(ide, 0x00);
        return;
    case 0xEC:                                      // «паспорт диска» у привода: отказ и подпись — так его узнают
        signature(ide);
        ide->phase = PH_IDLE;
        reg(ide, P_ERROR, ER_ABRT);
        set_status(ide, ST_DRDY | ST_ERR);
        raise_irq(ide);
        return;
    case 0xEF: finish(ide, 0); return;
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE5: finish(ide, 0); return;
    default: finish(ide, ER_ABRT); return;
    }
}

// ------------------------------------------------------------------------------------------ общее

// Геометрия диска для программ, которым нужны цилиндры и головки: 16 головок, 63 сектора.
static void default_geometry(pc_ide_unit_t *u) {
    u->heads = 16;
    u->spt = 63;
    u->cyls = (uint16_t)(u->blk.sectors / (16 * 63) > 16383 ? 16383 : u->blk.sectors / (16 * 63));
}

static void soft_reset(pc_ide_t *ide) {
    ide->phase = PH_IDLE;
    for (int i = 0; i < 2; i++) {
        pc_ide_unit_t *u = &ide->unit[i];
        u->multiple = 0;
        u->signature = 1;
        u->idle_status = u->type == PC_IDE_DISK ? ST_IDLE : 0x00;
        if (u->type == PC_IDE_DISK) default_geometry(u);
    }
    signature(ide);
    set_status(ide, cur(ide)->type == PC_IDE_NONE ? 0x00 : cur(ide)->idle_status);
}

void pc_ide_init(pc_ide_t *ide, const pc_hw_t *hw) {
    memset(ide, 0, sizeof(*ide));
    ide->hw = *hw;
}

void pc_ide_attach(pc_ide_t *ide, int unit, int type, const pc_blk_t *blk) {
    pc_ide_unit_t *u = &ide->unit[unit & 1];
    memset(u, 0, sizeof(*u));
    u->type = (uint8_t)type;
    if (blk) { u->blk = *blk; u->has_media = 1; }
    if (type == PC_IDE_DISK) { default_geometry(u); u->idle_status = ST_IDLE; }
}

void pc_ide_insert(pc_ide_t *ide, int unit, const pc_blk_t *blk) {
    pc_ide_unit_t *u = &ide->unit[unit & 1];
    if (u->type != PC_IDE_CDROM) return;
    u->has_media = blk != NULL;
    if (blk) u->blk = *blk;
    u->attention = 1;
}

void pc_ide_reset(pc_ide_t *ide) {
    ide->sel = 0;
    ide->device = 0xA0;
    ide->control = 0;
    ide->reset_seen = 0;
    reg(ide, P_DEV, 0xA0);
    soft_reset(ide);
}

void pc_ide_select(pc_ide_t *ide, uint8_t value) {
    ide->device = value;
    ide->sel = (value >> 4) & 1;
    reg(ide, P_DEV, value);
    // У каждого устройства после сброса своя подпись в регистрах адреса; программа читает её, выбрав
    // устройство. Регистры у нас общие, поэтому подпись выбранного кладём заново.
    if (ide->phase == PH_IDLE && cur(ide)->signature) signature(ide);
    // статус — выбранного устройства; пустое место отвечает нулём
    if (ide->phase == PH_IDLE) set_status(ide, cur(ide)->type == PC_IDE_NONE ? 0x00 : cur(ide)->idle_status);
}

void pc_ide_write(pc_ide_t *ide, uint16_t port, uint8_t value) {
    switch (port) {
    case P_ERROR: ide->features = value; break;
    // запись в регистр счётчика или адреса стирает подпись сброса у обоих устройств: регистры на шине общие
    case P_COUNT: ide->count = value; ide->unit[0].signature = ide->unit[1].signature = 0; break;
    case P_LBA0:  ide->lba0 = value; ide->unit[0].signature = ide->unit[1].signature = 0; break;
    case P_LBA1:  ide->lba1 = value; ide->unit[0].signature = ide->unit[1].signature = 0; break;
    case P_LBA2:  ide->lba2 = value; ide->unit[0].signature = ide->unit[1].signature = 0; break;
    case P_CTL:
        ide->control = value;
        // сброс: бит 2 поставили и сняли
        if (value & 0x04) { ide->reset_seen = 1; ide->phase = PH_IDLE; set_status(ide, ST_BSY); }
        else if (ide->reset_seen) { ide->reset_seen = 0; soft_reset(ide); }
        break;
    case P_CMD:
        ide->hw.irq_drop(ide->hw.ctx, 14);          // новая команда снимает прежний запрос прерывания
        // ПЛИС уже поставила «занят». Пустое место на канале молчит: статус 0, прерывания нет.
        ide->cmd = value;
        if (cur(ide)->type == PC_IDE_NONE) { ide->phase = PH_IDLE; set_status(ide, 0x00); }
        else if (cur(ide)->type == PC_IDE_DISK) ata_command(ide, value);
        else atapi_command(ide, value);
        break;
    default: break;
    }
}

void pc_ide_block_done(pc_ide_t *ide, int host_wrote) {
    switch (ide->phase) {
    case PH_ATA_IN:                                 // процессор выбрал блок секторов
        if (!host_wrote) { if (ide->left) ata_read_next(ide); else ide->phase = PH_IDLE; }
        break;
    case PH_ATA_OUT:                                // процессор наполнил блок
        if (host_wrote) ata_write_block(ide);
        break;
    case PH_PACKET:                                 // пришли 12 байт команды
        if (host_wrote) {
            uint8_t c[12];
            ide->hw.buf_get(ide->hw.ctx, ide->words, 6);
            for (int i = 0; i < 6; i++) { c[2 * i] = (uint8_t)ide->words[i]; c[2 * i + 1] = (uint8_t)(ide->words[i] >> 8); }
            atapi_packet(ide, c);
        }
        break;
    case PH_ATAPI_IN:                               // процессор выбрал часть ответа
        if (!host_wrote) {
            if (ide->data_pos < ide->data_len) atapi_send(ide);
            else if (ide->left) atapi_read_sector(ide);
            else atapi_done(ide, 0, 0);
        }
        break;
    default: break;
    }
}
