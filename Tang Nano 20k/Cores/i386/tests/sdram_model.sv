// SPDX-License-Identifier: Apache-2.0
// Модель микросхемы SDRAM 64 Мбит × 32 (как встроенная в GW2AR-18) для стендов (22.12.2026).
// Хранит данные и следит за правилами обмена: времена tRCD, tRP, tRAS, tRC, tWR, открытые строки.
// Нарушение печатается строкой «ОШИБКА SDRAM» — стенд от неё проваливается.
// Данные при чтении появляются через tAC после фронта и пропадают через tOH после следующего — чтобы
// стенд ловил неверный момент приёма (между словами на шине x).
`timescale 1ns/1ps
module sdram_model #(
    parameter real tAC = 6.0, tOH = 2.5, tRCD = 18.0, tRP = 18.0, tRAS = 42.0, tRC = 60.0, tWR = 30.0
) (
    input  wire        clk, cke, cs_n, ras_n, cas_n, we_n,
    input  wire [1:0]  ba,
    input  wire [10:0] a,
    input  wire [3:0]  dqm,
    inout  wire [31:0] dq
);
    reg [31:0] mem [0:2097151];
    reg [31:0] dq_r = 32'hzzzzzzzz;
    assign dq = dq_r;

    reg        open [0:3];
    reg [10:0] row [0:3];
    real       t_act [0:3], t_pre [0:3], t_wr [0:3], t_ref;
    integer    errors = 0, cl = 0, i;
    reg        mode_set = 0;
    // чтение при CL = 2: команда на фронте 0, слово выходит после фронта 1 и верно к фронту 2
    reg        p1_v = 0;
    reg [31:0] p1_d = 0;
    reg        driving = 0;

    task bad(input [255:0] what);
        begin errors = errors + 1; $display("ОШИБКА SDRAM: %0s (время %0t)", what, $time); end
    endtask

    initial begin
        for (i = 0; i < 4; i = i + 1) begin open[i] = 0; t_act[i] = -1000; t_pre[i] = -1000; t_wr[i] = -1000; end
        t_ref = -1000;
    end

    wire [3:0]  cmd = {cs_n, ras_n, cas_n, we_n};
    wire [20:0] widx = {ba, row[ba], a[7:0]};
    always @(posedge clk) if (cke) begin
        // ---- выдача данных чтения: прежнее слово держится tOH, новое верно через tAC
        if (p1_v) begin
            dq_r <= #(tOH) 32'hxxxxxxxx;
            dq_r <= #(tAC) p1_d;
            driving <= 1;
        end else if (driving) begin
            dq_r <= #(tOH) 32'hxxxxxxxx;
            dq_r <= #(tAC) 32'hzzzzzzzz;
            driving <= 0;
        end
        p1_v <= 0;

        casez (cmd)
            4'b1???, 4'b0111: ;                                   // нет команды
            4'b0011: begin                                         // ACTIVE
                if (!mode_set) bad("ACTIVE до записи режима");
                if (open[ba]) bad("ACTIVE: строка банка уже открыта");
                if ($realtime - t_pre[ba] < tRP - 0.01) bad("ACTIVE: tRP");
                if ($realtime - t_act[ba] < tRC - 0.01) bad("ACTIVE: tRC");
                if ($realtime - t_ref < tRC - 0.01) bad("ACTIVE: tRC после регенерации");
                open[ba] = 1; row[ba] = a; t_act[ba] = $realtime;
            end
            4'b0101: begin                                         // READ
                if (!open[ba]) bad("READ: строка закрыта");
                if ($realtime - t_act[ba] < tRCD - 0.01) bad("READ: tRCD");
                if (cl != 2) bad("READ: модель знает только CL = 2");
                p1_v <= 1; p1_d <= mem[widx];
            end
            4'b0100: begin                                         // WRITE
                if (!open[ba]) bad("WRITE: строка закрыта");
                if ($realtime - t_act[ba] < tRCD - 0.01) bad("WRITE: tRCD");
                if (^dq === 1'bx && dqm != 4'b1111) bad("WRITE: данные не определены");
                if (!dqm[0]) mem[widx][7:0]   = dq[7:0];
                if (!dqm[1]) mem[widx][15:8]  = dq[15:8];
                if (!dqm[2]) mem[widx][23:16] = dq[23:16];
                if (!dqm[3]) mem[widx][31:24] = dq[31:24];
                t_wr[ba] = $realtime;
            end
            4'b0010: begin                                         // PRECHARGE
                for (i = 0; i < 4; i = i + 1) if (a[10] || i == ba) begin
                    if (open[i] && $realtime - t_act[i] < tRAS - 0.01) bad("PRECHARGE: tRAS");
                    if ($realtime - t_wr[i] < tWR - 0.01) bad("PRECHARGE: tWR");
                    if (open[i]) t_pre[i] = $realtime;
                    open[i] = 0;
                end
            end
            4'b0001: begin                                         // AUTO REFRESH
                for (i = 0; i < 4; i = i + 1) begin
                    if (open[i]) bad("REFRESH: строка открыта");
                    if ($realtime - t_pre[i] < tRP - 0.01) bad("REFRESH: tRP");
                    if ($realtime - t_act[i] < tRC - 0.01) bad("REFRESH: tRC");
                end
                if ($realtime - t_ref < tRC - 0.01) bad("REFRESH: tRC");
                t_ref = $realtime;
            end
            4'b0000: begin                                         // запись режима
                for (i = 0; i < 4; i = i + 1) if (open[i]) bad("MRS: строка открыта");
                cl = a[6:4]; mode_set = 1;
                if (a[2:0] != 3'b000) bad("MRS: модель знает только пакет длиной 1");
            end
            default: bad("неизвестная команда");
        endcase
    end
endmodule
