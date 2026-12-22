// SPDX-License-Identifier: Apache-2.0
// Встроенная SDRAM GW2AR (2M x 32) для модели ПК VDAC4 (22.12.2026): по тактам, без задержек — для Verilator.
// Такт микросхемы — перевёрнутый clk2 (pc_sdram.sv), поэтому команды берутся на спаде clk2.
// Чтение, CL = 2: команда на фронте 0 микросхемы, слово стоит на шине между фронтами 1 и 2 — pc_sdram берёт
// его на фронте 2 (значение до фронта). Времена и окна проверяет стенд с задержками tests/tb_sdram.sv.
module sdram_sim(
    input  wire        clk2,
    inout  wire [31:0] dq,
    input  wire [10:0] addr,
    input  wire [3:0]  dqm,
    input  wire [1:0]  ba,
    input  wire        cs_n, ras_n, cas_n, we_n
);
/* verilator no_inline_module */
reg [31:0] mem [0:2097151] /*verilator public_flat_rw*/;
reg [10:0] row [0:3];
wire [2:0]  command = {ras_n, cas_n, we_n};
wire [20:0] word = {ba, row[ba], addr[7:0]};
reg v0 = 0, v1 = 0;
reg [31:0] d0 = 0, d1 = 0;
always @(negedge clk2) begin
    v1 <= v0; d1 <= d0;
    v0 <= 1'b0;
    if (!cs_n) case (command)
        3'b011: row[ba] <= addr;                                   // ACTIVE
        3'b101: begin d0 <= mem[word]; v0 <= 1'b1; end              // READ
        3'b100: begin                                              // WRITE
            if (!dqm[3]) mem[word][31:24] <= dq[31:24];
            if (!dqm[2]) mem[word][23:16] <= dq[23:16];
            if (!dqm[1]) mem[word][15:8] <= dq[15:8];
            if (!dqm[0]) mem[word][7:0] <= dq[7:0];
        end
        default: ;
    endcase
end
assign dq = v1 ? d1 : 32'hzzzzzzzz;
endmodule
