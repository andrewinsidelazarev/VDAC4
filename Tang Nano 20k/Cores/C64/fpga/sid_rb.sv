// SPDX-License-Identifier: GPL-3.0-or-later
// Чтение SID обратно для C64 VDAC4 (14.11.2026). Звук синтезирует ESP по записям в регистры SID, а программы
// C64 ещё и читают SID: POT X/Y ($D419/$D41A — манипуляторы, мышь 1351), OSC3 и ENV3 ($D41B/$D41C — голос 3:
// так берут случайные числа из шума, отслеживают огибающую). Здесь — регистры SID 1, голос 3 (sid_voice из
// C64Nano: генератор, шум, огибающая) и генератор голоса 2 — только для синхронизации и кольцевой модуляции
// голоса 3. Составных волн нет (их таблицы — блоки BSRAM): OSC3 составной волны читается как 0. Остальные
// адреса и SID 2 отвечают последним записанным байтом, как sid_top (у настоящей микросхемы — то, что
// осталось на шине).
`default_nettype none
module sid_rb(
    input  wire       clk,
    input  wire       ce_1m,      // такт SID 1 МГц (enableSid машины; на стоянке — нет)
    input  wire       reset,
    input  wire       wr,         // запись: номер SID, адрес, байт
    input  wire       num,
    input  wire [4:0] addr,
    input  wire [7:0] din,
    input  wire [1:0] cs,         // выбор для чтения: [0] SID 1, [1] SID 2
    input  wire       mode,       // 0 — 6581, 1 — 8580
    input  wire [7:0] potx, poty,
    output wire [7:0] dout
);

reg [15:0] f2=0, f3=0;
reg [11:0] pw3=0;
reg [7:0] c2=0, c3=0, ad3=0, sr3=0;
reg [7:0] bus1=0, bus2=0;
always @(posedge clk) begin
    if (reset) begin
        f2<=0; f3<=0; pw3<=0; c2<=0; c3<=0; ad3<=0; sr3<=0; bus1<=0; bus2<=0;
    end else if (wr) begin
        if (num) bus2<=din;
        else begin
            bus1<=din;
            case (addr)
                5'h07: f2[7:0]<=din;
                5'h08: f2[15:8]<=din;
                5'h0b: c2<=din;
                5'h0e: f3[7:0]<=din;
                5'h0f: f3[15:8]<=din;
                5'h10: pw3[7:0]<=din;
                5'h11: pw3[11:8]<=din[3:0];
                5'h12: c3<=din;
                5'h13: ad3<=din;
                5'h14: sr3<=din;
                default: ;
            endcase
        end
    end
end

// генератор голоса 2: только старший бит — для синхронизации и кольцевой модуляции голоса 3 (тест-бит сбрасывает)
reg [23:0] acc2=0;
always @(posedge clk) if (reset || c2[3]) acc2<=0; else if (ce_1m) acc2<=acc2+{8'b0,f2};

wire [7:0] osc3, env3;
sid_voice v3(
    .clock(clk), .ce_1m(ce_1m), .reset(reset), .mode(mode),
    .freq(f3), .pw(pw3), .control(c3), .att_dec(ad3), .sus_rel(sr3),
    .osc_msb_in(acc2[23]),
    ._st_out(8'h00), .p_t_out(8'h00), .ps__out(8'h00), .pst_out(8'h00),
    .acc_t(), .osc_msb_out(), .voice_out(), .osc_out(osc3), .env_out(env3));

assign dout = !cs[0] ? bus2 :
              addr==5'h19 ? potx : addr==5'h1a ? poty : addr==5'h1b ? osc3 : addr==5'h1c ? env3 : bus1;
endmodule
`default_nettype wire
