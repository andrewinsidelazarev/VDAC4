// SPDX-License-Identifier: GPL-3.0-or-later
// Встроенная SDRAM GW2AR (2M x 32) для модели C64 VDAC4 (14.11.2026), по образцу tests/sdr_chip_model.v ядра MD:
// ACTIVE / READ / WRITE / LOAD MODE, CAS 2, одиночные доступы (sdram8 C64Nano — пакетов нет), маски байтов при
// записи; обновление и предзаряд — без последствий.
// Такт микросхемы — O_sdram_clk ядра, инверсия clk66 (ODDR): команды берутся на спаде clk66. Данные чтения
// модель держит на шине между фронтами T0+2 и T0+3 такта микросхемы (T0 — команда READ): sdram8 берёт их на
// фронте clk66, следующем за T0+2 (q = STATE_READ), — у настоящей микросхемы их там держат задержки вывода.
module sdr8_chip_model(
    input  wire        clk,
    inout  wire [31:0] dq,
    input  wire [10:0] addr,
    input  wire [3:0]  dqm,
    input  wire [1:0]  ba,
    input  wire        cs_n, ras_n, cas_n, we_n
);
/* verilator no_inline_module */
reg [31:0] mem [0:2097151] /*verilator public_flat_rw*/;
// Образ диска дисковода 1541 (15.11.2026): ключ +disk=ФАЙЛ — слова (hex, байт 4w+k — биты 8k…8k+7) с байта
// 100000 SDRAM (слово 40000), как его кладёт ESP мостом; run_model.py готовит файл из D64.
string disk_file;
initial if ($value$plusargs("disk=%s", disk_file)) $readmemh(disk_file, mem, 21'h40000);
reg [10:0] row [0:3];
wire [2:0] command = {ras_n, cas_n, we_n};
wire [20:0] col_addr = {ba, row[ba], addr[7:0]};
reg v0 = 0, v1 = 0, v2 = 0;
reg [31:0] d0, d1, d2;
always @(posedge clk) begin
    v2 <= v1; d2 <= d1;
    v1 <= v0; d1 <= d0;
    v0 <= 1'b0;
    if (!cs_n) case (command)
        3'b011: row[ba] <= addr;                                   // ACTIVE
        3'b101: begin d0 <= mem[col_addr]; v0 <= 1'b1; end          // READ
        3'b100: begin                                              // WRITE
            if (!dqm[3]) mem[col_addr][31:24] <= dq[31:24];
            if (!dqm[2]) mem[col_addr][23:16] <= dq[23:16];
            if (!dqm[1]) mem[col_addr][15:8] <= dq[15:8];
            if (!dqm[0]) mem[col_addr][7:0] <= dq[7:0];
        end
        default: ;
    endcase
end
assign dq = v2 ? d2 : 32'hzzzzzzzz;
endmodule
