// SPDX-License-Identifier: Apache-2.0
//
// ПК 386 на VDAC4 (22.12.2026): обвязка платы вокруг машины pc_core.
//
// Машина — процессор z386 (уменьшенный автором Nano386 до размера этой ПЛИС), память, VGA, таймер и
// контроллеры прерываний. Всё остальное делает ESP (слой I386.ELF) через LINK: диски (образы жёсткого диска
// и компакт-дисков), клавиатура и мышь от Evo, часы, звук, BIOS. Порты этих устройств ведёт диспетчер портов
// внутри pc_core.
//
// Такты: одна ФАПЧ даёт 66 МГц памяти и 33 МГц процессора (фронты совпадают), вторая — HDMI 640x480, 60 Гц
// (126 МГц и 25,2 МГц). Остальное — как у ядер C64 и Mega Drive: LINK, BL616 (возврат в слот 0), сброс Evo.
`default_nettype none
module pc_vdac4(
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
pc_pll pll_sys(.clkin(clk_27m), .clkout(clk66), .clkoutd(clk), .lock(lock_sys));
pc_pll_hdmi pll_hdmi(.clkin(clk_27m), .clkout(hclk5), .lock(lock_h));
CLKDIV #(.DIV_MODE("5")) div5(.CLKOUT(hclk), .HCLKIN(hclk5), .RESETN(lock_h), .CALIB(1'b0));
// сброс машины: держится ещё 2 мс после захвата ФАПЧ (счётчик), снимается в такт clk
reg [2:0]  rst_sync = 0;
reg [15:0] rst_cnt = 0;
reg        rst_n = 0;
always @(posedge clk) begin
    rst_sync <= {rst_sync[1:0], lock_sys};
    if (!rst_sync[2]) rst_cnt <= 0;
    else if (!(&rst_cnt)) rst_cnt <= rst_cnt + 16'd1;
    rst_n <= rst_sync[2] && (&rst_cnt);
end
reg [2:0] hrst_sync = 0;
always @(posedge hclk) hrst_sync <= {hrst_sync[1:0], lock_h};
wire hrun = hrst_sync[2];

// --- выходы платы VDAC4 в покое, возврат в слот 0 ---
assign mux_sel = 0, pa_en = 0, ft_int_n = 1, ft_miso = 0;
assign link_irq_n = 1'bz;
wire [3:0] link_out;
wire link_oe, boot_req, evo_reset;
assign link_io = link_oe ? link_out : 4'bzzzz;
next_evo_reset evo(.clk(clk), .m_sel(m_sel), .req(evo_reset));
next_cp cp(.sck(cp_sck), .cs_n(cp_cs_n), .mosi(cp_mosi), .miso(cp_miso), .irq_n(cp_irq_n),
    .clk(clk), .boot(boot_req | evo_reset));

// --- LINK ---
wire osd_wr, osd_show; wire [8:0] osd_addr; wire [31:0] osd_data, osd_bar;
wire [5:0] osd_sel; wire [29:0] osd_band, osd_rule; wire [2:0] picture_size;
wire esp_run, esp_reset, kbc_a20, video_enabled, ram_ready;
wire [15:0] esp_irq, esp_irq_drop;
wire tab_we; wire [9:0] tab_wa; wire [17:0] tab_wd;
wire [8:0] ring_ra, ring_wp, ring_rp; wire [31:0] ring_rd, wait_word;
wire resp_stb; wire [7:0] resp_data; wire [23:0] now;
wire buf_ctl_we, buf_st_we, buf_mem_we; wire [31:0] buf_ctl_d, buf_state; wire [7:0] buf_st_d;
wire [9:0] buf_mem_wa, buf_ra; wire [15:0] buf_mem_wd, buf_rd;
wire dma_req, dma_wr, dma_grant, dma_done; wire [22:0] dma_addr; wire [31:0] dma_data, mem_word;
pc_link link(.sck(link_sck), .cs_n(link_cs_n), .io_in(link_io), .io_out(link_out), .io_oe(link_oe),
    .clk(clk), .rst_n(rst_n), .boot_req(boot_req),
    .osd_wr(osd_wr), .osd_addr(osd_addr), .osd_data(osd_data), .osd_show(osd_show), .osd_sel(osd_sel),
    .osd_band(osd_band), .osd_rule(osd_rule), .osd_bar(osd_bar), .picture_size(picture_size),
    .sd_cs_n(SD_CS), .sd_sck(SD_SCK), .sd_mosi(SD_MOSI), .sd_miso(SD_MISO),
    .esp_run(esp_run), .esp_reset(esp_reset), .kbc_a20(kbc_a20), .video_enabled(video_enabled), .esp_irq(esp_irq),
    .esp_irq_drop(esp_irq_drop), .ram_ready(ram_ready), .video_locked(lock_h),
    .tab_we(tab_we), .tab_wa(tab_wa), .tab_wd(tab_wd),
    .ring_ra(ring_ra), .ring_rd(ring_rd), .ring_wp(ring_wp), .ring_rp(ring_rp),
    .wait_word(wait_word), .resp_stb(resp_stb), .resp_data(resp_data), .now(now),
    .buf_ctl_we(buf_ctl_we), .buf_ctl_d(buf_ctl_d), .buf_st_we(buf_st_we), .buf_st_d(buf_st_d),
    .buf_mem_we(buf_mem_we), .buf_mem_wa(buf_mem_wa), .buf_mem_wd(buf_mem_wd), .buf_ra(buf_ra), .buf_rd(buf_rd),
    .buf_state(buf_state),
    .dma_req(dma_req), .dma_wr(dma_wr), .dma_addr(dma_addr), .dma_data(dma_data),
    .dma_grant(dma_grant), .dma_done(dma_done), .mem_word(mem_word));

// --- машина ---
wire [23:0] rgb; wire de, hs, vs;
pc_core core(.clk(clk), .clk2(clk66), .reset_n(rst_n), .pixel_clk(hclk), .pixel_locked(lock_h),
    .O_sdram_clk(O_sdram_clk), .O_sdram_cke(O_sdram_cke), .O_sdram_cs_n(O_sdram_cs_n), .O_sdram_cas_n(O_sdram_cas_n),
    .O_sdram_ras_n(O_sdram_ras_n), .O_sdram_wen_n(O_sdram_wen_n), .IO_sdram_dq(IO_sdram_dq),
    .O_sdram_addr(O_sdram_addr), .O_sdram_ba(O_sdram_ba), .O_sdram_dqm(O_sdram_dqm),
    .video_rgb(rgb), .video_de(de), .video_hs(hs), .video_vs(vs),
    .esp_run(esp_run), .esp_reset(esp_reset), .kbc_a20(kbc_a20), .video_enabled(video_enabled), .esp_irq(esp_irq),
    .esp_irq_drop(esp_irq_drop), .ram_ready(ram_ready),
    .tab_we(tab_we), .tab_wa(tab_wa), .tab_wd(tab_wd), .link_rclk(link_sck),
    .ring_ra(ring_ra), .ring_rd(ring_rd), .ring_wp(ring_wp), .ring_rp(ring_rp),
    .wait_word(wait_word), .resp_stb(resp_stb), .resp_data(resp_data), .now(now),
    .buf_ctl_we(buf_ctl_we), .buf_ctl_d(buf_ctl_d), .buf_st_we(buf_st_we), .buf_st_d(buf_st_d),
    .buf_mem_we(buf_mem_we), .buf_mem_wa(buf_mem_wa), .buf_mem_wd(buf_mem_wd), .buf_ra(buf_ra), .buf_rd(buf_rd),
    .buf_state(buf_state),
    .dma_req(dma_req), .dma_wr(dma_wr), .dma_addr(dma_addr), .dma_data(dma_data),
    .dma_grant(dma_grant), .dma_done(dma_done), .mem_word(mem_word));

// --- меню поверх картинки ---
// Машина отдаёт готовые точки и сигнал de. Координаты видимой точки считаем здесь: cx — номер точки в строке,
// cy — номер строки. Меню отвечает через три такта, поэтому картинка идёт к нему в ногу через три регистра.
reg        de_d = 0, vs_d = 1;
reg [9:0]  cx = 0, cy = 0;
reg [26:0] v1 = 0, v2 = 0, v3 = 0;                      // {de, hs, vs, rgb}
always @(posedge hclk) begin
    de_d <= de;
    vs_d <= vs;
    cx   <= de ? cx + 10'd1 : 10'd0;
    if (!vs) cy <= 10'd0;
    else if (de_d && !de) cy <= cy + 10'd1;
    v1 <= {de, hs, vs, rgb}; v2 <= v1; v3 <= v2;
end
wire osd_box, osd_hl, osd_band_px, osd_text; wire [23:0] osd_rgb;
pc_osd osd(.clk(clk), .wr(osd_wr), .wr_addr(osd_addr), .wr_data(osd_data),
    .show(osd_show), .sel(osd_sel), .band_rows(osd_band), .rule_rows(osd_rule), .bar_cfg(osd_bar),
    .clk_pixel(hclk), .cx(cx), .cy(cy), .line(de && !de_d), .frame(vs_d && !vs),
    .box(osd_box), .hl(osd_hl), .band(osd_band_px), .text(osd_text), .text_rgb(osd_rgb));
wire [23:0] pic = v3[23:0];
reg  [23:0] o_rgb = 0;
reg         o_de = 0, o_hs = 1, o_vs = 1;
always @(posedge hclk) begin
    {o_de, o_hs, o_vs} <= v3[26:24];
    // под окном меню картинка затемнена; подсветка строки и подложки — как в остальных ядрах VDAC4
    o_rgb <= osd_text ? osd_rgb : osd_hl ? 24'h2C4C9C : osd_band_px ? 24'h1E3266 :
             osd_box ? {3'b0, pic[23:19], 3'b0, pic[15:11], 3'b0, pic[7:3]} + 24'h080C28 : pic;
end

// --- HDMI: 640x480, 60 Гц (VIC 1, кадр 4:3); синхроимпульсы VGA — низким уровнем ---
wire [9:0] tmds0, tmds1, tmds2;
hdmi_tx #(.HDMI(1'b1), .VS_HIGH(1'b0), .VIC(8'd1), .VIC_ALT(8'd1), .PIC_AR(2'b01)) tx(
    .pixel_clk(hclk), .reset_n(hrun), .vic_alt(1'b0), .r(o_rgb[23:16]), .g(o_rgb[15:8]), .b(o_rgb[7:0]),
    .de(o_de), .hs(o_hs), .vs(o_vs), .tmds_blue(tmds0), .tmds_green(tmds1), .tmds_red(tmds2));
wire [2:0] tmds_ser;
OSER10 oser0(.Q(tmds_ser[0]), .D0(tmds0[0]), .D1(tmds0[1]), .D2(tmds0[2]), .D3(tmds0[3]), .D4(tmds0[4]),
    .D5(tmds0[5]), .D6(tmds0[6]), .D7(tmds0[7]), .D8(tmds0[8]), .D9(tmds0[9]), .PCLK(hclk), .FCLK(hclk5), .RESET(1'b0));
OSER10 oser1(.Q(tmds_ser[1]), .D0(tmds1[0]), .D1(tmds1[1]), .D2(tmds1[2]), .D3(tmds1[3]), .D4(tmds1[4]),
    .D5(tmds1[5]), .D6(tmds1[6]), .D7(tmds1[7]), .D8(tmds1[8]), .D9(tmds1[9]), .PCLK(hclk), .FCLK(hclk5), .RESET(1'b0));
OSER10 oser2(.Q(tmds_ser[2]), .D0(tmds2[0]), .D1(tmds2[1]), .D2(tmds2[2]), .D3(tmds2[3]), .D4(tmds2[4]),
    .D5(tmds2[5]), .D6(tmds2[6]), .D7(tmds2[7]), .D8(tmds2[8]), .D9(tmds2[9]), .PCLK(hclk), .FCLK(hclk5), .RESET(1'b0));
ELVDS_OBUF tmds_buf [3:0] (.I({hclk, tmds_ser}), .O({O_tmds_clk_p, O_tmds_data_p}), .OB({O_tmds_clk_n, O_tmds_data_n}));

endmodule
`default_nettype wire
