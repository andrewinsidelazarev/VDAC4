// SPDX-License-Identifier: Apache-2.0
// Такты HDMI ПК VDAC4 (24.12.2026): 27 МГц x 55 / 4 = 371,25 МГц — последовательный такт для 1280x720, 60 Гц
// (74,25 МГц на точку получает делитель CLKDIV на 5 в обвязке). Числа те же, что в ядрах C64 и Mega Drive;
// VCO 742,5 МГц (ODIV 2) — в середине положенных 500–1250 МГц (DS226).
// clkoutd = 371,25 / 10 = 37,125 МГц — такт, в котором машина рисует строки картинки (fpga/pc_scaler.sv).
module pc_pll_hdmi(input clkin, output clkout, output clkoutd, output lock);
rPLL rpll_inst(.CLKOUT(clkout), .LOCK(lock), .CLKOUTP(), .CLKOUTD(clkoutd), .CLKOUTD3(),
    .RESET(1'b0), .RESET_P(1'b0), .CLKIN(clkin), .CLKFB(1'b0),
    .FBDSEL(6'b0), .IDSEL(6'b0), .ODSEL(6'b0), .PSDA(4'b0), .DUTYDA(4'b0), .FDLY(4'b0));
defparam rpll_inst.FCLKIN = "27";
defparam rpll_inst.DYN_IDIV_SEL = "false";
defparam rpll_inst.IDIV_SEL = 3;
defparam rpll_inst.DYN_FBDIV_SEL = "false";
defparam rpll_inst.FBDIV_SEL = 54;
defparam rpll_inst.DYN_ODIV_SEL = "false";
defparam rpll_inst.ODIV_SEL = 2;
defparam rpll_inst.PSDA_SEL = "0000";
defparam rpll_inst.DYN_DA_EN = "false";
defparam rpll_inst.DUTYDA_SEL = "1000";
defparam rpll_inst.CLKOUT_FT_DIR = 1'b1;
defparam rpll_inst.CLKOUTP_FT_DIR = 1'b1;
defparam rpll_inst.CLKOUT_DLY_STEP = 0;
defparam rpll_inst.CLKOUTP_DLY_STEP = 0;
defparam rpll_inst.CLKFB_SEL = "internal";
defparam rpll_inst.CLKOUT_BYPASS = "false";
defparam rpll_inst.CLKOUTP_BYPASS = "false";
defparam rpll_inst.CLKOUTD_BYPASS = "false";
defparam rpll_inst.DYN_SDIV_SEL = 10;
defparam rpll_inst.CLKOUTD_SRC = "CLKOUT";
defparam rpll_inst.CLKOUTD3_SRC = "CLKOUT";
defparam rpll_inst.DEVICE = "GW2AR-18C";
endmodule
