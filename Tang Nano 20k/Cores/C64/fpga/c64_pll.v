// SPDX-License-Identifier: GPL-3.0-or-later
// Такты C64 VDAC4 (14.11.2026). У GW2AR-18 в этом корпусе две PLL: эта и HDMI.
//   CLKOUT  66 МГц — SDRAM (sdram8 C64Nano: 8 тактов на доступ, такт микросхемы — инверсия через ODDR)
//   CLKOUTD 33 МГц — машина (FPGA64: 32 такта на такт C64, 1,031 МГц)
// 27 x 22 / 9; VCO 528 МГц (ODIV 8). Одна частота на PAL и NTSC: C64 на ней чуть быстрее кадра HDMI (PAL
// 52,48 против 50 Гц, NTSC 60,32 против 60) и раз в кадр встаёт, ждёт развёртку (c64_video, sync_stall) — так
// кадры C64 и HDMI идут в ногу. C64Nano вместо этого перестраивал PLL (31,5 / 32,73 МГц) и выдавал HDMI на
// частоте точки C64 — не по стандарту; телевизоры на плате VDAC4 требуют 720p по CEA-861 (опыт ядра MD).
module c64_pll(input clkin, output clkout, output clkoutd, output lock);
rPLL rpll_inst(.CLKOUT(clkout), .LOCK(lock), .CLKOUTP(), .CLKOUTD(clkoutd), .CLKOUTD3(),
    .RESET(1'b0), .RESET_P(1'b0), .CLKIN(clkin), .CLKFB(1'b0),
    .FBDSEL(6'b0), .IDSEL(6'b0), .ODSEL(6'b0), .PSDA(4'b0), .DUTYDA(4'b0), .FDLY(4'b0));
defparam rpll_inst.FCLKIN = "27";
defparam rpll_inst.DYN_IDIV_SEL = "false";
defparam rpll_inst.IDIV_SEL = 8;
defparam rpll_inst.DYN_FBDIV_SEL = "false";
defparam rpll_inst.FBDIV_SEL = 21;
defparam rpll_inst.DYN_ODIV_SEL = "false";
defparam rpll_inst.ODIV_SEL = 8;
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
defparam rpll_inst.DYN_SDIV_SEL = 2;
defparam rpll_inst.CLKOUTD_SRC = "CLKOUT";
defparam rpll_inst.CLKOUTD3_SRC = "CLKOUT";
defparam rpll_inst.DEVICE = "GW2AR-18C";
endmodule
