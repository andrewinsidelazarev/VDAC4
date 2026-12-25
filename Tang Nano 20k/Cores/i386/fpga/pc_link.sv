// SPDX-License-Identifier: Apache-2.0
//
// LINK ядра ПК для VDAC4 (22.12.2026): регистры и окна, через которые ESP ведёт машину.
//
// Общая часть — как у всех ядер VDAC4 (её знает прошивка ESP): слово 00 — метка, 01 — версия, 3C — возврат
// в слот 0, 40…42 и окно 0800h — мост карты microSD Tang, 30…36 и окно 0C00h — меню поверх картинки.
//
// Своя часть (номера слов; адрес байта — номер × 4):
//   50  управление: [0] процессор ПК отпущен, [1] линия A20 контроллера клавиатуры, [2] видео включено;
//       запись с [8] = 1 — импульс сброса процессора ПК. Чтение: ещё [30] память очищена, [29] видео в захвате
//   51  состояние (чтение): [31] процессор ждёт ответа порта, [30] память очищена, [29] мост занят,
//       [28] идёт блок диска, [24:16] куда ляжет следующее событие кольца, [8:0] докуда ESP его дочитал
//   52  запрос «с ожиданием» (чтение): [31] есть, [30] запись, [25:16] порт, [7:0] байт
//   53  ответ на запрос (запись): [7:0] байт для чтения; запись любого слова снимает ожидание
//   54  указатель чтения кольца (запись): ESP сообщает, докуда дочитал
//   55  запросы прерываний (запись): единица в бите n — импульс IRQ n (IRQ 0 и 2 заняты в ПЛИС);
//       единица в бите 16 + n — снять запрос IRQ n, если его ещё не обслужили
//   56  буфер диска: запись — управление pc_blkbuf, чтение — его состояние
//   57  статус диска (запись)
//   58  мост памяти: адрес в SDRAM (байтовый)
//   59  мост памяти, команда (запись): [31:16] номер команды (прошлый + 1), [15] запись, [9:0] число слов;
//       чтение — номер последней выполненной. Чтение из памяти идёт пачками по 8 слов.
//   5A  мост памяти, состояние (чтение): [1] команда отвергнута, [0] занят
//   5B  время (чтение): 24 бита, единица 8 мкс — по нему ESP разворачивает метки событий
//   5C  буфер сетевой карты (запись) — управление вторым pc_blkbuf, как 56 у диска
//   5D  кадр перед TMDS, бит 9 — 480 строк, 8 — есть свет, 7:0 — счётчик VS
// Окна: 1000h…13FFh — таблица портов (запись); 1400h…15FFh — буфер моста памяти, 512 слов;
//       1800h…19FFh — кольцо событий (чтение); 1C00h…1FFFh — буфер диска, 1024 слова по 16 бит;
//       буфер сетевой карты, 1024 слова по 16 бит: запись — 2000h…23FFh, чтение — 1000h…13FFh (адрес чтения
//       короче адреса записи на 5 бит, а таблицу портов, что лежит по 1000h, читать незачем).
`default_nettype none
module pc_link (
    input  wire        sck, cs_n,
    input  wire [3:0]  io_in,
    output wire [3:0]  io_out,
    output wire        io_oe,
    input  wire        clk, rst_n,
    output reg         boot_req = 1'b0,
    // меню поверх картинки
    output wire        osd_wr,
    output wire [8:0]  osd_addr,
    output wire [31:0] osd_data,
    output reg         osd_show = 1'b0,
    output reg  [5:0]  osd_sel = 6'd63,
    output reg  [29:0] osd_band = 30'd0, osd_rule = 30'd0,
    output reg  [31:0] osd_bar = 32'd0,
    output reg  [2:0]  picture_size = 3'd1,
    // microSD Tang
    output wire        sd_cs_n, sd_sck, sd_mosi,
    input  wire        sd_miso,
    // машина
    output reg         esp_run = 1'b0,
    output reg         esp_reset = 1'b0,
    output reg         kbc_a20 = 1'b1,
    output reg         video_enabled = 1'b1,
    output reg  [15:0] esp_irq = 16'd0,
    output reg  [15:0] esp_irq_drop = 16'd0,
    input  wire        ram_ready,
    input  wire [9:0]  raster_diag,
    input  wire        video_locked,
    input  wire        video_lost,         // 1 — LOCK ФАПЧ HDMI хоть раз пропадал после включения
    input  wire        sys_lost,           // 1 — то же у ФАПЧ процессора и памяти
    // диспетчер портов
    output wire        tab_we,
    output wire [9:0]  tab_wa,
    output wire [17:0] tab_wd,
    output wire [8:0]  ring_ra,
    input  wire [31:0] ring_rd,
    input  wire [8:0]  ring_wp,
    output reg  [8:0]  ring_rp = 9'd0,
    input  wire [31:0] wait_word,
    output reg         resp_stb = 1'b0,
    output reg  [7:0]  resp_data = 8'd0,
    input  wire [23:0] now,
    // буфер диска
    output wire        buf_ctl_we,
    output wire [31:0] buf_ctl_d,
    output wire        buf_st_we,
    output wire [7:0]  buf_st_d,
    output wire        buf_mem_we,
    output wire [9:0]  buf_mem_wa,
    output wire [15:0] buf_mem_wd,
    output wire [9:0]  buf_ra,
    input  wire [15:0] buf_rd,
    input  wire [31:0] buf_state,
    // буфер сетевой карты: данные, адрес и номер слова — общие с буфером диска
    output wire        net_ctl_we,
    output wire        net_mem_we,
    input  wire [15:0] net_rd,
    // мост памяти
    output reg         dma_req = 1'b0,
    output reg         dma_wr = 1'b0,
    output reg  [22:0] dma_addr = 23'd0,
    output wire [31:0] dma_data,
    input  wire        dma_grant, dma_done,
    input  wire [31:0] mem_word
);
    wire        wr_stb;
    wire [17:0] wr_addr;
    wire [31:0] wr_data;
    wire [12:0] rd_addr;
    reg  [31:0] rd_data;
    next_qspi qspi(.sck(sck), .cs_n(cs_n), .io_in(io_in), .io_out(io_out), .io_oe(io_oe),
        .clk(clk), .rst_n(rst_n), .wr_stb(wr_stb), .wr_addr(wr_addr), .wr_data(wr_data),
        .rd_addr(rd_addr), .rd_data(rd_data));

    assign osd_wr   = wr_stb && wr_addr >= 18'h0c00 && wr_addr < 18'h0e00;
    assign osd_addr = wr_addr[8:0];
    assign osd_data = wr_data;

    wire [31:0] sd_ctrl_rd, sd_ptr_rd, sd_stat, sd_rx_q;
    fb_sdspi #(.CLK_KHZ(30938)) sdspi(.clk(clk), .rst_n(rst_n),
        .sd_cs_n(sd_cs_n), .sd_sck(sd_sck), .sd_mosi(sd_mosi), .sd_miso(sd_miso),
        .ctrl_we(wr_stb && wr_addr == 18'h40), .ptr_we(wr_stb && wr_addr == 18'h41),
        .cmd_we(wr_stb && wr_addr == 18'h42), .wdata(wr_data),
        .ctrl_rd(sd_ctrl_rd), .ptr_rd(sd_ptr_rd), .status(sd_stat),
        .tx_we(wr_stb && wr_addr[17:9] == 9'd4), .tx_waddr(wr_addr[8:0]), .tx_wdata(wr_data),
        .rd_clk(sck), .rd_addr(rd_addr[8:0]), .rd_q(sd_rx_q));

    // ---------------------------------------------------------------- диспетчер портов и буфер диска
    assign tab_we     = wr_stb && wr_addr >= 18'h1000 && wr_addr < 18'h1400;
    assign tab_wa     = wr_addr[9:0];
    assign tab_wd     = wr_data[17:0];
    assign ring_ra    = rd_addr[8:0];
    assign buf_ctl_we = wr_stb && wr_addr == 18'h56;
    assign buf_ctl_d  = wr_data;
    assign buf_st_we  = wr_stb && wr_addr == 18'h57;
    assign buf_st_d   = wr_data[7:0];
    assign buf_mem_we = wr_stb && wr_addr >= 18'h1c00 && wr_addr < 18'h2000;
    assign buf_mem_wa = wr_addr[9:0];
    assign buf_mem_wd = wr_data[15:0];
    assign buf_ra     = rd_addr[9:0];
    assign net_ctl_we = wr_stb && wr_addr == 18'h5c;
    assign net_mem_we = wr_stb && wr_addr[17:10] == 8'h08;

    // ---------------------------------------------------------------- регистры
    reg [31:0] scratch = 32'd0;
    reg [1:0]  lock_s = 2'd0;
    always @(posedge clk) lock_s <= {lock_s[0], video_locked};
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            scratch <= 32'd0; boot_req <= 1'b0; osd_show <= 1'b0; osd_sel <= 6'd63; osd_band <= 30'd0; osd_rule <= 30'd0;
            osd_bar <= 32'd0; picture_size <= 3'd1;
            esp_run <= 1'b0; esp_reset <= 1'b0; kbc_a20 <= 1'b1; video_enabled <= 1'b1; esp_irq <= 16'd0; esp_irq_drop <= 16'd0;
            ring_rp <= 9'd0; resp_stb <= 1'b0; resp_data <= 8'd0;
        end else begin
            esp_reset <= 1'b0;
            esp_irq   <= 16'd0;
            esp_irq_drop <= 16'd0;
            resp_stb  <= 1'b0;
            if (wr_stb) case (wr_addr)
                18'h0f: scratch <= wr_data;
                18'h21: if (wr_data[31:16] == 16'h535a && wr_data[2:1] == 0) picture_size <= wr_data[2:0];
                18'h30: begin osd_show <= wr_data[0]; osd_sel <= wr_data[13:8]; end
                18'h34: osd_band <= wr_data[29:0];
                18'h35: osd_rule <= wr_data[29:0];
                18'h36: osd_bar <= wr_data;
                18'h3c: if (wr_data == 32'h424f4f54) boot_req <= 1'b1;
                18'h50: begin
                    esp_run <= wr_data[0]; kbc_a20 <= wr_data[1]; video_enabled <= wr_data[2];
                    esp_reset <= wr_data[8];
                end
                18'h53: begin resp_stb <= 1'b1; resp_data <= wr_data[7:0]; end
                18'h54: ring_rp <= wr_data[8:0];
                18'h55: begin esp_irq <= wr_data[15:0]; esp_irq_drop <= wr_data[31:16]; end
                default: ;
            endcase
        end
    end

    // ---------------------------------------------------------------- мост памяти
    // ESP читает и пишет память ПК через буфер на 512 слов: BIOS перед пуском, данные цифрового звука на ходу.
    // Запись идёт мимо защиты ПЗУ — так BIOS и попадает в «ПЗУ» ПК.
    reg [31:0] bbuf [0:511];
    reg [31:0] bq = 32'd0, bbuf_host = 32'd0;
    reg [22:0] br_base = 23'd0;
    reg [9:0]  br_count = 10'd0;
    reg [9:0]  br_idx = 10'd0;
    reg [2:0]  br_got = 3'd0;
    reg [2:0]  br_st = 3'd0;
    reg        br_busy = 1'b0, br_err = 1'b0, br_write = 1'b0;
    reg [15:0] br_done = 16'd0, br_seq = 16'd0;
    wire       link_bw = wr_stb && wr_addr >= 18'h1400 && wr_addr < 18'h1600 && !br_busy;
    wire       fsm_bw  = br_st == 3'd2 && dma_done;
    // Один порт памяти на запись и чтение автомата (в такт записи чтения нет), второй — чтение ESP.
    // Запись идёт из регистров, тактом позже (23.12.2026): прямой путь «слово SDRAM → блочная память» через выборку,
    // разрешение и адрес портил данные в ядрах Next и Amiga при чистом отчёте о времени. Через этот буфер ESP берёт
    // из памяти ПК цифровой звук (Sound Blaster). Читает она его после конца команды — слово уже на месте.
    reg        bw_we = 1'b0;
    reg [8:0]  bw_addr = 9'd0;
    reg [31:0] bw_data = 32'd0;
    always @(posedge clk) begin
        bw_we   <= link_bw || fsm_bw;
        bw_addr <= link_bw ? wr_addr[8:0] : br_idx[8:0];
        bw_data <= link_bw ? wr_data : mem_word;
    end
    wire [8:0] b_addr = bw_we ? bw_addr : br_idx[8:0];
    always @(posedge clk) begin
        if (bw_we) bbuf[b_addr] <= bw_data;
        else bq <= bbuf[b_addr];
    end
    always @(posedge sck) bbuf_host <= bbuf[rd_addr[8:0]];
    assign dma_data = bq;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            br_base <= 23'd0; br_count <= 10'd0; br_idx <= 10'd0; br_got <= 3'd0; br_st <= 3'd0;
            br_busy <= 1'b0; br_err <= 1'b0; br_write <= 1'b0; br_done <= 16'd0; br_seq <= 16'd0;
            dma_req <= 1'b0; dma_wr <= 1'b0; dma_addr <= 23'd0;
        end else begin
            if (wr_stb && wr_addr == 18'h58 && !br_busy) br_base <= {wr_data[22:2], 2'b00};
            // Команда с номером «прошлый + 1»; повтор уже выполненной не мешает, прочее — ошибка.
            if (wr_stb && wr_addr == 18'h59 && wr_data[31:16] != br_done) begin
                if (!br_busy && wr_data[31:16] == br_done + 16'd1 && wr_data[9:0] != 10'd0 && wr_data[9:0] <= 10'd512) begin
                    br_seq <= wr_data[31:16]; br_write <= wr_data[15]; br_count <= wr_data[9:0];
                    br_busy <= 1'b1; br_err <= 1'b0; br_idx <= 10'd0; br_st <= 3'd1;
                end else br_err <= 1'b1;
            end
            if (dma_grant) dma_req <= 1'b0;
            case (br_st)
                // очередной запрос: чтение — 8 слов, запись — слово из буфера (bq готово через такт)
                3'd1: begin
                    br_got <= 3'd0;
                    br_st  <= br_write ? 3'd3 : 3'd2;
                    if (!br_write) begin dma_req <= 1'b1; dma_wr <= 1'b0; dma_addr <= br_base + {11'd0, br_idx, 2'b00}; end
                end
                // чтение: на каждое слово — такт dma_done; слово кладётся в буфер (fsm_bw)
                3'd2: if (dma_done) begin
                    br_idx <= br_idx + 10'd1;
                    br_got <= br_got + 3'd1;
                    if (br_got == 3'd7) br_st <= (br_idx + 10'd1 >= br_count) ? 3'd6 : 3'd1;
                end
                // запись: bq — слово br_idx
                3'd3: br_st <= 3'd4;
                3'd4: begin dma_req <= 1'b1; dma_wr <= 1'b1; dma_addr <= br_base + {11'd0, br_idx, 2'b00}; br_st <= 3'd5; end
                3'd5: if (dma_done) begin
                    br_idx <= br_idx + 10'd1;
                    br_st  <= (br_idx + 10'd1 >= br_count) ? 3'd6 : 3'd3;
                end
                3'd6: begin br_busy <= 1'b0; br_done <= br_seq; dma_wr <= 1'b0; br_st <= 3'd0; end
                default: ;
            endcase
        end
    end

    // ---------------------------------------------------------------- чтение
    always @* begin
        rd_data = 32'd0;
        if      (rd_addr >= 13'h1c00)                      rd_data = {16'd0, buf_rd};
        else if (rd_addr >= 13'h1800 && rd_addr < 13'h1a00) rd_data = ring_rd;
        else if (rd_addr >= 13'h1400 && rd_addr < 13'h1600) rd_data = bbuf_host;
        else if (rd_addr >= 13'h1000 && rd_addr < 13'h1400) rd_data = {16'd0, net_rd};
        else if (rd_addr >= 13'h0800 && rd_addr < 13'h0a00) rd_data = sd_rx_q;
        else case (rd_addr)
            13'h00: rd_data = 32'h56444334;
            13'h01: rd_data = 32'h080D0003;        // ПК 386, ядро 0.13.3, 95/100% HDMI Graphics, 480p59,94
            13'h02: rd_data = {30'b0, boot_req, 1'b0};
            13'h0a: rd_data = 32'd30938;
            13'h0f: rd_data = scratch;
            13'h21: rd_data = {16'h535a, 13'b0, picture_size};
            13'h30: rd_data = {16'h4f53, 2'b0, osd_sel, 7'b0, osd_show};
            13'h34: rd_data = {2'b0, osd_band};
            13'h35: rd_data = {2'b0, osd_rule};
            13'h36: rd_data = osd_bar;
            13'h40: rd_data = sd_ctrl_rd;
            13'h41: rd_data = sd_ptr_rd;
            13'h42: rd_data = sd_stat;
            13'h50: rd_data = {1'b0, ram_ready, lock_s[1], video_lost, sys_lost, 24'd0, video_enabled, kbc_a20, esp_run};
            13'h51: rd_data = {wait_word[31], ram_ready, br_busy, buf_state[31], 3'b0, ring_wp, 7'b0, ring_rp};
            13'h52: rd_data = wait_word;
            13'h54: rd_data = {7'b0, ring_wp, 7'b0, ring_rp};
            13'h56: rd_data = buf_state;
            13'h58: rd_data = {9'b0, br_base};
            13'h59: rd_data = {16'b0, br_done};
            13'h5a: rd_data = {30'b0, br_err, br_busy};
            13'h5d: rd_data = {22'd0, raster_diag};
            13'h5b: rd_data = {8'b0, now};
            default: ;
        endcase
    end
endmodule
`default_nettype wire
