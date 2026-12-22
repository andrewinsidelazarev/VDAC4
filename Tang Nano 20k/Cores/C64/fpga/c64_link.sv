// SPDX-License-Identifier: GPL-3.0-or-later
// LINK ядра Commodore 64 VDAC4 (14.11.2026): ведомый QSPI next_qspi, домен машины 33 МГц. По образцу md_link.
// Общие с ядрами NES и MD адреса (номера слов): 00 метка VDC4, 01 VERSION, 02 {boot, ошибка}, 0f проба,
// 21 размер картинки {535A, size}, 30 меню {show, sel}, 31 пауза, 34/35/36 оформление меню, 37 строки меню шрифтом
// C64 (имена PETSCII, ядро 0.3),
// 3c BOOT (424F4F54 — назад в слот 0), 40–42 и окно 800–9ff — мост к microSD Tang (fb_sdspi),
// 0c00–0dff — текст меню (nes_osd).
//
// Своё у C64 — всё, что можно, делает ESP (C64.ELF):
//   50 W/R управление: [0] машина работает (0 — сброс), [1] NTSC, [2] SID 8580 (чтение OSC3/ENV3 — sid_rb),
//      [6:4] второй SID: 0 — нет (обе половины — одни записи), 1 — $DE00, 2 — $D420, 3 — $D500, 4 — $DF00
//      (sid_mode FPGA64).
//   52 W/R джойстики {порт 1 [14:8], порт 2 [6:0]}: [0] вверх, [1] вниз, [2] влево, [3] вправо, [4] огонь,
//      1 — нажато. Клавиатуру и Kempston в джойстик раскладывает ESP.
//   53 R состояние {развёртка подстроена [31], машина работает [30], диагностика [29:16], кадров C64 [15:0]}.
//   54 W событие клавиатуры: [7] отпущена, [6:0] код HID (модификаторы E0–E7 — 68–6F, как fpga64_keyboard
//      C64Nano); очередь на 16 событий, в клавиатуру — по одному раз в 32 мкс. R — событий в очереди.
//   Мост SDRAM (ОЗУ C64 и прочее — ESP загружает): 58 W/R адрес байта [22:0] для пакета; 59 W {seq[31:16],
//      запись[15], слов[6:0] (1..64)}, R последний выполненный seq; 5a R {ошибка[1], занят[0]};
//   1400–143f W/R буфер пакета (64 слова, по 4 байта: младший — первый). Доступ — в тактах ввода-вывода
//   машины (io_cycle FPGA64, байт за такт C64); на стоянке машины — тоже (окно по preCycle, prepare.py правка 3).
//   Дисковод 1541 (15.11.2026): образ D64 ESP кладёт мостом в SDRAM с 100000; блоки по 512 байт (lba
//   mist_sd_card) дисковод берёт оттуда сам, тем же автоматом моста (байт за такт ввода-вывода, дорожка — ~6 мс).
//      5b W/R {выключен[3], G64[2], защита записи[1], диск вставлен[0]}; запись — смена диска (disk_change,
//      когда дисковод не в сбросе). Новый образ: 5b = 0, образ мостом, затем 5b = 1.
//      5c R {блоков с запуска [31:16], 3'b0, дорожка изменена и не выгружена[12], блок идёт[11], светодиод[10],
//         мотор[9], 2'b0, дорожка ×2 [6:0]}.
//      5d R {16'b0, записано блоков с запуска [15:0]} (ядро 0.5, 22.11.2026): образ в SDRAM изменился — C64.ELF
//         пишет его на карту.
//   Звук: 08 R {обороты [31:16], 6'b0, указатель записи в коде Грея [9:0]}, 09 R 1024, 0a R 33000 (такт машины,
//   кГц), 0b R время C64 в тактах [23:0] (на стоянке стоит), 1800–1bff R кольцо событий c64_snd_events.
`default_nettype none
module c64_link(
    input  wire        sck, cs_n, input wire [3:0] io_in,
    output wire [3:0]  io_out, output wire io_oe,
    input  wire        clk, rst_n,
    output reg         boot_req=0,
    // меню
    output wire        osd_wr, output wire [8:0] osd_addr, output wire [31:0] osd_data,
    output reg         osd_show=0, output reg [5:0] osd_sel=6'd63,
    output reg [29:0]  osd_band=0, osd_rule=0, output reg [31:0] osd_bar=0,
    output reg [29:0]  osd_c64=0,        // строки меню шрифтом C64
    output reg [2:0]   picture_size=0,   // [1:0] — 100/95/90 %, [2] — 16:9
    // microSD Tang
    output wire        sd_cs_n, sd_sck, sd_mosi, input wire sd_miso,
    // машина
    output reg [15:0]  ctrl=0,
    output reg [13:0]  joys=0,
    output reg         pause=0,
    output reg  [7:0]  key=0,            // fpga64_keyboard: usb_key и строб (меняется на событие)
    output reg         key_strobe=0,
    input  wire        frame,            // начало кадра C64 (меняется)
    input  wire        video_locked,     // домен HDMI
    input  wire [13:0] diag,
    // звук
    input  wire        snd_push, input wire [31:0] snd_word,
    input  wire [23:0] snd_time,
    // мост SDRAM (такты ввода-вывода машины)
    input  wire        io_cycle,
    output reg         h_ce=0, output reg h_we=0,
    output reg [22:0]  h_addr=0,
    output reg  [7:0]  h_d=0,
    input  wire  [7:0] h_q,
    // дисковод 1541 (c1541_sd: mist_sd_card просит блоки по 512 байт)
    output reg  [3:0]  disk_ctrl=0,
    output wire        disk_change,
    input  wire        drive_reset,
    input  wire [31:0] d_lba,
    input  wire        d_rd, d_wr,
    output reg         d_ack=0,
    output reg  [8:0]  d_buff_addr=0,
    output reg  [7:0]  d_buff_dout=0,
    output reg         d_buff_wr=0,
    input  wire  [7:0] d_buff_din,
    input  wire  [6:0] d_track,
    input  wire        d_mtr, d_led, d_dirty
);
wire wr_stb;
wire [17:0] wr_addr;
wire [31:0] wr_data;
wire [12:0] rd_addr;
reg [31:0] rd_data;
next_qspi qspi(.sck(sck), .cs_n(cs_n), .io_in(io_in), .io_out(io_out), .io_oe(io_oe),
    .clk(clk), .rst_n(rst_n), .wr_stb(wr_stb), .wr_addr(wr_addr), .wr_data(wr_data),
    .rd_addr(rd_addr), .rd_data(rd_data));

assign osd_wr=wr_stb && wr_addr>=18'h0c00 && wr_addr<18'h0e00;
assign osd_addr=wr_addr[8:0];
assign osd_data=wr_data;

wire [31:0] sd_ctrl_rd, sd_ptr_rd, sd_stat, sd_rx_q;
fb_sdspi #(.CLK_KHZ(33000)) sdspi(.clk(clk), .rst_n(rst_n),
    .sd_cs_n(sd_cs_n), .sd_sck(sd_sck), .sd_mosi(sd_mosi), .sd_miso(sd_miso),
    .ctrl_we(wr_stb && wr_addr==18'h40), .ptr_we(wr_stb && wr_addr==18'h41),
    .cmd_we(wr_stb && wr_addr==18'h42), .wdata(wr_data),
    .ctrl_rd(sd_ctrl_rd), .ptr_rd(sd_ptr_rd), .status(sd_stat),
    .tx_we(wr_stb && wr_addr[17:9]==9'd4), .tx_waddr(wr_addr[8:0]), .tx_wdata(wr_data),
    .rd_clk(sck), .rd_addr(rd_addr[8:0]), .rd_q(sd_rx_q));

// --- регистры ---
reg [31:0] scratch=0;
reg [15:0] frames=0;
reg frame_d=0;
reg [1:0] lock_s=0;
always @(posedge clk) lock_s<={lock_s[0],video_locked};
reg [13:0] diag_s0=0, diag_s=0;
always @(posedge clk) begin diag_s0<=diag; diag_s<=diag_s0; end
always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
        scratch<=0; boot_req<=0; osd_show<=0; osd_sel<=6'd63; osd_band<=0; osd_rule<=0; osd_bar<=0; osd_c64<=0;
        picture_size<=0; ctrl<=0; joys<=0; pause<=0; frames<=0; frame_d<=0;
    end else begin
        frame_d<=frame;
        if (frame_d!=frame) frames<=frames+16'd1;
        if (wr_stb) case (wr_addr)
            18'h0f: scratch<=wr_data;
            18'h21: if (wr_data[31:16]==16'h535a) picture_size<=wr_data[2:0];
            18'h30: begin osd_show<=wr_data[0]; osd_sel<=wr_data[13:8]; end
            18'h31: pause<=wr_data[0];
            18'h34: osd_band<=wr_data[29:0];
            18'h35: osd_rule<=wr_data[29:0];
            18'h36: osd_bar<=wr_data;
            18'h37: osd_c64<=wr_data[29:0];
            18'h3c: if (wr_data==32'h424f4f54) boot_req<=1;
            18'h50: ctrl<=wr_data[15:0];
            18'h52: joys<={wr_data[14:8],wr_data[6:0]};
            default: ;
        endcase
    end
end

// --- очередь клавиатуры: событие в fpga64_keyboard раз в 1056 тактов (32 мкс) ---
reg [7:0] kq [0:15];
reg [3:0] kq_w=0, kq_r=0;
reg [10:0] k_gap=0;
wire [4:0] kq_n={1'b0,kq_w}-{1'b0,kq_r};
always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin kq_w<=0; kq_r<=0; k_gap<=0; key<=0; key_strobe<=0; end
    else begin
        if (wr_stb && wr_addr==18'h54 && kq_w+4'd1!=kq_r) begin kq[kq_w]<=wr_data[7:0]; kq_w<=kq_w+4'd1; end
        if (k_gap!=0) k_gap<=k_gap-11'd1;
        else if (kq_r!=kq_w) begin key<=kq[kq_r]; key_strobe<=~key_strobe; kq_r<=kq_r+4'd1; k_gap<=11'd1055; end
    end
end

// --- мост SDRAM: пакеты ESP по 64 слова и блоки дисковода по 512 байт, байт за такт ввода-вывода машины ---
localparam [22:0] DISK_BASE=23'h100000;                 // образ диска в SDRAM (D64 до 197376 байт, G64 до ~700 КБ)
reg [31:0] hbuf [0:63];
reg [31:0] hbuf_q=0, hbuf_host=0, hword=0;
reg [22:0] h_base=0;
reg [5:0] h_pos=0;
reg [1:0] h_byte=0;
reg [6:0] h_count=0;
reg [3:0] h_st=0;
reg h_busy=0, h_pend=0, h_err=0, h_writing=0;
reg [15:0] h_seq=0, h_done=0;
// блок дисковода: d_job — автомат занят им; номер байта, запись (из буфера дорожки в SDRAM) или чтение
reg d_job=0, d_writing=0;
reg [8:0] d_idx=0;
reg [12:0] d_blk=0;
reg [1:0] d_wait=0;
reg [15:0] d_blocks=0, d_wblocks=0;
reg chg_pend=0, chg_q=0;
reg [1:0] chg_cnt=0;
// Смена диска — пока дисковод не в сбросе: mist_sd_card ловит фронт, c1541_sd — уровень (4 такта).
assign disk_change=chg_pend && !drive_reset;
always @(posedge clk) begin
    hbuf_q<=hbuf[h_pos];
    if (wr_stb && wr_addr>=18'h1400 && wr_addr<18'h1440 && !h_busy) hbuf[wr_addr[5:0]]<=wr_data;
    else if (h_st==4'd5 && !h_writing) hbuf[h_pos]<=hword;
end
always @(posedge sck) hbuf_host<=hbuf[rd_addr[5:0]];
always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
        h_base<=0; h_pos<=0; h_byte<=0; h_count<=0; h_st<=0; h_busy<=0; h_pend<=0; h_err<=0; h_writing<=0;
        h_seq<=0; h_done<=0; h_ce<=0; h_we<=0; hword<=0;
        d_job<=0; d_writing<=0; d_idx<=0; d_blk<=0; d_wait<=0; d_blocks<=0; d_wblocks<=0; d_ack<=0; d_buff_wr<=0;
        disk_ctrl<=0; chg_pend<=0; chg_cnt<=0; chg_q<=0;
    end else begin
        d_buff_wr<=0;
        chg_q<=disk_change;
        if (wr_stb && wr_addr==18'h5b) begin disk_ctrl<=wr_data[3:0]; chg_pend<=1; chg_cnt<=0; end
        else if (disk_change) begin chg_cnt<=chg_cnt+2'd1; if (&chg_cnt) chg_pend<=0; end
        if (wr_stb && wr_addr==18'h58 && !h_busy) h_base<=wr_data[22:0];
        // Команда ESP ждёт в очереди (h_pend), пока автомат занят блоком дисковода (до ~0,6 мс).
        if (wr_stb && wr_addr==18'h59 && wr_data[31:16]!=h_done) begin
            if (!h_busy && wr_data[31:16]==h_done+16'd1 && wr_data[6:0]!=0 && wr_data[6:0]<=7'd64) begin
                h_seq<=wr_data[31:16]; h_writing<=wr_data[15]; h_count<=wr_data[6:0];
                h_busy<=1; h_pend<=1; h_err<=0;
            end else h_err<=1;
        end
        case (h_st)
            // Свободен: сначала дисковод (его дорожка ждёт), затем пакет ESP. mist_sd_card держит sd_rd/sd_wr до
            // подтверждения: d_ack — весь блок, по спаду он просит следующий (через такт — к тому времени d_ack=0
            // уже виден, и запрос не берётся дважды).
            4'd0: if ((d_rd || d_wr) && !d_ack) begin
                d_job<=1; d_writing<=d_wr; d_blk<=d_lba[12:0]; d_idx<=0; d_ack<=1;
                h_st<=d_wr ? 4'd8 : 4'd3;
            end else if (h_pend) begin
                h_pend<=0; d_job<=0; h_pos<=0; h_byte<=0; h_st<=4'd1;
            end
            4'd1: h_st<=4'd2;                                   // hbuf_q — слово h_pos
            4'd2: begin hword<=hbuf_q; h_st<=4'd3; end
            // Как загрузчик C64Nano (io_cycle_ce): запрос взводится вне такта ввода-вывода, мультиплексор SDRAM
            // берёт его с первого такта окна io_cycle — sdram8 начинает доступ по фронту ce; в окне запрос
            // снимается. Окно — 4 такта машины = 8 тактов 66 МГц = один доступ sdram8.
            // Прочитанный байт — dout sdram8 после окна (14.11.2026): он держится до следующего доступа (VIC0 —
            // через 4 такта после окна). Строб dout_valid не годится: он — один такт 66 МГц, у sdram8 выпадает на
            // 6-й фронт 66 МГц от начала окна, то есть ровно на фронт 33 МГц, и домен машины видит его нулём всегда.
            4'd3: if (!io_cycle) begin
                if (d_job) begin
                    h_addr<=DISK_BASE+{1'b0,d_blk,d_idx}; h_d<=d_buff_din; h_we<=d_writing;
                end else begin
                    h_addr<=h_base+{15'b0,h_pos,h_byte}; h_d<=hword[7:0]; h_we<=h_writing;
                end
                h_ce<=1; h_st<=4'd4;
            end
            4'd4: if (io_cycle) begin h_ce<=0; h_we<=0; h_st<=4'd6; end
            4'd6: if (!io_cycle) begin                          // окно кончилось: байт готов
                if (d_job) begin
                    if (!d_writing) begin d_buff_addr<=d_idx; d_buff_dout<=h_q; d_buff_wr<=1; end
                    if (&d_idx) h_st<=4'd7;
                    else begin d_idx<=d_idx+9'd1; h_st<=d_writing ? 4'd8 : 4'd3; end
                end else begin                                  // пакет ESP: слово — на байт вправо
                    hword<={h_writing ? hword[7:0] : h_q,hword[31:8]};
                    if (h_byte==2'd3) h_st<=4'd5;
                    else begin h_byte<=h_byte+2'd1; h_st<=4'd3; end
                end
            end
            4'd5: begin                                         // слово прочитано (hbuf) / записано
                h_byte<=0;
                if ({1'b0,h_pos}+7'd1==h_count) begin h_busy<=0; h_done<=h_seq; h_st<=4'd0; end
                else begin h_pos<=h_pos+6'd1; h_st<=4'd1; end
            end
            4'd7: begin                                         // блок дисковода готов
                d_ack<=0; d_job<=0; d_blocks<=d_blocks+16'd1; h_st<=4'd0;
                if (d_writing) d_wblocks<=d_wblocks+16'd1;       // записанный — в образе SDRAM (5d)
            end
            // запись блока: байт d_idx буфера дорожки — адрес сейчас, данные (BSRAM mist_sd_card) через такт
            4'd8: begin d_buff_addr<=d_idx; d_wait<=2'd3; h_st<=4'd9; end
            4'd9: if (d_wait==0) h_st<=4'd3; else d_wait<=d_wait-2'd1;
            default: h_st<=4'd0;
        endcase
        // Сброс дисковода или смена диска посреди блока (15.11.2026): mist_sd_card уже забыл запрос и сразу просит
        // дорожку заново с блока 0. Недочитанный блок бросить: иначе его хвост ложился в блок 0 новой загрузки
        // (BAM дорожки 18 и ID диска для заголовков — $1A2/$1A3) — так было на плате: ESP вставляет образ и тут же
        // сбрасывает машину, ID в заголовках выходил чужим, загрузчик Sparkle (Next Level) ждал свой диск вечно.
        // Смена диска — только по фронту (22.11.2026): mist_sd_card на фронт тут же просит блок 0 новой дорожки, и
        // в 0.4 (бросать весь импульс в 4 такта) этот запрос бросался сразу после взятия — спад подтверждения
        // mist_sd_card принимал за готовый блок, и блок 0 дорожки 18 (BAM) не грузился: 9 блоков вместо 10, после
        // «вставить без сброса» DOS 1541 не писал на диск (модель: SAVE — мигание ошибки, ни одной записи).
        if (d_job && (drive_reset || (disk_change && !chg_q))) begin
            d_job<=0; d_ack<=0; d_buff_wr<=0; h_ce<=0; h_we<=0; h_st<=4'd0;
        end
    end
end

// --- кольцо событий звука ---
reg [31:0] sring [0:1023];
reg [9:0] s_wp=0, s_wp_g=0;
reg [15:0] s_wraps=0, s_wraps_r=0;
reg [31:0] s_q=0;
always @(posedge clk) begin
    if (snd_push) begin
        sring[s_wp]<=snd_word; s_wp<=s_wp+10'd1;
        if (&s_wp) s_wraps<=s_wraps+16'd1;
    end
    s_wp_g<=s_wp^(s_wp>>1); s_wraps_r<=s_wraps;
end
always @(posedge sck) s_q<=sring[rd_addr[9:0]];

always @* begin
    rd_data=0;
    if (rd_addr>=13'h1800 && rd_addr<13'h1c00) rd_data=s_q;
    else if (rd_addr>=13'h1400 && rd_addr<13'h1440) rd_data=hbuf_host;
    else if (rd_addr>=13'h0800 && rd_addr<13'h0a00) rd_data=sd_rx_q;
    else case (rd_addr)
        13'h00: rd_data=32'h56444334;
        13'h01: rd_data=32'h07010005;          // Commodore 64 (личность 07), ядро 0.5 (0.4 + счёт записей дисковода, 5c[12])
        13'h02: rd_data={30'b0,boot_req,1'b0};
        13'h08: rd_data={s_wraps_r,6'b0,s_wp_g};
        13'h09: rd_data=32'd1024;
        13'h0a: rd_data=32'd33000;
        13'h0b: rd_data={8'b0,snd_time};
        13'h0f: rd_data=scratch;
        13'h21: rd_data={16'h535a,13'b0,picture_size};
        13'h30: rd_data={16'h4f53,2'b0,osd_sel,6'b0,pause,osd_show};
        13'h31: rd_data={31'b0,pause};
        13'h34: rd_data={2'b0,osd_band};
        13'h35: rd_data={2'b0,osd_rule};
        13'h36: rd_data=osd_bar;
        13'h37: rd_data={2'b0,osd_c64};
        13'h40: rd_data=sd_ctrl_rd;
        13'h41: rd_data=sd_ptr_rd;
        13'h42: rd_data=sd_stat;
        13'h50: rd_data={16'b0,ctrl};
        13'h52: rd_data={17'b0,joys[13:7],1'b0,joys[6:0]};
        13'h53: rd_data={lock_s[1],ctrl[0],diag_s,frames};
        13'h54: rd_data={27'b0,kq_n};
        13'h58: rd_data={9'b0,h_base};
        13'h59: rd_data={16'b0,h_done};
        13'h5a: rd_data={30'b0,h_err,h_busy};
        13'h5b: rd_data={28'b0,disk_ctrl};
        13'h5c: rd_data={d_blocks,3'b0,d_dirty,d_job,d_led,d_mtr,2'b0,d_track};
        13'h5d: rd_data={16'b0,d_wblocks};
        default: ;
    endcase
end
endmodule
`default_nettype wire
