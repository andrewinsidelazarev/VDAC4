// SPDX-License-Identifier: GPL-3.0-or-later
// Примитивы Gowin GW2A для Verilator (14.11.2026): модель C64 VDAC4 гоняет netlist ядра после разводки
// (impl/pnr/c64Vdac4.vo, опция -gen_verilog_sim_netlist). Родной prim_sim.v Gowin Verilator не берёт
// (assign/deassign в процедурах, ссылки на GSR), здесь — то же поведение без этого.
//   LUT, MUX, ALU — по prim_sim.v; триггеры — с начальным значением INIT, сброс/установка: R, S — по такту,
//   C, P — асинхронно; блоки памяти — только то, что есть в netlist ядра: READ_MODE 0 (выход по такту),
//   RESET_MODE SYNC, BLK_SEL 000. Адрес блока AD[13:0]: при ширине W (1…32) слово — AD[13:log2 W], у ширин
//   16 и 32 младшие AD[1:0] / AD[3:0] — разрешения записи байтов. Содержимое INIT_RAM_00…3F — 16384 бита,
//   слово k — биты k·W…k·W+W−1.
//   Такты PLL и делителя модель задаёт сама (c64_tb.sv: clk66, clk33, hclk, замки), сериализатор HDMI —
//   пустышка: кадр снимается до TMDS (сети video/rgb, video/de).
`default_nettype none
module GND(output wire G); assign G = 1'b0; endmodule
module VCC(output wire V); assign V = 1'b1; endmodule
module GSR(input wire GSRI); endmodule
module INV(input wire I, output wire O); assign O = ~I; endmodule
module IBUF(input wire I, output wire O); assign O = I; endmodule
module OBUF(input wire I, output wire O); assign O = I; endmodule
module TBUF(input wire I, input wire OEN, output wire O); assign O = OEN ? 1'bz : I; endmodule
module IOBUF(input wire I, input wire OEN, inout wire IO, output wire O);
assign IO = OEN ? 1'bz : I;
assign O = IO;
endmodule
module ELVDS_OBUF(input wire I, output wire O, output wire OB); assign O = I; assign OB = ~I; endmodule
module OSER10(output wire Q, input wire D0, D1, D2, D3, D4, D5, D6, D7, D8, D9, input wire PCLK, FCLK, RESET);
parameter GSREN = "false";
parameter LSREN = "true";
assign Q = D0;
endmodule
// ODDR с D0 = 0, D1 = 1 (такт SDRAM) — инверсия такта
module ODDR(input wire D0, D1, TX, CLK, output wire Q0, Q1);
parameter INIT = 1'b0;
parameter TXCLK_POL = 1'b0;
assign Q0 = CLK ? D0 : D1;
assign Q1 = 1'b0;
endmodule

module LUT1(input wire I0, output wire F);
parameter INIT = 2'h0;
assign F = INIT[I0];
endmodule
module LUT2(input wire I0, I1, output wire F);
parameter INIT = 4'h0;
assign F = INIT[{I1, I0}];
endmodule
module LUT3(input wire I0, I1, I2, output wire F);
parameter INIT = 8'h0;
assign F = INIT[{I2, I1, I0}];
endmodule
module LUT4(input wire I0, I1, I2, I3, output wire F);
parameter INIT = 16'h0;
assign F = INIT[{I3, I2, I1, I0}];
endmodule
module MUX2(input wire I0, I1, S0, output wire O); assign O = S0 ? I1 : I0; endmodule
module MUX2_LUT5(input wire I0, I1, S0, output wire O); assign O = S0 ? I1 : I0; endmodule
module MUX2_LUT6(input wire I0, I1, S0, output wire O); assign O = S0 ? I1 : I0; endmodule
module MUX2_LUT7(input wire I0, I1, S0, output wire O); assign O = S0 ? I1 : I0; endmodule
module MUX2_LUT8(input wire I0, I1, S0, output wire O); assign O = S0 ? I1 : I0; endmodule

module ALU(input wire I0, I1, I3, CIN, output wire SUM, COUT);
parameter ALU_MODE = 0;
reg S, C;
always @* begin
    case (ALU_MODE)
        0: begin S = I0 ^ I1; C = I0; end              // ADD
        1: begin S = I0 ^ ~I1; C = I0; end             // SUB
        2: begin S = I3 ? I0 ^ I1 : I0 ^ ~I1; C = I0; end  // ADDSUB
        3: begin S = I0 ^ ~I1; C = 1'b1; end           // NE
        4: begin S = I0 ^ ~I1; C = I0; end             // GE
        5: begin S = ~I0 ^ I1; C = I1; end             // LE
        6: begin S = I0; C = 1'b0; end                 // CUP
        7: begin S = ~I0; C = 1'b1; end                // CDN
        8: begin S = I3 ? I0 : ~I0; C = I0; end        // CUPCDN
        9: begin S = I0 & I1; C = I0 & I1; end         // MULT
        default: begin S = 1'b0; C = 1'b0; end
    endcase
end
assign SUM = S ^ CIN;
assign COUT = S ? CIN : C;
endmodule

// --- триггеры ---
module DFF(input wire D, CLK, output reg Q);
parameter INIT = 1'b0;
initial Q = INIT;
always @(posedge CLK) Q <= D;
endmodule
module DFFE(input wire D, CLK, CE, output reg Q);
parameter INIT = 1'b0;
initial Q = INIT;
always @(posedge CLK) if (CE) Q <= D;
endmodule
module DFFS(input wire D, CLK, SET, output reg Q);
parameter INIT = 1'b1;
initial Q = INIT;
always @(posedge CLK) Q <= SET ? 1'b1 : D;
endmodule
module DFFSE(input wire D, CLK, CE, SET, output reg Q);
parameter INIT = 1'b1;
initial Q = INIT;
always @(posedge CLK) if (SET) Q <= 1'b1; else if (CE) Q <= D;
endmodule
module DFFR(input wire D, CLK, RESET, output reg Q);
parameter INIT = 1'b0;
initial Q = INIT;
always @(posedge CLK) Q <= RESET ? 1'b0 : D;
endmodule
module DFFRE(input wire D, CLK, CE, RESET, output reg Q);
parameter INIT = 1'b0;
initial Q = INIT;
always @(posedge CLK) if (RESET) Q <= 1'b0; else if (CE) Q <= D;
endmodule
module DFFP(input wire D, CLK, PRESET, output reg Q);
parameter INIT = 1'b1;
initial Q = INIT;
always @(posedge CLK or posedge PRESET) if (PRESET) Q <= 1'b1; else Q <= D;
endmodule
module DFFPE(input wire D, CLK, CE, PRESET, output reg Q);
parameter INIT = 1'b1;
initial Q = INIT;
always @(posedge CLK or posedge PRESET) if (PRESET) Q <= 1'b1; else if (CE) Q <= D;
endmodule
module DFFC(input wire D, CLK, CLEAR, output reg Q);
parameter INIT = 1'b0;
initial Q = INIT;
always @(posedge CLK or posedge CLEAR) if (CLEAR) Q <= 1'b0; else Q <= D;
endmodule
module DFFCE(input wire D, CLK, CE, CLEAR, output reg Q);
parameter INIT = 1'b0;
initial Q = INIT;
always @(posedge CLK or posedge CLEAR) if (CLEAR) Q <= 1'b0; else if (CE) Q <= D;
endmodule

// --- распределённая память (LUT) 16 x 4: запись по такту, чтение без такта ---
module RAM16S4(input wire CLK, WRE, input wire [3:0] AD, DI, output wire [3:0] DO);
parameter INIT_0 = 16'h0, INIT_1 = 16'h0, INIT_2 = 16'h0, INIT_3 = 16'h0;
reg [3:0] mem [0:15];
integer i;
initial for (i = 0; i < 16; i = i + 1) mem[i] = {INIT_3[i], INIT_2[i], INIT_1[i], INIT_0[i]};
always @(posedge CLK) if (WRE) mem[AD] <= DI;
assign DO = mem[AD];
endmodule
module RAM16SDP4(input wire CLK, WRE, input wire [3:0] WAD, RAD, DI, output wire [3:0] DO);
parameter INIT_0 = 16'h0, INIT_1 = 16'h0, INIT_2 = 16'h0, INIT_3 = 16'h0;
reg [3:0] mem [0:15];
integer i;
initial for (i = 0; i < 16; i = i + 1) mem[i] = {INIT_3[i], INIT_2[i], INIT_1[i], INIT_0[i]};
always @(posedge CLK) if (WRE) mem[WAD] <= DI;
assign DO = mem[RAD];
endmodule

module RAM16SDP2(input wire CLK, WRE, input wire [3:0] WAD, RAD, input wire [1:0] DI, output wire [1:0] DO);
parameter INIT_0 = 16'h0, INIT_1 = 16'h0;
reg [1:0] mem [0:15];
integer i;
initial for (i = 0; i < 16; i = i + 1) mem[i] = {INIT_1[i], INIT_0[i]};
always @(posedge CLK) if (WRE) mem[WAD] <= DI;
assign DO = mem[RAD];
endmodule

// --- блоки BSRAM 16 Кбит ---
`define GW_INIT_PARAMS \
parameter INIT_RAM_00 = 256'h0, INIT_RAM_01 = 256'h0, INIT_RAM_02 = 256'h0, INIT_RAM_03 = 256'h0, \
          INIT_RAM_04 = 256'h0, INIT_RAM_05 = 256'h0, INIT_RAM_06 = 256'h0, INIT_RAM_07 = 256'h0, \
          INIT_RAM_08 = 256'h0, INIT_RAM_09 = 256'h0, INIT_RAM_0A = 256'h0, INIT_RAM_0B = 256'h0, \
          INIT_RAM_0C = 256'h0, INIT_RAM_0D = 256'h0, INIT_RAM_0E = 256'h0, INIT_RAM_0F = 256'h0, \
          INIT_RAM_10 = 256'h0, INIT_RAM_11 = 256'h0, INIT_RAM_12 = 256'h0, INIT_RAM_13 = 256'h0, \
          INIT_RAM_14 = 256'h0, INIT_RAM_15 = 256'h0, INIT_RAM_16 = 256'h0, INIT_RAM_17 = 256'h0, \
          INIT_RAM_18 = 256'h0, INIT_RAM_19 = 256'h0, INIT_RAM_1A = 256'h0, INIT_RAM_1B = 256'h0, \
          INIT_RAM_1C = 256'h0, INIT_RAM_1D = 256'h0, INIT_RAM_1E = 256'h0, INIT_RAM_1F = 256'h0, \
          INIT_RAM_20 = 256'h0, INIT_RAM_21 = 256'h0, INIT_RAM_22 = 256'h0, INIT_RAM_23 = 256'h0, \
          INIT_RAM_24 = 256'h0, INIT_RAM_25 = 256'h0, INIT_RAM_26 = 256'h0, INIT_RAM_27 = 256'h0, \
          INIT_RAM_28 = 256'h0, INIT_RAM_29 = 256'h0, INIT_RAM_2A = 256'h0, INIT_RAM_2B = 256'h0, \
          INIT_RAM_2C = 256'h0, INIT_RAM_2D = 256'h0, INIT_RAM_2E = 256'h0, INIT_RAM_2F = 256'h0, \
          INIT_RAM_30 = 256'h0, INIT_RAM_31 = 256'h0, INIT_RAM_32 = 256'h0, INIT_RAM_33 = 256'h0, \
          INIT_RAM_34 = 256'h0, INIT_RAM_35 = 256'h0, INIT_RAM_36 = 256'h0, INIT_RAM_37 = 256'h0, \
          INIT_RAM_38 = 256'h0, INIT_RAM_39 = 256'h0, INIT_RAM_3A = 256'h0, INIT_RAM_3B = 256'h0, \
          INIT_RAM_3C = 256'h0, INIT_RAM_3D = 256'h0, INIT_RAM_3E = 256'h0, INIT_RAM_3F = 256'h0; \
