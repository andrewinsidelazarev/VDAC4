// SPDX-License-Identifier: Apache-2.0
//
// Стенд запуска выхода HDMI (24.12.2026): fpga/pc_hdmi_start.sv вместе с настоящими моделями блоков ПЛИС из
// библиотеки Gowin — делителем CLKDIV (на 5) и сериализатором OSER10. Модели в хранилище не лежат:
// tests/run_rtl.py берёт их из установленного Gowin (нет Gowin — стенд пропускается).
//
// ЧТО ПРОВЕРЯЕМ. Сериализатор раз в пять быстрых тактов переписывает принятое слово (внутренний сигнал d_up0).
// Делать это рядом с фронтом такта точек (PCLK) нельзя: слово в этот миг меняется. Стенд меряет время от фронта PCLK
// до мига «переписать слово» в 60 запусках. В каждом запуске ФАПЧ захватывается в свой миг; задержки тактов взяты из
// файла задержек сборки (наименьшие, обычные, наибольшие), время доезда сброса до сериализатора — от 1,0 нс
// до 1,6, 2,1 и 2,6 нс для этих трёх случаев (настоящее время сборки проверяет tools/hdmi_reset.py).
// Рядом с каждым новым запуском стоит старый: тот же делитель, но сериализатор без сброса (так было до b40).
// Требуется:
//   1) новый запуск: миг «переписать слово» всегда не ближе 7 нс к фронтам PCLK с обеих сторон (период 37,04 нс);
//   2) при одинаковых задержках место одно и то же, когда бы ни захватилась ФАПЧ;
//   3) второй сериализатор, у которого дорога сброса другой длины, начинает счёт с того же быстрого такта;
//   4) старый запуск: места разные, и хотя бы раз выходит опасное, ближе 1,5 нс к фронту. Так стенд доказывает,
//      что умеет видеть саму поломку, а не только хороший случай;
//   5) короткий захват до пуска не включает выход. Провал после пуска только ставит video_lost.
//   6) восстановленные с выводов по переданному такту два слова совпадают со входным, младший бит первый.
`timescale 1ps/1ps
module tb_hdmi_start;
    localparam int N  = 60;                      // число запусков
    localparam int TF = 7408;                    // период быстрого такта 135 МГц, пс
    localparam int TP = 5 * TF;                  // период такта точек
    localparam int TC = 32328;                   // при 30,9375 МГц, пс
    localparam int SAFE = 7000, DANGER = 3000;

    GSR GSR(.GSRI(1'b1));                        // модели Gowin ссылаются на общий сброс ПЛИС по этому имени
    reg pll = 1'b0;
    always #(TF / 2) pll = ~pll;                 // быстрый такт с ФАПЧ: идёт всегда

    integer errors = 0;
    reg [N-1:0] done = '0;
    time d_new [0:N-1], d_old [0:N-1];           // время от фронта PCLK до «переписать слово»

    genvar g;
    generate for (g = 0; g < N; g = g + 1) begin : u
        localparam int CORNER = g % 3;           // задержки: 0 — наименьшие, 1 — обычные, 2 — наибольшие
        localparam int ROUTE  = (g / 3) % 5;     // дорога сброса: пять разных длин
        localparam int TDIV = CORNER == 0 ? 283  : CORNER == 1 ? 329  : 375;    // ФАПЧ → вход делителя
        localparam int TFC  = CORNER == 0 ? 84   : CORNER == 1 ? 102  : 120;    // ФАПЧ → FCLK сериализатора
        localparam int TPC  = CORNER == 0 ? 1511 : CORNER == 1 ? 1893 : 2274;   // делитель → такт точек у потребителей
        localparam int TMAX = CORNER == 0 ? 1600 : CORNER == 1 ? 2100 : 2600;
        localparam int TR   = 1000 + (TMAX - 1000) * ROUTE / 4;                 // спад такта точек → вход RESET
        localparam int TR2  = TMAX + 1000 - TR;  // у второго сериализатора дорога другая

        reg clk = 1'b0;                          // такт процессора: в каждом запуске сдвинут по-своему
        initial begin #((g * 2711) % TC + 1); forever #(TC / 2) clk = ~clk; end
        reg lock = 1'b0;
        wire #(TDIV) f_div = pll;
        wire #(TFC)  f_os  = pll;
        wire clkout, video_on, video_lost, hrun, q, q2, q_old;
        wire [3:0] srst;
        CLKDIV #(.DIV_MODE("5")) div5(.CLKOUT(clkout), .HCLKIN(f_div), .RESETN(video_on), .CALIB(1'b0));
        wire #(TPC) pclk = clkout;
        // Укороченная выдержка на стенде. Полную проверяет pc_model2.
        pc_hdmi_start #(.LOCK_BITS(4)) start(.clk(clk), .lock(lock), .hclk(pclk), .video_on(video_on), .video_lost(video_lost),
            .hrun(hrun), .srst(srst));
        wire srst_far, srst_far2;
        assign #(TR) srst_far = srst[0];
        assign #(TR2) srst_far2 = srst[1];
        reg [9:0] d = 10'd0;                     // слова на входе: каждое не похоже на соседнее
        always @(posedge pclk) d <= d + 10'd1;
        OSER10 os(.Q(q), .D0(d[0]), .D1(d[1]), .D2(d[2]), .D3(d[3]), .D4(d[4]), .D5(d[5]), .D6(d[6]), .D7(d[7]),
            .D8(d[8]), .D9(d[9]), .PCLK(pclk), .FCLK(f_os), .RESET(srst_far));
        OSER10 os2(.Q(q2), .D0(d[0]), .D1(d[1]), .D2(d[2]), .D3(d[3]), .D4(d[4]), .D5(d[5]), .D6(d[6]), .D7(d[7]),
            .D8(d[8]), .D9(d[9]), .PCLK(pclk), .FCLK(f_os), .RESET(srst_far2));
        OSER10 old(.Q(q_old), .D0(d[0]), .D1(d[1]), .D2(d[2]), .D3(d[3]), .D4(d[4]), .D5(d[5]), .D6(d[6]), .D7(d[7]),
            .D8(d[8]), .D9(d[9]), .PCLK(pclk), .FCLK(f_os), .RESET(1'b0));

        wire qclk;
        OSER10 osc(.Q(qclk), .D0(1'b1), .D1(1'b1), .D2(1'b1), .D3(1'b1), .D4(1'b1), .D5(1'b0), .D6(1'b0), .D7(1'b0),
            .D8(1'b0), .D9(1'b0), .PCLK(pclk), .FCLK(f_os), .RESET(srst_far2));
        reg [9:0] din = 0, delayed = 0, expected = 0;
        always @(posedge pclk) begin din <= d; delayed <= din; end
        integer serial_words = 0, bit_no = 0, serial_bad = 0;
        reg receiving = 0;
        always @(f_os) begin
            #1;  // выходы моделей после неблокирующих присваиваний
            if (!receiving && qclk === 1'b1 && hrun) receiving = 1;
            if (receiving) begin
                if (bit_no == 0) expected = delayed;
                if (qclk !== (bit_no < 5) || q !== expected[bit_no] || q2 !== expected[bit_no])
                    serial_bad = serial_bad + 1;
                if (bit_no == 9) begin bit_no = 0; serial_words = serial_words + 1; end
                else bit_no = bit_no + 1;
            end
        end

        time tp = 0, a = 0, b = 0;
        integer n = 0, bad = 0, apart = 0;
        always @(posedge pclk) tp = $time;
        always @(posedge f_os) if (hrun && tp != 0) begin
            if (!srst_far && !srst_far2 && os.d_up0 !== os2.d_up0) apart = apart + 1;
            if (os.d_up0 === 1'b1 && !srst_far) begin
                n = n + 1;
                if (n == 1) a = $time - tp;
                else if ($time - tp != a) bad = bad + 1;       // место внутри одного запуска не гуляет
            end
            if (old.d_up0 === 1'b1) b = $time - tp;
        end

        initial begin
            #(50000 + g * 7919) lock = 1'b1;
            repeat (2) begin
                #(TC*12) lock = 1'b0;
                #(TC*5);
                if (video_on || video_lost || hrun || srst !== 4'hf) begin
                    errors = errors + 1; $display("ОШИБКА запуск %0d: ложный захват LOCK", g);
                end
                lock = 1'b1;
            end
            #16000000;
            if (!video_on || !hrun || video_lost) begin errors = errors + 1; $display("ОШИБКА запуск %0d: выход не запустился", g); end
            if (g % 4 == 1) begin lock = 1'b0; #300000 lock = 1'b1; #1000000; end    // провал LOCK уже на ходу
            if (video_lost != (g % 4 == 1) || !video_on || srst != 0) begin errors = errors + 1; $display("ОШИБКА запуск %0d: провал LOCK обработан неверно", g); end
            if (apart) begin errors = errors + 1; $display("ОШИБКА запуск %0d: сериализаторы начали счёт с разных тактов", g); end
            if (serial_bad || serial_words < 300) begin
                errors = errors + 1;
                $display("ОШИБКА запуск %0d: принято слов %0d, ошибок в битах %0d", g, serial_words, serial_bad);
            end
            if (n < 300 || bad) begin errors = errors + 1; $display("ОШИБКА запуск %0d: слов %0d, место гуляло %0d раз", g, n, bad); end
            if (a < SAFE || a > TP - SAFE) begin
                errors = errors + 1;
                $display("ОШИБКА запуск %0d: слово переписывается через %0d пс после фронта PCLK — близко к фронту", g, a);
            end
            d_new[g] = a; d_old[g] = b;
            done[g] = 1'b1;
        end
    end endgenerate

    integer i, risky;
    time lo, hi, olo, ohi;
    initial begin
        wait (&done);
        risky = 0; lo = d_new[0]; hi = d_new[0]; olo = d_old[0]; ohi = d_old[0];
        for (i = 0; i < N; i = i + 1) begin
            if (d_new[i] < lo) lo = d_new[i];
            if (d_new[i] > hi) hi = d_new[i];
            if (d_old[i] < olo) olo = d_old[i];
            if (d_old[i] > ohi) ohi = d_old[i];
            if (d_old[i] < DANGER || d_old[i] > TP - DANGER) risky = risky + 1;
            // запуски с одинаковыми задержками (номера отличаются на 15) обязаны дать одно и то же место
            if (i >= 15 && d_new[i] != d_new[i % 15]) begin
                errors = errors + 1;
                $display("ОШИБКА: запуски %0d и %0d с одинаковыми задержками дали %0d и %0d пс", i % 15, i, d_new[i % 15], d_new[i]);
            end
        end
        $display("новый запуск: слово переписывается через %0d…%0d пс после фронта такта точек, период %0d пс", lo, hi, TP);
        $display("старый запуск: %0d…%0d пс, опасных запусков %0d из %0d", olo, ohi, risky, N);
        if (risky == 0) begin errors = errors + 1; $display("ОШИБКА: на старом запуске стенд не увидел опасного места"); end
        if (errors == 0) $display("PASS tb_hdmi_start: %0d запусков, место всегда далеко от фронтов", N);
        else $display("FAIL tb_hdmi_start: ошибок %0d", errors);
        $finish;
    end
    initial begin #200000000; $display("FAIL tb_hdmi_start: время вышло"); $finish; end
endmodule
