// SPDX-License-Identifier: Apache-2.0
// Стенд контроллера SDRAM (22.12.2026): контроллер + модель микросхемы с проверкой времён.
// Запросы идут так, как их даёт верхний уровень ядра: импульс в такт clk, следующая команда —
// через три такта после записи и регенерации, после чтения — когда приняты все слова.
// CLK_DLY — на сколько наносекунд такт доходит до микросхемы позже (выходной триггер и вывод ПЛИС: на плате
// около 5 нс). Стенд гоняют при 0, 3 и 5,5 нс: приём данных должен попадать в окно при любой задержке.
// Запуск: python tests/run_rtl.py sdram sdram_d3 sdram_d55
`timescale 1ns/1ps
module tb_sdram;
    parameter real CLK_DLY = 0.0;
    reg clk2 = 0;
    always #8.081 clk2 = ~clk2;                  // 61,875 МГц
    reg clk = 0;
    always @(posedge clk2) clk <= ~clk;          // 30,94 МГц, фронты совпадают с clk2 (как от одной ФАПЧ)
    reg resetn = 0;

    reg         rd = 0, wr = 0, refresh = 0;
    reg  [3:0]  read_words = 1;
    reg  [22:0] addr = 0;
    reg  [31:0] wide_data = 0;
    reg  [3:0]  wide_mask = 0;
    wire [31:0] dout32;
    wire        data_ready, busy;
    wire [31:0] dq;
    wire [10:0] sa;
    wire [1:0]  sba;
    wire [3:0]  sdqm;
    wire        ncs, nras, ncas, nwe, sclk, scke;

    pc_sdram #(.INIT_WAIT(100)) dut (
        .clk(clk), .clk2(clk2), .resetn(resetn), .rd(rd), .wr(wr), .refresh(refresh), .read_words(read_words),
        .addr(addr), .wide_data(wide_data), .wide_mask(wide_mask), .dout32(dout32), .data_ready(data_ready), .busy(busy),
        .SDRAM_DQ(dq), .SDRAM_A(sa), .SDRAM_BA(sba), .SDRAM_nCS(ncs), .SDRAM_nRAS(nras), .SDRAM_nCAS(ncas),
        .SDRAM_nWE(nwe), .SDRAM_CLK(sclk), .SDRAM_CKE(scke), .SDRAM_DQM(sdqm));
    wire sclk_d;
    assign #(CLK_DLY) sclk_d = sclk;
    sdram_model chip (.clk(sclk_d), .cke(scke), .cs_n(ncs), .ras_n(nras), .cas_n(ncas), .we_n(nwe),
        .ba(sba), .a(sa), .dqm(sdqm), .dq(dq));

    integer errors = 0, checks = 0;
    reg [31:0] shadow [0:2097151];               // что должно лежать в памяти
    reg        known  [0:2097151];

    // ---- запись: импульс, затем два такта (верхний уровень выходит из ожидания на фронте +2)
    task do_write(input [22:0] a, input [31:0] d, input [3:0] m);
        begin
            @(posedge clk); #1; wr = 1; addr = a; wide_data = d; wide_mask = m;
            @(posedge clk); #1; wr = 0; wide_data = 32'hx; addr = 23'hx;      // данные вправе смениться сразу
            @(posedge clk); #1;
            if (m[0]) shadow[a[22:2]][7:0]   = d[7:0];
            if (m[1]) shadow[a[22:2]][15:8]  = d[15:8];
            if (m[2]) shadow[a[22:2]][23:16] = d[23:16];
            if (m[3]) shadow[a[22:2]][31:24] = d[31:24];
            if (m == 4'hf) known[a[22:2]] = 1;
        end
    endtask
    task do_refresh;
        begin
            @(posedge clk); #1; refresh = 1;
            @(posedge clk); #1; refresh = 0;
            @(posedge clk); #1;
        end
    endtask
    // Верхний уровень ядра берёт слово триггером: на фронте clk он видит data_ready и dout32 такими, какими
    // они были перед фронтом. Стенд берёт так же — через свои триггеры dr_q и d_q.
    reg        dr_q = 0;
    reg [31:0] d_q = 0;
    always @(posedge clk) begin dr_q <= data_ready; d_q <= dout32; end
    // ---- чтение n слов: сверяем принятые слова; lat — тактов clk без слова после импульса запроса
    integer lat, got, k;
    task do_read(input [22:0] a, input [3:0] nw);
        begin
            @(posedge clk); #1; rd = 1; addr = a; read_words = nw; lat = 0; got = 0;
            @(posedge clk); #1; rd = 0; addr = 23'hx;
            while (got < nw) begin
                if (dr_q) begin
                    checks = checks + 1;
                    if (known[a[22:2] + got] && d_q !== shadow[a[22:2] + got]) begin
                        errors = errors + 1;
                        $display("ОШИБКА чтение %h слово %0d: получено %h, ждали %h (время %0t)", a, got, d_q, shadow[a[22:2] + got], $time);
                    end
                    got = got + 1;
                end else lat = lat + 1;
                if (lat > 100) begin $display("ОШИБКА: чтение %h зависло", a); errors = errors + 1; $finish; end
                @(posedge clk); #1;
            end
        end
    endtask

    integer i, seed = 12345, first_lat;
    reg [22:0] ra;
    initial begin
        for (i = 0; i < 2097152; i = i + 1) known[i] = 0;
        repeat (10) @(posedge clk); resetn = 1;
        wait (!busy); @(posedge clk);

        // 1. запись и чтение по одному слову, все четыре банка
        do_write(23'h000000, 32'h11223344, 4'hf);
        do_write(23'h200004, 32'h55667788, 4'hf);
        do_write(23'h400008, 32'h99aabbcc, 4'hf);
        do_write(23'h7ffffc, 32'hddeeff00, 4'hf);
        do_read(23'h000000, 1); first_lat = lat;
        do_read(23'h200004, 1);
        do_read(23'h400008, 1);
        do_read(23'h7ffffc, 1);
        checks = checks + 1;
        // импульс rd на фронте 0, data_ready выставлен на фронте 3, слово взято на фронте 4: три такта без слова
        if (first_lat != 3) begin errors = errors + 1; $display("ОШИБКА: до первого слова %0d пустых тактов clk, ждали 3", first_lat); end

        // 2. запись по маске: меняются только выбранные байты
        do_write(23'h000000, 32'haaaaaaaa, 4'b0101);
        do_read(23'h000000, 1);
        do_write(23'h000000, 32'h00bb0000, 4'b0100);
        do_read(23'h000000, 1);

        // 3. пачки по 4 и по 8 слов
        for (i = 0; i < 16; i = i + 1) do_write(23'h012340 + i * 4, 32'hc0de0000 + i, 4'hf);
        do_read(23'h012340, 4);
        do_read(23'h012350, 4);
        do_read(23'h012340, 8);
        do_read(23'h012360, 8);

        // 4. регенерация между обменами
        do_refresh; do_read(23'h012340, 4);
        do_refresh; do_refresh; do_write(23'h012344, 32'h0badf00d, 4'hf); do_refresh; do_read(23'h012340, 4);

        // 5. случайная смесь: запись, чтение 1/4/8, регенерация — вплотную друг к другу
        for (i = 0; i < 4000; i = i + 1) begin
            ra = {$random(seed)} % 23'h7fffe0; ra[1:0] = 0;
            case ({$random(seed)} % 6)
                0, 1: do_write(ra, $random(seed), ({$random(seed)} % 4 == 0) ? $random(seed) : 4'hf);
                2:    do_read(ra, 1);
                3:    begin ra[3:0] = 0; do_read(ra, 4); end
                4:    begin ra[4:0] = 0; do_read(ra, 8); end
                5:    do_refresh;
            endcase
            // время от времени — чтение только что записанного места
            if (i % 7 == 0) begin do_write(ra, 32'h5a000000 + i, 4'hf); do_read(ra, 1); end
        end
        // 6. строка целиком: 256 слов записать, прочитать пачками по 8
        for (i = 0; i < 256; i = i + 1) do_write(23'h155000 + i * 4, {16'hface, i[15:0]}, 4'hf);
        for (i = 0; i < 256; i = i + 8) do_read(23'h155000 + i * 4, 8);

        errors = errors + chip.errors;
        if (errors == 0) $display("PASS tb_sdram (задержка такта %0.1f нс): %0d слов сверено, нарушений времён нет", CLK_DLY, checks);
        else $display("FAIL tb_sdram: ошибок %0d (из них микросхема %0d)", errors, chip.errors);
        $finish;
    end
endmodule