localparam [16383:0] INIT_ALL = {INIT_RAM_3F, INIT_RAM_3E, INIT_RAM_3D, INIT_RAM_3C, INIT_RAM_3B, INIT_RAM_3A, \
    INIT_RAM_39, INIT_RAM_38, INIT_RAM_37, INIT_RAM_36, INIT_RAM_35, INIT_RAM_34, INIT_RAM_33, INIT_RAM_32, \
    INIT_RAM_31, INIT_RAM_30, INIT_RAM_2F, INIT_RAM_2E, INIT_RAM_2D, INIT_RAM_2C, INIT_RAM_2B, INIT_RAM_2A, \
    INIT_RAM_29, INIT_RAM_28, INIT_RAM_27, INIT_RAM_26, INIT_RAM_25, INIT_RAM_24, INIT_RAM_23, INIT_RAM_22, \
    INIT_RAM_21, INIT_RAM_20, INIT_RAM_1F, INIT_RAM_1E, INIT_RAM_1D, INIT_RAM_1C, INIT_RAM_1B, INIT_RAM_1A, \
    INIT_RAM_19, INIT_RAM_18, INIT_RAM_17, INIT_RAM_16, INIT_RAM_15, INIT_RAM_14, INIT_RAM_13, INIT_RAM_12, \
    INIT_RAM_11, INIT_RAM_10, INIT_RAM_0F, INIT_RAM_0E, INIT_RAM_0D, INIT_RAM_0C, INIT_RAM_0B, INIT_RAM_0A, \
    INIT_RAM_09, INIT_RAM_08, INIT_RAM_07, INIT_RAM_06, INIT_RAM_05, INIT_RAM_04, INIT_RAM_03, INIT_RAM_02, \
    INIT_RAM_01, INIT_RAM_00};

