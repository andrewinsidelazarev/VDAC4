// SPDX-License-Identifier: Apache-2.0
//
// Заглушка OPL2/OPL3 (AdLib, Sound Blaster) для ПК VDAC4 (22.12.2026).
//
// Звук синтезирует ESP по записям в порты (они уходят ей через кольцо диспетчера портов). В ПЛИС остаётся
// только то, что программа читает обратно, — статус с флагами двух таймеров. По ним игры узнают карту:
// запускают таймер 1, ждут 80 мкс с небольшим и смотрят, встал ли флаг. Ждать ESP здесь нельзя — ответ
// опоздает, и игра решит, что карты нет. Так же сделаны таймеры YM2612 в ядре Mega Drive (md_ym_stub).
//
// Регистры (как у YM3812): 2 — начало счёта таймера 1 (шаг 80 мкс), 3 — таймера 2 (шаг 320 мкс),
// 4 — управление: бит 7 — сбросить флаги (остальные биты этой записи не действуют), бит 6 — не ставить
// флаг таймера 1, бит 5 — не ставить флаг таймера 2, бит 1 — пуск таймера 2, бит 0 — пуск таймера 1.
// Таймер считает вверх от записанного числа; после FFh ставит флаг и берёт число заново.
// Статус: бит 7 — есть флаг, бит 6 — таймер 1, бит 5 — таймер 2; остальные — 0 (так отвечает OPL2;
// OPL3 программы отличают по битам 1 и 2, равным 0, — подходит и это).
`default_nettype none
module pc_opl_stub #(
    parameter integer TICK = 2640           // тактов clk в 80 мкс (33 МГц)
) (
    input  wire       clk,
    input  wire       reset_n,
    input  wire       addr_we,              // запись номера регистра (порт 388h)
    input  wire       data_we,              // запись в регистр (порт 389h)
    input  wire [7:0] data,
    output wire [7:0] status
);
    reg [7:0]  index = 8'd0;
    reg [7:0]  preset1 = 8'd0, preset2 = 8'd0, cnt1 = 8'd0, cnt2 = 8'd0;
    reg        run1 = 1'b0, run2 = 1'b0, mask1 = 1'b0, mask2 = 1'b0, flag1 = 1'b0, flag2 = 1'b0;
    reg [11:0] div = 12'd0;                 // делитель до 80 мкс
    reg [1:0]  div4 = 2'd0;                 // ещё на 4 — шаг таймера 2
    wire       step1 = div == TICK - 1;
    wire       step2 = step1 && div4 == 2'd3;

    assign status = {flag1 | flag2, flag1, flag2, 5'b00000};

    always @(posedge clk) begin
        div <= step1 ? 12'd0 : div + 12'd1;
        if (step1) div4 <= div4 + 2'd1;

        if (run1 && step1) begin
            if (cnt1 == 8'hff) begin cnt1 <= preset1; if (!mask1) flag1 <= 1'b1; end
            else cnt1 <= cnt1 + 8'd1;
        end
        if (run2 && step2) begin
            if (cnt2 == 8'hff) begin cnt2 <= preset2; if (!mask2) flag2 <= 1'b1; end
            else cnt2 <= cnt2 + 8'd1;
        end

        if (addr_we) index <= data;
        if (data_we) case (index)
            8'h02: preset1 <= data;
            8'h03: preset2 <= data;
            8'h04: if (data[7]) begin
                flag1 <= 1'b0; flag2 <= 1'b0;
            end else begin
                mask1 <= data[6]; mask2 <= data[5];
                run1  <= data[0]; run2  <= data[1];
                if (data[0] && !run1) cnt1 <= preset1;      // пуск: счёт с записанного числа
                if (data[1] && !run2) cnt2 <= preset2;
            end
            default: ;
        endcase

        if (!reset_n) begin
            index <= 8'd0; run1 <= 1'b0; run2 <= 1'b0; mask1 <= 1'b0; mask2 <= 1'b0; flag1 <= 1'b0; flag2 <= 1'b0;
        end
    end
endmodule
`default_nettype wire
