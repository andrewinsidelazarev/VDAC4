// SPDX-License-Identifier: GPL-3.0-or-later
// События звука C64 VDAC4 (14.11.2026): каждая запись в регистр SID — слово с меткой времени в тактах C64 (1 МГц,
// enableSid машины) для ESP, которая синтезирует SID сама (как md_snd_events у Mega Drive):
//   [31] номер SID (0 — SID 1, 1 — SID 2), [30:26] регистр, [25:8] время [17:0], [7:0] байт.
// Время на стоянке машины (синхронизация кадра с HDMI) стоит вместе с ней. Полное время для ESP — stamp
// (LINK 0b): метка события — его младшие 18 бит, ESP разворачивает их по нему (кольцо 18 бит — 266 мс PAL).
`default_nettype none
module c64_snd_events(
    input  wire        clk,
    input  wire        tick,         // такт C64 (1 МГц)
    input  wire        wr,
    input  wire        num,
    input  wire [4:0]  addr,
    input  wire [7:0]  data,
    output reg         push=0,
    output reg  [31:0] word=0,
    output reg  [23:0] stamp=0       // время в тактах C64 (24 бита: 17 с PAL)
);
always @(posedge clk) begin
    if (tick) stamp<=stamp+24'd1;
    push<=wr;
    if (wr) word<={num,addr,stamp[17:0],data};
end
endmodule
`default_nettype wire
