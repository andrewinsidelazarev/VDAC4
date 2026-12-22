// SPDX-License-Identifier: GPL-3.0-or-later
// Commodore 64 на VDAC4 (14.11.2026): машина FPGA64 из C64Nano (Stefan Voss; FPGA64 Peter Wendrich, MiST/MiSTer)
// с обвязкой платы VDAC4. Всё, что можно, делает ESP (C64.ELF): загрузка программ и образов, клавиатура Evo и
// Kempston, меню, а главное — звук: SID синтезирует ESP по записям в его регистры (c64_snd_events), в ПЛИС от
// него остались регистры для чтения обратно (sid_rb). C64Nano опирался на BL616 с прошивкой Till Harbaum
// (меню, USB, карта SD) — у VDAC4 эти роли у ESP и своей прошивки BL616; обвязка — как у ядра Mega Drive.
//
// Память (SDRAM 8 МБ, sdram8 C64Nano на 66 МГц, байтовая): 000000–00FFFF — ОЗУ C64; 100000–2FFFFF — образ диска
// дисковода 1541 (кладёт ESP); мост ESP и блоки дисковода — в тактах ввода-вывода машины (io_cycle).
// Дисковод 1541 (15.11.2026) — c1541_sd C64Nano: свой 6502, два VIA, GCR, буфер дорожки; ПЗУ DOS — в BSRAM
// (c1541_rom, prepare.py). Стоит вместе с машиной (pause_out): быстрые загрузчики считают такты обоих.
// Видео — c64_video (720p, подстроенный под кадр, без кадрового буфера).
`default_nettype none
module c64_vdac4(
    input  wire        clk_27m,
    input  wire [1:0]  btn,
    input  wire        link_sck, link_cs_n,
    inout  wire [3:0]  link_io,
    output tri         link_irq_n,
    input  wire        cp_sck, cp_cs_n, cp_mosi,
    output wire        cp_miso, cp_irq_n,
    output wire        mux_sel, pa_en, ft_int_n, ft_miso,
    input  wire [7:0]  mux_d,
    input  wire        hsync_in, vsync_in, pclk_in, m_sel, ft_sck, ft_cs_n, ft_mosi,
    output wire        O_sdram_clk, O_sdram_cke, O_sdram_cs_n, O_sdram_cas_n, O_sdram_ras_n, O_sdram_wen_n,
    output wire [10:0] O_sdram_addr,
    output wire [1:0]  O_sdram_ba,
    output wire [3:0]  O_sdram_dqm,
    inout  wire [31:0] IO_sdram_dq,
    output wire        SD_SCK, SD_MOSI, SD_CS,
    input  wire        SD_MISO,
    output wire        O_tmds_clk_p, O_tmds_clk_n,
    output wire [2:0]  O_tmds_data_p, O_tmds_data_n
);

// --- такты ---
wire clk66, clk, lock_sys, hclk5, hclk, lock_h;
c64_pll pll_sys(.clkin(clk_27m), .clkout(clk66), .clkoutd(clk), .lock(lock_sys));
gowin_pll_hdmi pll_hdmi(.clkin(clk_27m), .clkout(hclk5), .lock(lock_h));
CLKDIV #(.DIV_MODE("5")) div5(.CLKOUT(hclk), .HCLKIN(hclk5), .RESETN(lock_h), .CALIB(1'b0));
reg [2:0] rst_sync=0;
always @(posedge clk) rst_sync<={rst_sync[1:0],lock_sys};
wire rst_n=rst_sync[2];
reg [2:0] hrst_sync=0;
always @(posedge hclk) hrst_sync<={hrst_sync[1:0],lock_h};
wire hreset=!hrst_sync[2];

// --- выходы платы VDAC4 в покое, возврат в слот 0 ---
assign mux_sel=0, pa_en=0, ft_int_n=1, ft_miso=0;
assign link_irq_n=1'bz;
wire [3:0] link_out;
wire link_oe, boot_req, evo_reset;
assign link_io=link_oe ? link_out : 4'bzzzz;
next_evo_reset evo(.clk(clk), .m_sel(m_sel), .req(evo_reset));
next_cp cp(.sck(cp_sck), .cs_n(cp_cs_n), .mosi(cp_mosi), .miso(cp_miso), .irq_n(cp_irq_n),
    .clk(clk), .boot(boot_req | evo_reset));

// --- LINK ---
wire osd_wr, osd_show, link_pause; wire [8:0] osd_addr; wire [31:0] osd_data, osd_bar;
wire [5:0] osd_sel; wire [29:0] osd_band, osd_rule, osd_c64; wire [2:0] picture_size;
wire [15:0] ctrl; wire [13:0] joys; wire [7:0] key; wire key_strobe;
wire snd_push; wire [31:0] snd_word; wire [23:0] snd_time;
wire io_cycle, h_ce, h_we; wire [22:0] h_addr; wire [7:0] h_d, sd_q;
wire frame_tog, video_locked, sync_stall; wire [7:0] hframes; wire [1:0] hres_cnt, jump_cnt;
wire run=rst_n && ctrl[0];
wire c64_pause, iec_atn, iec_data_c, iec_clk_c, drv_data, drv_clk;
wire [3:0] disk_ctrl; wire disk_change; wire [31:0] d_lba; wire d_rd, d_wr, d_ack, d_buff_wr, d_mtr, d_led, d_dirty;
wire [8:0] d_buff_addr; wire [7:0] d_buff_dout, d_buff_din; wire [6:0] d_track;
// Дисковод в сбросе вместе с C64 (линия RESET шины IEC) и когда выключен (LINK 5b[3]). В сбросе VIA 1541 —
// входы, и DATA шины прижата (как у настоящего: подтяжка → инвертор 7406), поэтому выключенный дисковод от
// шины отрезан: C64 видит DATA и CLK отпущенными.
wire drive_reset=!run || disk_ctrl[3];
c64_link link(.sck(link_sck), .cs_n(link_cs_n), .io_in(link_io), .io_out(link_out), .io_oe(link_oe),
    .clk(clk), .rst_n(rst_n), .boot_req(boot_req),
    .osd_wr(osd_wr), .osd_addr(osd_addr), .osd_data(osd_data), .osd_show(osd_show), .osd_sel(osd_sel),
    .osd_band(osd_band), .osd_rule(osd_rule), .osd_bar(osd_bar), .osd_c64(osd_c64), .picture_size(picture_size),
    .sd_cs_n(SD_CS), .sd_sck(SD_SCK), .sd_mosi(SD_MOSI), .sd_miso(SD_MISO),
    .ctrl(ctrl), .joys(joys), .pause(link_pause), .key(key), .key_strobe(key_strobe),
    .frame(frame_tog), .video_locked(video_locked), .diag({lock_h,lock_sys,hres_cnt,jump_cnt,hframes}),
    .snd_push(snd_push), .snd_word(snd_word), .snd_time(snd_time),
    .io_cycle(io_cycle), .h_ce(h_ce), .h_we(h_we), .h_addr(h_addr), .h_d(h_d), .h_q(sd_q),
    .disk_ctrl(disk_ctrl), .disk_change(disk_change), .drive_reset(drive_reset),
    .d_lba(d_lba), .d_rd(d_rd), .d_wr(d_wr), .d_ack(d_ack), .d_buff_addr(d_buff_addr), .d_buff_dout(d_buff_dout),
    .d_buff_wr(d_buff_wr), .d_buff_din(d_buff_din), .d_track(d_track), .d_mtr(d_mtr), .d_led(d_led), .d_dirty(d_dirty));

// --- C64 ---
wire [15:0] ram_addr; wire [7:0] ram_dout; wire ram_ce, ram_we, refresh, ext_cycle;
wire sid_wr, sid_num, sid_ce, sid_reset; wire [4:0] sid_addr; wire [7:0] sid_data, sid_rd, potx, poty; wire [1:0] sid_cs;
wire [3:0] vic_color; wire vic_pix; wire [9:0] vic_x; wire [8:0] vic_y;
fpga64_sid_iec #(.DUAL(1)) machine(
    .clk32(clk), .reset_n(run), .bios(2'b00), .pause(sync_stall | link_pause), .pause_out(c64_pause),
    .usb_key(key), .kbd_strobe(key_strobe), .kbd_reset(!run), .shift_mod(2'b00),
    .ramAddr(ram_addr), .ramDin(sd_q), .ramDout(ram_dout), .ramCE(ram_ce), .ramWE(ram_we),
    .io_cycle(io_cycle), .ext_cycle(ext_cycle), .refresh(refresh),
    .cia_mode(1'b0), .turbo_mode(2'b00), .turbo_speed(2'b00),
    .vic_variant(2'b00), .ntscMode(ctrl[1]), .hsync(), .vsync(), .palette(3'b000), .r(), .g(), .b(),
    .phi(), .phi2_p(), .phi2_n(),
    .game(1'b1), .exrom(1'b1), .io_rom(1'b0), .io_ext(1'b0), .io_data(8'hFF), .irq_n(1'b1), .nmi_n(1'b1), .nmi_ack(),
    .romL(), .romH(), .UMAXromH(), .IO7(), .IOE(), .IOF(), .freeze_key(), .mod_key(), .tape_play(),
    .dma_req(1'b0), .dma_cycle(), .dma_addr(16'h0000), .dma_dout(8'h00), .dma_din(), .dma_we(1'b0), .irq_ext_n(1'b1),
    .joyA(joys[13:7]), .joyB(joys[6:0]), .pot1(8'hFF), .pot2(8'hFF), .pot3(8'hFF), .pot4(8'hFF),
    .audio_l(), .audio_r(), .sid_filter(2'b11), .sid_ver(2'b00), .sid_mode(ctrl[6:4]), .sid_cfg(4'b0000),
    .sid_fc_off_l(13'h0), .sid_fc_off_r(13'h0), .sid_ld_clk(clk), .sid_ld_addr(12'h0), .sid_ld_data(16'h0),
    .sid_ld_wr(1'b0), .sid_digifix(1'b0),
    .pb_i(8'hFF), .pb_o(), .pa2_i(1'b1), .pa2_o(), .pc2_n_o(), .flag2_n_i(1'b1), .sp2_i(1'b1), .sp2_o(),
    .sp1_i(1'b1), .sp1_o(), .cnt2_i(1'b1), .cnt2_o(), .cnt1_i(1'b1), .cnt1_o(),
    .iec_data_o(iec_data_c), .iec_data_i(drv_data | disk_ctrl[3]), .iec_clk_o(iec_clk_c),
    .iec_clk_i(drv_clk | disk_ctrl[3]), .iec_atn_o(iec_atn),
    .c64rom_addr(14'h0), .c64rom_data(8'h00), .c64rom_wr(1'b0),
    .cass_motor(), .cass_write(), .cass_sense(1'b1), .cass_read(1'b1),
    .sid_wr_o(sid_wr), .sid_num_o(sid_num), .sid_addr_o(sid_addr), .sid_data_o(sid_data), .sid_cs_o(sid_cs),
    .sid_ce_o(sid_ce), .sid_reset_o(sid_reset), .sid_potx_o(potx), .sid_poty_o(poty), .sid_rd_i(sid_rd),
    .vic_color_o(vic_color), .vic_pix_o(vic_pix), .vic_x_o(vic_x), .vic_y_o(vic_y));

sid_rb sidrb(.clk(clk), .ce_1m(sid_ce), .reset(sid_reset), .wr(sid_wr), .num(sid_num), .addr(sid_addr),
    .din(sid_data), .cs(sid_cs), .mode(ctrl[2]), .potx(potx), .poty(poty), .dout(sid_rd));
c64_snd_events snd(.clk(clk), .tick(sid_ce), .wr(sid_wr), .num(sid_num), .addr(sid_addr), .data(sid_data),
    .push(snd_push), .word(snd_word), .stamp(snd_time));

// --- дисковод 1541 (устройство 8): шина IEC — монтажное И, каждая сторона И-ит и свой выход (fpga64 и c1541_logic) ---
wire [14:0] drom_addr; wire [7:0] drom_q;
c1541_sd drive(.clk32(clk), .reset(drive_reset), .pause(c64_pause), .ce(1'b0), .ds(2'b00),
    .disk_num(10'd0), .disk_change(disk_change), .disk_mount(disk_ctrl[0]), .disk_readonly(disk_ctrl[1]),
    .disk_g64(disk_ctrl[2]),
    .iec_atn_i(iec_atn), .iec_data_i(iec_data_c), .iec_clk_i(iec_clk_c), .iec_data_o(drv_data), .iec_clk_o(drv_clk),
    .sd_lba(d_lba), .sd_rd(d_rd), .sd_wr(d_wr), .sd_ack(d_ack), .sd_done(1'b0),
    .sd_buff_addr(d_buff_addr), .sd_buff_dout(d_buff_dout), .sd_buff_din(d_buff_din), .sd_buff_wr(d_buff_wr),
    .led(d_led), .dbg_track(d_track), .dbg_mtr(d_mtr), .dbg_dirty(d_dirty),
    .par_data_i(8'hFF), .par_stb_i(1'b1), .par_data_o(), .par_stb_o(),
    .ext_en(1'b0), .c1541rom_addr(drom_addr), .c1541rom_data(drom_q), .c1541rom_cs());
c1541_rom drom(.clk(clk), .addr(drom_addr[13:0]), .q(drom_q));

// --- SDRAM: ОЗУ C64; в тактах ввода-вывода — мост ESP ---
wire [22:0] m_addr=io_cycle ? h_addr : {7'b0,ram_addr};
sdram8 sdram(.sd_clk(O_sdram_clk), .sd_cke(O_sdram_cke), .sd_data(IO_sdram_dq), .sd_addr(O_sdram_addr),
    .sd_dqm(O_sdram_dqm), .sd_ba(O_sdram_ba), .sd_cs(O_sdram_cs_n), .sd_we(O_sdram_wen_n), .sd_ras(O_sdram_ras_n),
    .sd_cas(O_sdram_cas_n), .clk(clk66), .reset_n(lock_sys), .ready(),
    .addr(m_addr), .din(io_cycle ? h_d : ram_dout), .dout(sd_q), .dout_valid(),
    .refresh(refresh), .ce(io_cycle ? h_ce : ram_ce), .we(io_cycle ? h_we : ram_we));

// --- видео ---
c64_video video(.clk(clk), .pix(vic_pix), .x(vic_x), .y(vic_y), .color(vic_color), .ntsc(ctrl[1]), .blank(!run),
    .sync_stall(sync_stall), .frame_toggle(frame_tog),
    .clk_osd(clk), .osd_wr(osd_wr), .osd_addr(osd_addr), .osd_data(osd_data), .osd_show(osd_show),
    .osd_sel(osd_sel), .osd_band(osd_band), .osd_rule(osd_rule), .osd_bar(osd_bar), .osd_c64(osd_c64),
    .picture_size(picture_size),
    .hclk(hclk), .hclk5(hclk5), .hreset(hreset),
    .tmds_clk_p(O_tmds_clk_p), .tmds_clk_n(O_tmds_clk_n), .tmds_d_p(O_tmds_data_p), .tmds_d_n(O_tmds_data_n),
    .locked(video_locked), .hframes(hframes), .hres_cnt(hres_cnt), .jump_cnt(jump_cnt));

endmodule
`default_nettype wire
