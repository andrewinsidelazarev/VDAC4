// SPDX-License-Identifier: GPL-3.0-or-later
// Стенд модели C64 VDAC4 (14.11.2026): netlist ядра после разводки Gowin (c64Vdac4.vo — весь c64_vdac4, как в
// ПЛИС), модель встроенной SDRAM и такты. Такты PLL и делителя HDMI задаёт c64_model.cpp (входы clk66, clk33,
// hclk, lock; модели rPLL и CLKDIV в gowin_prims.v берут их отсюда). ESP — c64_model.cpp: ведущий QSPI на
// выводах LINK. Кадр HDMI снимается до TMDS — сети video/rgb, video/de, video/hs, video/vs netlist.
module c64_tb(
    input  wire        clk66, clk33, hclk, lock,
    input  wire        link_sck, link_cs_n,
    input  wire        link_oe,          // ESP ведёт IO (команда, адрес, данные записи)
    input  wire [3:0]  link_o,
    output wire [3:0]  link_i,
    output wire [23:0] h_rgb,
    output wire        h_de, h_hs, h_vs,
    output wire        snd_push,
    output wire [31:0] snd_word,
    output wire [22:0] m_addr          // адрес SDRAM (машина или мост ESP) — для наладки
);
wire [3:0] link_io;
assign link_io = link_oe ? link_o : 4'bzzzz;
assign link_i = link_io;
wire sclk, scke, scs_n, scas_n, sras_n, swe_n;
wire [10:0] saddr; wire [1:0] sba; wire [3:0] sdqm; wire [31:0] sdq;
c64_vdac4 dut(
    .clk_27m(1'b0), .btn(2'b11),
    .link_sck(link_sck), .link_cs_n(link_cs_n), .link_io(link_io), .link_irq_n(),
    .cp_sck(1'b0), .cp_cs_n(1'b1), .cp_mosi(1'b0), .cp_miso(), .cp_irq_n(),
    .mux_sel(), .pa_en(), .ft_int_n(), .ft_miso(), .mux_d(8'h00),
    .hsync_in(1'b0), .vsync_in(1'b0), .pclk_in(1'b0), .m_sel(1'b1), .ft_sck(1'b0), .ft_cs_n(1'b1), .ft_mosi(1'b0),
    .O_sdram_clk(sclk), .O_sdram_cke(scke), .O_sdram_cs_n(scs_n), .O_sdram_cas_n(scas_n), .O_sdram_ras_n(sras_n),
    .O_sdram_wen_n(swe_n), .O_sdram_addr(saddr), .O_sdram_ba(sba), .O_sdram_dqm(sdqm), .IO_sdram_dq(sdq),
    .SD_SCK(), .SD_MOSI(), .SD_CS(), .SD_MISO(1'b1),
    .O_tmds_clk_p(), .O_tmds_clk_n(), .O_tmds_data_p(), .O_tmds_data_n());
sdr8_chip_model chip(.clk(sclk), .dq(sdq), .addr(saddr), .dqm(sdqm), .ba(sba),
    .cs_n(scs_n), .ras_n(sras_n), .cas_n(scas_n), .we_n(swe_n));
assign h_rgb = dut.\video/rgb ;
assign h_de = dut.\video/de ;
assign h_hs = dut.\video/hs ;
assign h_vs = dut.\video/vs ;
assign snd_push = dut.snd_push;
assign snd_word = dut.snd_word;
assign m_addr = dut.m_addr;
endmodule
