/* SPDX-License-Identifier: Apache-2.0
 * Приём файла WC в PSRAM до переключения FPGA. Дополнительная CRC16 защищает
 * смещение и данные; одинаковый повтор пакета не добавляется второй раз. */
/* MD.ELF: проверка — md_file_check (app.c: rom_check), предел — NES_ROM_MAX там же */
static uint8_t *rom_data;
static size_t rom_size, rom_received;
static int rom_ready;
static int rom_head_done;        /* MD.ELF 1.2: заголовок принятого с карты Evo уже проверен (0 — ещё нет, -1 — отказ) */
static volatile int snap_rx;      /* snapshot.h: 0x77…0x79 несут .sst с карты Evo, не образ */

static uint16_t rom_crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xffff;
    while (n--) {
        crc ^= (uint16_t)*p++ << 8;
        for (unsigned b = 0; b < 8; ++b)
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

static uint32_t rom_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void rom_discard(void)
{
    if (rom_data) core->free(rom_data);
    rom_data = NULL;
    rom_size = rom_received = 0;
    rom_ready = 0;
}

/* MD.ELF 1.8: порции DMA до 8 КБ вместо пакетов по 512 байт (плагин VDAC4 Cores 0.28, прошивка ESP 0.1.121+, ABI 1.13).
   Пакет — это чтение сектора, CRC16 на Z80, отправка и ожидание ответа: около 16 мс, ROM 2 МБ — больше минуты.
   Порция — одно чтение 16 секторов и одна передача DMA. Ответ на 0x77 — шесть байт: последний — «порции
   можно»; плагин старше 0.28 его не смотрит и шлёт пакеты. Порция: 0x7A [смещение LE32][XOR данных][данные];
   суммы канала у неё нет, поэтому XOR. Ответ 0xFA такой же, как у пакета; ноль — плагин шлёт порцию ещё раз. */
static int rom_raw_ok(void)
{
    static int allowed;                           /* разрешение прошивка снимет сама при выгрузке слоя */
    if (!allowed)
        allowed = core->size >= offsetof(zm_core_t, link_media) + sizeof core->link_media &&
                  core->link_media && core->link_media(0x7a, 0x7a) == ZM_OK;
    return allowed;
}

/* Кусок файла по порядку. Повтор уже принятого куска — тоже «да»: у плагина потерялся ответ.
   Заголовок проверяется, как только пришли первые 512 байт (или весь короткий файл): чужой образ отвергается
   сразу, плагин после трёх отказов бросает передачу. */
static int rom_part(size_t at, const uint8_t *data, size_t count)
{
    if (at > rom_received || count > rom_size - at) return 0;
    if (at < rom_received) return count <= rom_received - at && !memcmp(rom_data + at, data, count);
    memcpy(rom_data + at, data, count);
    rom_received += count;
    if (!snap_rx && !rom_head_done && rom_received >= (rom_size < 0x200u ? rom_size : 0x200u)) {
        const char *error = rom_check(rom_data, rom_size);
        if (error) { fail(error); rom_head_done = -1; return 0; }
        rom_head_done = 1;
    }
    return 1;
}

/* Вызывается только из command, пока worker не загружает и не исполняет ядро. */
static int rom_receive(uint8_t cmd, const uint8_t *p, uint16_t n)
{
    if (state == 2 && evo_rom_wait) { core->mutex_lock(lock); input_ms = core->millis(); core->mutex_unlock(lock); }
    uint8_t reply[6] = {0};
    const uint16_t reply_n = cmd == 0x77 ? 6 : 5;
    /* во время игры — только образ, который меню (game_menu.h) просило с карты Evo */
    const int in_game = state == 2 && evo_rom_wait;
    const int idle = state == 0 || state == 3 || state == 255 || in_game;
    if (!idle) {
        core->reply(cmd | 0x80, reply, reply_n);
        return ZM_OK;
    }
    if (cmd == 0x77 && n == 4) {
        const uint32_t size = rom_u32(p);
        if (size >= 16 && size <= NES_ROM_MAX) {
            rom_discard();
            rom_data = core->alloc(size, ZM_MEM_PSRAM);
            if (rom_data) {
                rom_size = size;
                rom_head_done = 0;
                error_text[0] = 0;
                if (!in_game) state = 0;
                reply[0] = 1;
                reply[5] = (uint8_t)rom_raw_ok();
            } else fail("Not enough PSRAM for cartridge");
        } else fail("Invalid cartridge file size");
    } else if (cmd == 0x78 && n > 6 && n <= 518 && rom_data && !rom_ready && rom_head_done >= 0) {
        const size_t at = rom_u32(p), count = n - 6u;
        const uint16_t expected = (uint16_t)p[n-2] | (uint16_t)p[n-1] << 8;
        if (rom_crc16(p, n-2) == expected) reply[0] = (uint8_t)rom_part(at, p + 4, count);
    } else if (cmd == 0x7a && n > 5 && rom_data && !rom_ready && rom_head_done >= 0) {
        uint8_t x = p[4];
        for (size_t i = 5; i < n; i++) x ^= p[i];
        if (!x) reply[0] = (uint8_t)rom_part(rom_u32(p), p + 5, n - 5u);
    } else if (cmd == 0x79 && n == 0 && rom_data && rom_received == rom_size) {
        const char *error = snap_rx ? NULL : rom_check(rom_data, rom_size);
        if (snap_rx) { rom_ready = 1; reply[0] = 1; }
        else if (error) fail(error);
        else if (in_game || save_prepare(rom_data,rom_size,0)) { rom_ready = 1; reply[0] = 1; }
    }
    wr32(reply + 1, (uint32_t)rom_received);
    core->reply(cmd | 0x80, reply, reply_n);
    return ZM_OK;
}
