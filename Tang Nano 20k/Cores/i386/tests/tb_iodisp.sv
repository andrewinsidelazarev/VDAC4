// SPDX-License-Identifier: Apache-2.0
// Стенд диспетчера портов и буфера диска (22.12.2026). Сам проверяет ответы и печатает итог.
// Процессор ПК здесь — задача cpu_io (один запрос шины), ESP — задачи esp_* и ответчик на «ожидание».
// Запуск: python tests/run_rtl.py
`timescale 1ns/1ps
module tb_iodisp;
    reg clk = 0, rst_n = 0;
    always #15 clk = ~clk;                       // 33 МГц
    reg rclk = 0;
    always #12 rclk = ~rclk;                     // такт LINK — свой, не связан с clk

    // шина процессора
    reg         req = 0, ack = 0, req_wr = 0;
    reg  [15:0] req_port = 0;
    reg  [3:0]  req_be = 0;
    reg  [31:0] req_wdata = 0;
    wire        fin;
    wire [31:0] rdata;
    // местные устройства
    reg         cpu_rst_n = 1;       // процессор работает
    wire        loc_stb, loc_wr;
    wire [2:0]  loc_dev;
    wire [15:0] loc_port;
    wire [3:0]  loc_be;
    wire [31:0] loc_wdata;
    reg  [31:0] loc_rdata = 32'hffffffff;
    // буфер диска
    wire        buf_stb, buf_wr, buf_sel, disk_last, net_last, disk_cmd;
    wire [15:0] buf_wdata, disk_rdata, net_rdata;
    wire [7:0]  disk_status;
    // сторона ESP
    reg         tab_we = 0;
    reg  [9:0]  tab_wa = 0;
    reg  [17:0] tab_wd = 0;
    reg  [8:0]  ring_ra = 0, ring_rp = 0;
    wire [31:0] ring_rd, wait_word;
    wire [8:0]  ring_wp;
    reg         resp_stb = 0;
    reg  [7:0]  resp_data = 0;
    wire [23:0] now;
    reg         ctl_we = 0, st_we = 0, mem_we = 0;
    reg         net_ctl_we = 0, net_mem_we = 0;      // буфер сетевой карты
    reg  [31:0] ctl_d = 0;
    reg  [7:0]  st_d = 0;
    reg  [9:0]  mem_wa = 0, mem_ra = 0;
    reg  [15:0] mem_wd = 0;
    wire [15:0] mem_rd, net_rd;
    wire [31:0] state_word, net_state;

    pc_iodisp #(.TABLE_HEX("zero_tab.hex"), .TICK_DIV(4)) dut (
        .clk(clk), .rst_n(rst_n), .cpu_rst_n(cpu_rst_n), .req(req), .ack(ack), .req_wr(req_wr), .req_port(req_port), .req_be(req_be),
        .req_wdata(req_wdata), .fin(fin), .rdata(rdata),
        .loc_stb(loc_stb), .loc_wr(loc_wr), .loc_dev(loc_dev), .loc_port(loc_port), .loc_be(loc_be),
        .loc_wdata(loc_wdata), .loc_rdata(loc_rdata),
        .buf_stb(buf_stb), .buf_wr(buf_wr), .buf_wdata(buf_wdata), .buf_sel(buf_sel), .buf_wait(buf_sel && !net_state[31]),
        .buf_rdata(buf_sel ? net_rdata : disk_rdata), .buf_last(buf_sel ? net_last : disk_last),
        .disk_status(disk_status), .disk_cmd(disk_cmd),
        .tab_we(tab_we), .tab_wa(tab_wa), .tab_wd(tab_wd),
        .ring_rclk(rclk), .ring_ra(ring_ra), .ring_rd(ring_rd), .ring_wp(ring_wp), .ring_rp(ring_rp),
        .wait_word(wait_word), .resp_stb(resp_stb), .resp_data(resp_data), .now(now));
    pc_blkbuf buf0 (
        .clk(clk), .rst_n(rst_n), .stb(buf_stb && !buf_sel), .wr(buf_wr), .wdata(buf_wdata), .rdata(disk_rdata), .last(disk_last),
        .cmd(disk_cmd), .status(disk_status),
        .ctl_we(ctl_we), .ctl_d(ctl_d), .st_we(st_we), .st_d(st_d),
        .mem_we(mem_we), .mem_wa(mem_wa), .mem_wd(mem_wd), .mem_rclk(rclk), .mem_ra(mem_ra), .mem_rd(mem_rd),
        .state_word(state_word));
    pc_blkbuf buf1 (
        .clk(clk), .rst_n(rst_n), .stb(buf_stb && buf_sel), .wr(buf_wr), .wdata(buf_wdata), .rdata(net_rdata), .last(net_last),
        .cmd(1'b0), .status(), .ctl_we(net_ctl_we), .ctl_d(ctl_d), .st_we(1'b0), .st_d(8'd0),
        .mem_we(net_mem_we), .mem_wa(mem_wa), .mem_wd(mem_wd), .mem_rclk(rclk), .mem_ra(mem_ra), .mem_rd(net_rd),
        .state_word(net_state));

    integer errors = 0, checks = 0;
    task check(input [255:0] what, input [31:0] got, input [31:0] want);
        begin
            checks = checks + 1;
            if (got !== want) begin
                errors = errors + 1;
                $display("ОШИБКА %0s: получено %h, ждали %h (время %0t)", what, got, want, $time);
            end
        end
    endtask

    // ---- местные устройства: журнал стробов; чтение отвечает {dev, порт, be} — видно, кого спросили
    integer loc_count = 0;
    reg [31:0] loc_last = 0;
    always @(posedge clk) if (loc_stb) begin
        loc_count <= loc_count + 1;
        loc_last  <= {loc_wr, loc_dev, loc_be, loc_port[11:0], 12'd0} | (loc_wr ? {20'd0, loc_wdata[11:0]} : 32'd0);
    end
    always @* loc_rdata = {4{4'hA, 1'b0, loc_dev}};   // байт A0h + номер устройства в каждом месте слова

    // ---- запрос процессора: возвращает слово ответа и число тактов
    reg [31:0] io_q;
    integer    io_cycles;
    task cpu_io(input wr, input [15:0] port, input [3:0] be, input [31:0] wdata);
        begin
            @(posedge clk); #1;
            req = 1; req_wr = wr; req_port = port; req_be = be; req_wdata = wdata; io_cycles = 0;
            while (!fin) begin @(posedge clk); #1; io_cycles = io_cycles + 1;
                if (io_cycles > 4000) begin $display("ОШИБКА: запрос порта %h завис", port); errors = errors + 1; $finish; end
            end
            io_q = rdata; ack = 1;
            @(posedge clk); #1; ack = 0; req = 0;
        end
    endtask

    // ---- ESP: запись таблицы, чтение кольца, буфер
    task esp_tab(input [9:0] port, input [7:0] val, input [2:0] rmode, input [2:0] wmode, input [2:0] dev);
        begin @(posedge clk); #1; tab_we = 1; tab_wa = port; tab_wd = {1'b0, dev, wmode, rmode, val};
              @(posedge clk); #1; tab_we = 0; end
    endtask
    reg [31:0] ev;
    task esp_pop;                    // взять одно событие из кольца (как ESP: слово по номеру, потом указатель)
        begin
            if (ring_rp == ring_wp) begin ev = 32'hdeadbeef; end
            else begin
                ring_ra = ring_rp; @(posedge rclk); @(posedge rclk); #1; ev = ring_rd;
                @(posedge clk); #1; ring_rp = ring_rp + 1;
            end
        end
    endtask
    task esp_mem(input [9:0] a, input [15:0] d);
        begin @(posedge clk); #1; mem_we = 1; mem_wa = a; mem_wd = d; @(posedge clk); #1; mem_we = 0; end
    endtask
    task esp_ctl(input [10:0] len, input [7:0] end_st);
        begin @(posedge clk); #1; ctl_we = 1; ctl_d = {7'd0, 1'b1, end_st, 5'd0, len}; @(posedge clk); #1; ctl_we = 0; end
    endtask
    task esp_status(input [7:0] s);
        begin @(posedge clk); #1; st_we = 1; st_d = s; @(posedge clk); #1; st_we = 0; end
    endtask

    task net_mem(input [9:0] a, input [15:0] d);
        begin @(posedge clk); #1; net_mem_we = 1; mem_wa = a; mem_wd = d; @(posedge clk); #1; net_mem_we = 0; end
    endtask
    task net_ctl(input [10:0] len);
        begin @(posedge clk); #1; net_ctl_we = 1; ctl_d = {7'd0, 1'b1, 8'd0, 5'd0, len}; @(posedge clk); #1; net_ctl_we = 0; end
    endtask

    // ---- ответчик ESP на «ожидание»: отвечает через resp_delay тактов байтом resp_byte, запоминает запрос
    integer    resp_delay = 20;
    reg [7:0]  resp_byte = 8'h00;
    reg [31:0] wait_seen = 0;
    reg [8:0]  wp_at_wait = 0;
    integer    waits = 0;
    integer    refill = 0;           // отвечая, положить в буфер сетевой карты часть из стольких слов
    integer    r;
    always @(posedge clk) if (wait_word[31] && !resp_stb) begin
        wait_seen  <= wait_word;
        wp_at_wait <= ring_wp;
        repeat (resp_delay) @(posedge clk);
        if (refill != 0) begin
            for (r = 0; r < refill; r = r + 1) net_mem(r, 16'h7700 + r);
            net_ctl(refill); refill = 0;
        end
        #1; resp_stb = 1; resp_data = resp_byte; waits = waits + 1;
        @(posedge clk); #1; resp_stb = 0;
    end

    integer i;
    reg [11:0] t0;
    initial begin
        repeat (5) @(posedge clk); rst_n = 1;
        // карта портов стенда
        esp_tab(10'h070, 8'hff, 3'd0, 3'd1, 3'd0);     // CMOS: номер — в кольцо
        esp_tab(10'h071, 8'hff, 3'd3, 3'd2, 3'd0);     // CMOS: ячейка — ждать ESP
        esp_tab(10'h064, 8'h1c, 3'd1, 3'd2, 3'd0);     // статус клавиатуры — из таблицы
        esp_tab(10'h020, 8'hff, 3'd4, 3'd3, 3'd1);     // PIC — местное устройство 1
        esp_tab(10'h021, 8'hff, 3'd4, 3'd3, 3'd1);
        esp_tab(10'h042, 8'hff, 3'd4, 3'd4, 3'd3);     // таймер, канал 2 — местное + кольцо
        esp_tab(10'h1f0, 8'hff, 3'd5, 3'd5, 3'd0);     // данные диска
        esp_tab(10'h1f2, 8'h00, 3'd1, 3'd1, 3'd0);
        esp_tab(10'h1f7, 8'hff, 3'd6, 3'd6, 3'd0);     // статус и команда диска
        esp_tab(10'h22e, 8'h7f, 3'd2, 3'd0, 3'd0);     // чтение с уведомлением

        // 1. запись в кольцо: out 70h, 8Fh
        cpu_io(1, 16'h0070, 4'b0001, 32'h0000008f);
        esp_pop; check("кольцо: запись 70h", {ev[31:20], ev[7:0]}, {2'd0, 10'h070, 8'h8f});
        check("кольцо пусто после чтения", ring_rp == ring_wp, 1);

        // 2. чтение с ожиданием: in al, 71h
        resp_byte = 8'ha5; resp_delay = 20;
        cpu_io(0, 16'h0070, 4'b0010, 32'd0);
        check("ожидание: ответ на месте байта 1", io_q, 32'hffffa5ff);
        check("ожидание: слово запроса", {wait_seen[31:30], wait_seen[25:16]}, {2'b10, 10'h071});
        check("ожидание: процессор стоял", io_cycles > 20, 1);

        // 3. чтение из таблицы: in al, 64h — без ESP, быстро
        cpu_io(0, 16'h0064, 4'b0001, 32'd0);
        check("таблица: статус клавиатуры", io_q, 32'hffffff1c);
        check("таблица: без ожидания", io_cycles < 6, 1);
        // ESP меняет ответ
        esp_tab(10'h064, 8'h1d, 3'd1, 3'd2, 3'd0);
        cpu_io(0, 16'h0064, 4'b0001, 32'd0);
        check("таблица: новый ответ", io_q[7:0], 8'h1d);

        // 4. слово: out 70h, ax — байт 0 в кольцо, байт 1 ждёт ESP; событие должно лечь раньше запроса
        waits = 0;
        cpu_io(1, 16'h0070, 4'b0011, 32'h00003412);
        check("слово: одно ожидание", waits, 1);
        check("слово: запрос — запись 71h, байт 34h", {wait_seen[31:30], wait_seen[25:16], wait_seen[7:0]}, {2'b11, 10'h071, 8'h34});
        check("слово: событие легло до запроса", wp_at_wait != ring_rp, 1);
        esp_pop; check("слово: событие 70h = 12h", {ev[31:20], ev[7:0]}, {2'd0, 10'h070, 8'h12});

        // 5. местное устройство: запись 20h, чтение 21h
        loc_count = 0;
        cpu_io(1, 16'h0020, 4'b0001, 32'h00000020);
        @(posedge clk);
        check("местное: строб записи, устройство 1, байт 0", loc_last[31:12], {1'b1, 3'd1, 4'b0001, 12'h020});
        cpu_io(0, 16'h0020, 4'b0010, 32'd0);
        check("местное: ответ устройства на месте байта 1", io_q, 32'hffffa1ff);
        @(posedge clk);
        check("местное: строб чтения, байт 1", loc_last[31:12], {1'b0, 3'd1, 4'b0010, 12'h020});
        check("местное: два строба", loc_count, 2);

        // 6. местное + кольцо: out 42h, 55h (порт 40h, байт 2)
        cpu_io(1, 16'h0040, 4'b0100, 32'h00550000);
        @(posedge clk);
        check("местное+кольцо: строб", loc_last[31:12], {1'b1, 3'd3, 4'b0100, 12'h040});
        esp_pop; check("местное+кольцо: событие", {ev[31:20], ev[7:0]}, {2'd0, 10'h042, 8'h55});

        // 7. чтение блока диска: ESP кладёт 4 слова, процессор выбирает их словами
        for (i = 0; i < 4; i = i + 1) esp_mem(i, 16'h1100 + i);
        esp_ctl(11'd4, 8'h80);
        esp_status(8'h58);
        cpu_io(0, 16'h01f4, 4'b1000, 32'd0);
        check("диск: статус «данные готовы»", io_q[31:24], 8'h58);
        for (i = 0; i < 3; i = i + 1) begin
            cpu_io(0, 16'h01f0, 4'b0011, 32'd0);
            check("диск: слово блока", io_q, {16'hffff, 16'h1100 + i[15:0]});
        end
        check("диск: событий до конца блока нет", ring_rp == ring_wp, 1);
        cpu_io(0, 16'h01f0, 4'b0011, 32'd0);
        check("диск: последнее слово", io_q, 32'hffff1103);
        cpu_io(0, 16'h01f4, 4'b1000, 32'd0);
        check("диск: статус «занят» сразу после блока", io_q[31:24], 8'h80);
        esp_pop; check("диск: событие конца блока чтения", {ev[31:20], ev[7:0]}, {2'd2, 10'h1f0, 8'h00});
        cpu_io(0, 16'h01f0, 4'b0011, 32'd0);
        check("диск: вне блока порт данных пуст", io_q, 32'hffffffff);
        check("диск: вне блока событий нет", ring_rp == ring_wp, 1);

        // 8. чтение двумя словами за запрос (insd): 4 слова за два запроса
        for (i = 0; i < 4; i = i + 1) esp_mem(i, 16'h2200 + i);
        esp_ctl(11'd4, 8'h50);
        cpu_io(0, 16'h01f0, 4'b1111, 32'd0);
        check("диск: два слова за запрос", io_q, 32'h22012200);
        cpu_io(0, 16'h01f0, 4'b1111, 32'd0);
        check("диск: вторые два слова", io_q, 32'h22032202);
        check("диск: статус конца блока 50h", disk_status, 8'h50);
        esp_pop; check("диск: одно событие конца блока", {ev[31:30], ev[7:0]}, {2'd2, 8'h00});
        check("диск: кольцо пусто", ring_rp == ring_wp, 1);

        // 9. запись блока: процессор пишет 2 слова, ESP читает их своим тактом
        esp_ctl(11'd2, 8'h80);
        esp_status(8'h58);
        cpu_io(1, 16'h01f0, 4'b0011, 32'h0000beef);
        cpu_io(1, 16'h01f0, 4'b0011, 32'h0000cafe);
        check("диск: после записи блока «занят»", disk_status, 8'h80);
        esp_pop; check("диск: событие конца блока записи", {ev[31:20], ev[7:0]}, {2'd2, 10'h1f0, 8'h01});
        mem_ra = 0; @(posedge rclk); @(posedge rclk); #1; check("диск: слово 0 у ESP", mem_rd, 16'hbeef);
        mem_ra = 1; @(posedge rclk); @(posedge rclk); #1; check("диск: слово 1 у ESP", mem_rd, 16'hcafe);

        // 10. команда диска: статус «занят» сразу, событие в кольце
        esp_status(8'h50);
        cpu_io(1, 16'h01f4, 4'b1000, 32'hec000000);
        cpu_io(0, 16'h01f4, 4'b1000, 32'd0);
        check("диск: «занят» сразу после команды", io_q[31:24], 8'h80);
        esp_pop; check("диск: команда ECh в кольце", {ev[31:20], ev[7:0]}, {2'd0, 10'h1f7, 8'hec});

        // 11. параметры и команда одним словом: порты 1F4…1F7, порядок событий — порядок портов
        esp_tab(10'h1f4, 8'h00, 3'd1, 3'd1, 3'd0);
        esp_tab(10'h1f5, 8'h00, 3'd1, 3'd1, 3'd0);
        esp_tab(10'h1f6, 8'ha0, 3'd1, 3'd1, 3'd0);
        cpu_io(1, 16'h01f4, 4'b1111, 32'h20e02211);
        esp_pop; check("порядок: 1F4h", {ev[29:20], ev[7:0]}, {10'h1f4, 8'h11});
        esp_pop; check("порядок: 1F5h", {ev[29:20], ev[7:0]}, {10'h1f5, 8'h22});
        esp_pop; check("порядок: 1F6h", {ev[29:20], ev[7:0]}, {10'h1f6, 8'he0});
        esp_pop; check("порядок: 1F7h", {ev[29:20], ev[7:0]}, {10'h1f7, 8'h20});

        // 12. чтение с уведомлением: ответ из таблицы и событие «прочитан»
        cpu_io(0, 16'h022c, 4'b0100, 32'd0);
        check("уведомление: ответ", io_q, 32'hff7fffff);
        esp_pop; check("уведомление: событие", ev[31:20], {2'd1, 10'h22e});

        // 13. пустые порты: устройства нет; выше 3FFh — тоже; 5xxh — служебные VGA (устройство 7)
        cpu_io(0, 16'h0300, 4'b1111, 32'd0);
        check("пустой порт", io_q, 32'hffffffff);
        cpu_io(0, 16'h0cf8, 4'b1111, 32'd0);
        check("порт выше 3FFh", io_q, 32'hffffffff);
        cpu_io(1, 16'h0cf8, 4'b1111, 32'h12345678);
        check("пустые порты кольцо не трогают", ring_rp == ring_wp, 1);
        cpu_io(0, 16'h0540, 4'b0001, 32'd0);
        check("служебный порт VGA: устройство 7", io_q, 32'hffffffa7);

        // 14. полное кольцо: процессор ждёт, событие не теряется
        @(posedge clk); #1; ring_rp = ring_wp + 9'd1;      // места нет
        fork
            cpu_io(1, 16'h0070, 4'b0001, 32'h00000077);
            begin repeat (40) @(posedge clk); #1; ring_rp = ring_wp; end   // ESP «дочитал»
        join
        check("полное кольцо: процессор ждал", io_cycles >= 40, 1);
        esp_pop; check("полное кольцо: событие цело", {ev[29:20], ev[7:0]}, {10'h070, 8'h77});

        // 16. «что записал, то и прочтёшь»: байт сразу в таблице, событие в кольце, режимы порта целы
        esp_tab(10'h1f3, 8'h00, 3'd1, 3'd7, 3'd0);
        cpu_io(1, 16'h01f0, 4'b1000, 32'haa000000);
        cpu_io(0, 16'h01f0, 4'b1000, 32'd0);
        check("эхо: записанный байт читается сразу", io_q[31:24], 8'haa);
        esp_pop; check("эхо: событие в кольце", {ev[31:20], ev[7:0]}, {2'd0, 10'h1f3, 8'haa});
        cpu_io(1, 16'h01f0, 4'b1000, 32'h55000000);
        cpu_io(0, 16'h01f0, 4'b1000, 32'd0);
        check("эхо: второй байт", io_q[31:24], 8'h55);
        esp_pop;
        esp_tab(10'h1f3, 8'h01, 3'd1, 3'd7, 3'd0);     // ESP ставит своё значение (подпись устройства)
        cpu_io(0, 16'h01f0, 4'b1000, 32'd0);
        check("эхо: значение от ESP", io_q[31:24], 8'h01);

        // 15. время в событиях идёт вперёд
        cpu_io(1, 16'h0070, 4'b0001, 32'h00000001); esp_pop; t0 = ev[19:8];
        repeat (100) @(posedge clk);
        cpu_io(1, 16'h0070, 4'b0001, 32'h00000002); esp_pop;
        check("время: метка выросла", (ev[19:8] - t0) >= 12'd25 && (ev[19:8] - t0) < 12'd40, 1);

        // 17. сброс процессора посреди ожидания ESP: начатое обращение брошено, следующее получает свой ответ
        esp_tab(10'h071, 8'hff, 3'd3, 3'd1, 3'd0);
        esp_tab(10'h064, 8'h1c, 3'd1, 3'd2, 3'd0);
        @(posedge clk); #1; req = 1; req_wr = 0; req_port = 16'h0070; req_be = 4'b0010;
        repeat (12) @(posedge clk);
        check("сброс: запрос к ESP стоит", wait_word[31], 1);
        #1; cpu_rst_n = 0; req = 0; repeat (4) @(posedge clk);
        check("сброс: запрос снят", wait_word[31], 0);
        #1; resp_data = 8'h99; resp_stb = 1; @(posedge clk); #1; resp_stb = 0;      // ответ ESP опоздал
        cpu_rst_n = 1; repeat (4) @(posedge clk);
        check("сброс: готового ответа нет", fin, 0);
        cpu_io(0, 16'h0064, 4'b0001, 32'd0);
        check("сброс: новое обращение получает свой ответ", io_q[7:0], 8'h1c);

        // 18. буфер сетевой карты: свой, обмен посреди сектора диска его не сбивает
        esp_tab(10'h310, 8'hff, 3'd5, 3'd5, 3'd0);
        while (ring_rp != ring_wp) esp_pop;
        for (i = 0; i < 4; i = i + 1) esp_mem(i, 16'h1100 + i);
        esp_ctl(11'd4, 8'h80);
        cpu_io(0, 16'h01f0, 4'b0011, 32'd0);
        for (i = 0; i < 3; i = i + 1) net_mem(i, 16'h5500 + i);
        net_ctl(11'd3); waits = 0;
        cpu_io(0, 16'h0310, 4'b0011, 32'd0);
        check("сеть: первое слово", io_q, 32'hffff5500);
        cpu_io(0, 16'h01f0, 4'b0011, 32'd0);
        check("сеть: диск продолжает со своего места", io_q, 32'hffff1101);
        // следующее обращение — четыре байта: одно слово ещё в этой части, второе — уже в следующей, её кладёт ESP
        refill = 2;
        cpu_io(0, 16'h0310, 4'b0011, 32'd0);
        check("сеть: второе слово", io_q, 32'hffff5501);
        cpu_io(0, 16'h0310, 4'b1111, 32'd0);
        check("сеть: слово на стыке частей", io_q, 32'h77005502);
        check("сеть: на стыке ждали ESP один раз", waits, 1);
        check("сеть: запрос — чтение порта данных", {wait_seen[31:30], wait_seen[25:18]}, {2'b10, 8'hc4});
        esp_pop; check("сеть: событие конца части", {ev[31:22], ev[7:0]}, {2'd2, 8'hc4, 8'h00});
        cpu_io(0, 16'h0310, 4'b0001, 32'd0);
        check("сеть: последнее слово, взят один байт", io_q, 32'hffffff01);
        esp_pop; check("сеть: событие конца обмена", {ev[31:22], ev[7:0]}, {2'd2, 8'hc4, 8'h00});
        cpu_io(0, 16'h0310, 4'b0011, 32'd0);
        check("сеть: данных больше нет", io_q, 32'hffffffff);
        check("сеть: спросили ESP и пошли дальше", waits, 2);
        // запись: три слова, последнее — одним байтом
        net_ctl(11'd3);
        cpu_io(1, 16'h0310, 4'b1111, 32'h2222_1111);
        cpu_io(1, 16'h0310, 4'b0001, 32'h0000_0033);
        esp_pop; check("сеть: событие конца записи", {ev[31:22], ev[7:0]}, {2'd2, 8'hc4, 8'h01});
        mem_ra = 0; @(posedge rclk); @(posedge rclk); #1; check("сеть: слово 0 у ESP", net_rd, 16'h1111);
        mem_ra = 1; @(posedge rclk); @(posedge rclk); #1; check("сеть: слово 1 у ESP", net_rd, 16'h2222);
        mem_ra = 2; @(posedge rclk); @(posedge rclk); #1; check("сеть: слово 2 у ESP", net_rd, 16'h0033);
        check("сеть: лишних ожиданий нет", waits, 2);
        cpu_io(0, 16'h01f0, 4'b1111, 32'd0);
        check("сеть: диск дочитан", io_q, 32'h11031102);
        esp_pop; check("сеть: событие диска — со своим портом", {ev[31:20], ev[7:0]}, {2'd2, 10'h1f0, 8'h00});
        check("сеть: кольцо пусто", ring_rp == ring_wp, 1);

        if (errors == 0) $display("PASS tb_iodisp: %0d проверок", checks);
        else $display("FAIL tb_iodisp: ошибок %0d из %0d", errors, checks);
        $finish;
    end
endmodule