module pROM(output reg [31:0] DO, input wire CLK, OCE, CE, RESET, input wire [13:0] AD);
parameter READ_MODE = 1'b0;
parameter BIT_WIDTH = 1;
parameter RESET_MODE = "SYNC";
`GW_INIT_PARAMS
reg [16383:0] mem;
initial begin mem = INIT_ALL; DO = 0; end
wire [13:0] base = BIT_WIDTH == 32 ? {AD[13:5], 5'b0} : BIT_WIDTH == 16 ? {AD[13:4], 4'b0} :
                   BIT_WIDTH == 8 ? {AD[13:3], 3'b0} : BIT_WIDTH == 4 ? {AD[13:2], 2'b0} :
                   BIT_WIDTH == 2 ? {AD[13:1], 1'b0} : AD;
always @(posedge CLK) begin
    if (RESET) DO <= 0;
    else if (CE) DO <= {{(32 - BIT_WIDTH){1'b0}}, mem[base +: BIT_WIDTH]};
end
endmodule

module SP(output reg [31:0] DO, input wire [31:0] DI, input wire [2:0] BLKSEL, input wire [13:0] AD,
          input wire WRE, CLK, CE, OCE, RESET);
parameter READ_MODE = 1'b0;
parameter WRITE_MODE = 2'b00;
parameter BIT_WIDTH = 32;
parameter BLK_SEL = 3'b000;
parameter RESET_MODE = "SYNC";
`GW_INIT_PARAMS
reg [16383:0] mem;
initial begin mem = INIT_ALL; DO = 0; end
wire [13:0] base = BIT_WIDTH == 32 ? {AD[13:5], 5'b0} : BIT_WIDTH == 16 ? {AD[13:4], 4'b0} :
                   BIT_WIDTH == 8 ? {AD[13:3], 3'b0} : BIT_WIDTH == 4 ? {AD[13:2], 2'b0} :
                   BIT_WIDTH == 2 ? {AD[13:1], 1'b0} : AD;
wire sel = BLKSEL == BLK_SEL;
integer b;
always @(posedge CLK) begin
    if (CE && sel && WRE) begin
        if (BIT_WIDTH == 32) begin for (b = 0; b < 4; b = b + 1) if (AD[b]) mem[base + 8 * b +: 8] <= DI[8 * b +: 8]; end
        else if (BIT_WIDTH == 16) begin for (b = 0; b < 2; b = b + 1) if (AD[b]) mem[base + 8 * b +: 8] <= DI[8 * b +: 8]; end
        else mem[base +: BIT_WIDTH] <= DI[BIT_WIDTH - 1:0];
    end
    if (RESET) DO <= 0;
    else if (CE && sel) begin
        if (!WRE) DO <= {{(32 - BIT_WIDTH){1'b0}}, mem[base +: BIT_WIDTH]};
        else if (WRITE_MODE == 2'b01) DO <= DI;                                          // запись насквозь
        else if (WRITE_MODE == 2'b10) DO <= {{(32 - BIT_WIDTH){1'b0}}, mem[base +: BIT_WIDTH]};  // чтение до записи
    end
end
endmodule

module SDPB(output reg [31:0] DO, input wire [31:0] DI, input wire [2:0] BLKSELA, BLKSELB,
            input wire [13:0] ADA, ADB, input wire CLKA, CLKB, CEA, CEB, OCE, RESETA, RESETB);
parameter READ_MODE = 1'b0;
parameter BIT_WIDTH_0 = 32;
parameter BIT_WIDTH_1 = 32;
parameter BLK_SEL_0 = 3'b000;
parameter BLK_SEL_1 = 3'b000;
parameter RESET_MODE = "SYNC";
`GW_INIT_PARAMS
reg [16383:0] mem;
initial begin mem = INIT_ALL; DO = 0; end
wire [13:0] base_a = BIT_WIDTH_0 == 32 ? {ADA[13:5], 5'b0} : BIT_WIDTH_0 == 16 ? {ADA[13:4], 4'b0} :
                     BIT_WIDTH_0 == 8 ? {ADA[13:3], 3'b0} : BIT_WIDTH_0 == 4 ? {ADA[13:2], 2'b0} :
                     BIT_WIDTH_0 == 2 ? {ADA[13:1], 1'b0} : ADA;
wire [13:0] base_b = BIT_WIDTH_1 == 32 ? {ADB[13:5], 5'b0} : BIT_WIDTH_1 == 16 ? {ADB[13:4], 4'b0} :
                     BIT_WIDTH_1 == 8 ? {ADB[13:3], 3'b0} : BIT_WIDTH_1 == 4 ? {ADB[13:2], 2'b0} :
                     BIT_WIDTH_1 == 2 ? {ADB[13:1], 1'b0} : ADB;
integer b;
always @(posedge CLKA) if (CEA && BLKSELA == BLK_SEL_0) begin
    if (BIT_WIDTH_0 == 32) begin for (b = 0; b < 4; b = b + 1) if (ADA[b]) mem[base_a + 8 * b +: 8] <= DI[8 * b +: 8]; end
    else if (BIT_WIDTH_0 == 16) begin for (b = 0; b < 2; b = b + 1) if (ADA[b]) mem[base_a + 8 * b +: 8] <= DI[8 * b +: 8]; end
    else mem[base_a +: BIT_WIDTH_0] <= DI[BIT_WIDTH_0 - 1:0];
end
always @(posedge CLKB) begin
    if (RESETB) DO <= 0;
    else if (CEB && BLKSELB == BLK_SEL_1) DO <= {{(32 - BIT_WIDTH_1){1'b0}}, mem[base_b +: BIT_WIDTH_1]};
end
endmodule

// Истинно двухпортовый блок (15.11.2026: буфер дорожки дисковода 1541, Gowin_DPB_trkbuf): порты A и B по
// 16 бит, каждый пишет и читает; адрес — в битах, как у SP (у 16 бит AD[1:0] — разрешение байтов). WRITE_MODE
// 00 — выход при записи не меняется, 01 — запись насквозь, 10 — чтение до записи.
module DPB(output reg [15:0] DOA, DOB, input wire [15:0] DIA, DIB, input wire [13:0] ADA, ADB,
           input wire [2:0] BLKSELA, BLKSELB, input wire CLKA, CLKB, CEA, CEB, OCEA, OCEB, RESETA, RESETB, WREA, WREB);
parameter READ_MODE0 = 1'b0;
parameter READ_MODE1 = 1'b0;
parameter WRITE_MODE0 = 2'b00;
parameter WRITE_MODE1 = 2'b00;
parameter BIT_WIDTH_0 = 16;
parameter BIT_WIDTH_1 = 16;
parameter BLK_SEL_0 = 3'b000;
parameter BLK_SEL_1 = 3'b000;
parameter RESET_MODE = "SYNC";
`GW_INIT_PARAMS
reg [16383:0] mem;
initial begin mem = INIT_ALL; DOA = 0; DOB = 0; end
wire [13:0] base_a = BIT_WIDTH_0 == 16 ? {ADA[13:4], 4'b0} : BIT_WIDTH_0 == 8 ? {ADA[13:3], 3'b0} :
                     BIT_WIDTH_0 == 4 ? {ADA[13:2], 2'b0} : BIT_WIDTH_0 == 2 ? {ADA[13:1], 1'b0} : ADA;
wire [13:0] base_b = BIT_WIDTH_1 == 16 ? {ADB[13:4], 4'b0} : BIT_WIDTH_1 == 8 ? {ADB[13:3], 3'b0} :
                     BIT_WIDTH_1 == 4 ? {ADB[13:2], 2'b0} : BIT_WIDTH_1 == 2 ? {ADB[13:1], 1'b0} : ADB;
integer ba, bb;
always @(posedge CLKA) if (CEA && BLKSELA == BLK_SEL_0) begin
    if (WREA) begin
        if (BIT_WIDTH_0 == 16) begin for (ba = 0; ba < 2; ba = ba + 1) if (ADA[ba]) mem[base_a + 8 * ba +: 8] <= DIA[8 * ba +: 8]; end
        else mem[base_a +: BIT_WIDTH_0] <= DIA[BIT_WIDTH_0 - 1:0];
    end
    if (RESETA) DOA <= 0;
    else if (!WREA) DOA <= {{(16 - BIT_WIDTH_0){1'b0}}, mem[base_a +: BIT_WIDTH_0]};
    else if (WRITE_MODE0 == 2'b01) DOA <= DIA;
    else if (WRITE_MODE0 == 2'b10) DOA <= {{(16 - BIT_WIDTH_0){1'b0}}, mem[base_a +: BIT_WIDTH_0]};
end
always @(posedge CLKB) if (CEB && BLKSELB == BLK_SEL_1) begin
    if (WREB) begin
        if (BIT_WIDTH_1 == 16) begin for (bb = 0; bb < 2; bb = bb + 1) if (ADB[bb]) mem[base_b + 8 * bb +: 8] <= DIB[8 * bb +: 8]; end
        else mem[base_b +: BIT_WIDTH_1] <= DIB[BIT_WIDTH_1 - 1:0];
    end
    if (RESETB) DOB <= 0;
    else if (!WREB) DOB <= {{(16 - BIT_WIDTH_1){1'b0}}, mem[base_b +: BIT_WIDTH_1]};
    else if (WRITE_MODE1 == 2'b01) DOB <= DIB;
    else if (WRITE_MODE1 == 2'b10) DOB <= {{(16 - BIT_WIDTH_1){1'b0}}, mem[base_b +: BIT_WIDTH_1]};
end
endmodule

// --- такты: из стенда (c64_tb.sv) ---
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
// FBDIV_SEL 21 — системная PLL C64 (66 / 33 МГц), иначе — HDMI (371,25 МГц: такт hclk5 модели не нужен)
generate if (FBDIV_SEL == 21) begin : g_sys
    assign CLKOUT = c64_tb.clk66, CLKOUTD = c64_tb.clk33, LOCK = c64_tb.lock;
end else begin : g_hdmi
    assign CLKOUT = 1'b0, CLKOUTD = 1'b0, LOCK = c64_tb.lock;
end endgenerate
assign CLKOUTP = CLKOUT, CLKOUTD3 = 1'b0;
endmodule

module CLKDIV(input wire HCLKIN, RESETN, CALIB, output wire CLKOUT);
parameter DIV_MODE = "2";
parameter GSREN = "false";
assign CLKOUT = c64_tb.hclk;
endmodule
`default_nettype wire
