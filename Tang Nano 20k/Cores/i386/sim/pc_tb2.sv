// SPDX-License-Identifier: Apache-2.0
// Стенд второй модели ПК VDAC4 (22.12.2026): ядро целиком, как в ПЛИС (pc_vdac4 — машина, LINK, мост памяти,
// меню), и модель встроенной SDRAM. ESP — pc_model2.cpp: ведущий QSPI на выводах LINK и настоящий модуль
// esp/main/pc_machine.c. Такты ФАПЧ и делителя HDMI — входы стенда (заглушки в prims_sim.v).
// Кадр HDMI снимается перед кодером TMDS — сети o_rgb, o_de, o_vs обвязки.
module pc_tb2(
    input  wire        clk66, clk33, hclk, vclk, lock,   // vclk — такт строк машины, 5/4 hclk
    input  wire        lock_h,           // LOCK ФАПЧ HDMI
    input  wire        link_sck, link_cs_n,
    input  wire        link_oe,          // ESP ведёт линии (команда, адрес, данные записи)
    input  wire [3:0]  link_o,
    output wire [3:0]  link_i,
    output wire [23:0] h_rgb,
    output wire        h_de, h_hs, h_vs,
    output wire        h_running, h_rst_n,          // сброс машины (0 — машина в сбросе)
    output wire [9:0]  tmds0, tmds1, tmds2   // слова HDMI перед последовательными выходами
);
wire [3:0] link_io;
assign link_io = link_oe ? link_o : 4'bzzzz;
assign link_i = link_io;
wire sclk, scke, scs_n, scas_n, sras_n, swe_n;
wire [10:0] saddr; wire [1:0] sba; wire [3:0] sdqm; wire [31:0] sdq;
pc_vdac4 dut(
    .clk_27m(1'b0), .btn(2'b11),
    .link_sck(link_sck), .link_cs_n(link_cs_n), .link_io(link_io), .link_irq_n(),
    .cp_sck(1'b0), .cp_cs_n(1'b1), .cp_mosi(1'b0), .cp_miso(), .cp_irq_n(),
    .mux_sel(), .pa_en(), .ft_int_n(), .ft_miso(), .mux_d(8'h00),
    .hsync_in(1'b0), .vsync_in(1'b0), .pclk_in(1'b0), .m_sel(1'b1), .ft_sck(1'b0), .ft_cs_n(1'b1), .ft_mosi(1'b0),
    .O_sdram_clk(sclk), .O_sdram_cke(scke), .O_sdram_cs_n(scs_n), .O_sdram_cas_n(scas_n), .O_sdram_ras_n(sras_n),
    .O_sdram_wen_n(swe_n), .O_sdram_addr(saddr), .O_sdram_ba(sba), .O_sdram_dqm(sdqm), .IO_sdram_dq(sdq),
    .SD_SCK(), .SD_MOSI(), .SD_CS(), .SD_MISO(1'b1),
    .O_tmds_clk_p(), .O_tmds_clk_n(), .O_tmds_data_p(), .O_tmds_data_n());
sdram_sim chip(.clk2(clk66), .dq(sdq), .addr(saddr), .dqm(sdqm), .ba(sba),
    .cs_n(scs_n), .ras_n(sras_n), .cas_n(scas_n), .we_n(swe_n));
assign h_rgb = dut.o_rgb;
assign h_de = dut.o_de;
assign h_hs = dut.o_hs;
assign h_vs = dut.o_vs;
assign h_running = dut.hrun;
assign h_rst_n = dut.rst_n;
assign tmds0 = dut.tmds0;
assign tmds1 = dut.tmds1;
assign tmds2 = dut.tmds2;
endmodule
