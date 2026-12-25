// SPDX-License-Identifier: Apache-2.0
// Заглушки примитивов Gowin для модели ядра целиком (sim/pc_tb2.sv, 22.12.2026): такты ФАПЧ и делителя задаёт
// pc_model2.cpp (входы стенда), последовательные выходы HDMI модели не нужны — кадр снимается до кодера.
`default_nettype none
module ELVDS_OBUF(input wire I, output wire O, output wire OB); assign O = I; assign OB = ~I; endmodule
module OSER10(output wire Q, input wire D0, D1, D2, D3, D4, D5, D6, D7, D8, D9, input wire PCLK, FCLK, RESET);
assign Q = D0;
endmodule
module rPLL(output wire CLKOUT, LOCK, CLKOUTP, CLKOUTD, CLKOUTD3,
            input wire RESET, RESET_P, CLKIN, CLKFB, input wire [5:0] FBDSEL, IDSEL, ODSEL,
            input wire [3:0] PSDA, DUTYDA, FDLY);
parameter FCLKIN = "27";
parameter DYN_IDIV_SEL = "false";
parameter IDIV_SEL = 0;
parameter DYN_FBDIV_SEL = "false";
parameter FBDIV_SEL = 0;
parameter DYN_ODIV_SEL = "false";
parameter ODIV_SEL = 8;
parameter PSDA_SEL = "0000";
parameter DYN_DA_EN = "false";
parameter DUTYDA_SEL = "1000";
parameter CLKOUT_FT_DIR = 1'b1;
parameter CLKOUTP_FT_DIR = 1'b1;
parameter CLKOUT_DLY_STEP = 0;
parameter CLKOUTP_DLY_STEP = 0;
parameter CLKFB_SEL = "internal";
parameter CLKOUT_BYPASS = "false";
parameter CLKOUTP_BYPASS = "false";
parameter CLKOUTD_BYPASS = "false";
parameter DYN_SDIV_SEL = 2;
parameter CLKOUTD_SRC = "CLKOUT";
parameter CLKOUTD3_SRC = "CLKOUT";
parameter DEVICE = "GW2AR-18C";
// FBDIV_SEL 10 — ФАПЧ процессора и памяти (fpga/pc_pll.v), иначе — HDMI
generate if (FBDIV_SEL == 10) begin : g_sys
    assign CLKOUT = pc_tb2.clk66, CLKOUTD = pc_tb2.clk33, LOCK = pc_tb2.lock;
end else begin : g_hdmi
    assign CLKOUT = 1'b0, CLKOUTD = pc_tb2.vclk, LOCK = pc_tb2.lock_h;   // свой LOCK: модель роняет его на ходу
end endgenerate
assign CLKOUTP = CLKOUT, CLKOUTD3 = 1'b0;
endmodule
module CLKDIV(input wire HCLKIN, RESETN, CALIB, output wire CLKOUT);
parameter DIV_MODE = "2";
parameter GSREN = "false";
assign CLKOUT = pc_tb2.hclk;
endmodule
`default_nettype wire
