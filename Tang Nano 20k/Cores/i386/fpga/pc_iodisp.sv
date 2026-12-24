// SPDX-License-Identifier: Apache-2.0
//
// Диспетчер портов ввода-вывода ПК для VDAC4 (22.12.2026).
//
// ЗАЧЕМ. Устройства ПК (клавиатура, часы, диск, звуковая карта…) живут не в ПЛИС, а в программе на ESP —
// как YM2612 в ядре Mega Drive. В ПЛИС остаётся один общий блок: он смотрит, к какому порту обратился
// процессор, и по таблице решает, что делать. Поведение любого порта меняет ESP, прошивку ПЛИС при этом
// трогать не надо.
//
// ТАБЛИЦА. Портов 1024 (0…3FFh — столько адресных линий разбирали платы ISA). На порт — слово 18 бит:
//   [7:0]   ответ на чтение «из таблицы» (его обновляет ESP)
//   [10:8]  режим чтения:  0 — устройства нет (FFh)       1 — ответ из таблицы
//                          2 — из таблицы + событие в кольцо («порт прочитан»)
//                          3 — ждать ESP                  4 — местное устройство в ПЛИС
//                          5 — буфер блока (слово)        6 — статус диска (живой регистр в ПЛИС)
//   [13:11] режим записи:  0 — запись теряется            1 — событие в кольцо, процессор не ждёт
//                          2 — ждать ESP                  3 — местное устройство
//                          4 — местное + событие в кольцо 5 — буфер блока (слово)
//                          6 — команда диска: статус сразу «занят», событие в кольцо
//                          7 — событие в кольцо, а байт сразу становится ответом на чтение этого порта
//                              (регистр «что записал, то и прочтёшь»: программа может проверить его тут же)
//   [16:14] номер местного устройства (его разбирает верхний уровень)
//   [17]    запас
// Порты 500h…5FFh — служебные порты VGA автора Nano386: всегда местное устройство 7. Остальные порты
// выше 3FFh пусты.
//
// КАК ИДЁТ ЗАПРОС. Процессор обращается словом 32 бита с признаками байтов (be): `out 3C9h, al` приходит
// как порт 3C8h, be = 0010. Диспетчер разбирает байты по одному, младший первым — каждый байт это свой
// порт со своим режимом. Порт данных диска — исключение: там слово 16 бит уходит за один шаг, а обращение
// сразу четырьмя байтами (команды insd/outsd) — это два слова из буфера, а не порты 1F2h и 1F3h.
//
// БУФЕРОВ БЛОКА ДВА (23.12.2026): у диска (порт 1F0h) и у сетевой карты (порт данных 310h). Общий не годится:
// прерывание сетевой карты может прийти посреди сектора, и её обмен сбил бы указатель диска. Какой нужен, видно по
// биту 9 номера порта — он выходит наружу как buf_sel. Есть и отличие в поведении: блок сетевой карты бывает
// длиннее буфера, тогда ESP подаёт его частями. Пока следующей части нет (buf_wait), процессор ждёт ответа ESP,
// а после ответа обращение повторяется — слово берётся уже из новой части.
//
// КОЛЬЦО СОБЫТИЙ (512 слов, читает ESP). Слово:
//   [31:30] вид: 0 — запись в порт, 1 — порт прочитан, 2 — блок буфера закончен ([0]: 1 — писал процессор,
//           0 — читал; чей буфер — видно по порту)
//   [29:20] порт   [19:8] время (единица 8 мкс, 12 бит — 32,8 мс по кругу)   [7:0] байт
// Кольцо не теряет событий: если оно полно, процессор ПК ждёт. Порядок событий — порядок обращений.
//
// ОЖИДАНИЕ. В режиме «ждать ESP» процессор ПК стоит. ESP видит слово запроса (wait_word), сначала
// дочитывает кольцо (тогда все прежние записи уже учтены), потом отвечает (resp_stb): для чтения —
// байтом, для записи — любым словом.
//
// ДОМЕНЫ. Весь блок — в такте процессора clk. Слова от ESP приходят уже перенесёнными в него
// (next_qspi). Кольцо ESP читает своим тактом ring_rclk — через второй порт блочной памяти.
`default_nettype none
module pc_iodisp #(
    parameter TABLE_HEX = "pc_iotab.hex",   // таблица при включении (её же потом пишет ESP)
    parameter integer TICK_DIV = 264        // 33 МГц / 264 = 125 кГц: единица времени 8 мкс
) (
    input  wire        clk,
    input  wire        rst_n,
    // Процессор ПК работает (0 — в сбросе). Сброс может застать его посреди обращения к порту: ответ на это
    // обращение некому забрать, и раньше он доставался первой команде нового запуска — BIOS шёл не туда.
    // Поэтому сброс процессора бросает начатое обращение. Кольцо событий не трогаем: его читает ESP.
    input  wire        cpu_rst_n,

    // Запрос процессора: req держится, пока запрос не принят. Приём — такт ack (шина отдала ответ).
    input  wire        req,
    input  wire        ack,
    input  wire        req_wr,
    input  wire [15:0] req_port,     // адрес, кратный 4
    input  wire [3:0]  req_be,
    input  wire [31:0] req_wdata,
    output reg         fin = 1'b0,   // запрос обслужен, rdata верны; снимается по ack
    output reg  [31:0] rdata = 32'hffffffff,

    // Местные устройства (в такте loc_stb): как на шине процессора — адрес слова, один байт в be.
    output reg         loc_stb = 1'b0,
    output reg         loc_wr = 1'b0,
    output reg  [2:0]  loc_dev = 3'd0,
    output wire [15:0] loc_port,     // адрес, кратный 4
    output reg  [3:0]  loc_be = 4'd0,
    output wire [31:0] loc_wdata,
    input  wire [31:0] loc_rdata,    // ответ устройства: берётся в такте loc_stb (как на шине автора)

    // Буферы блоков диска и сетевой карты (pc_blkbuf).
    output wire        buf_sel,          // 0 — диск, 1 — сетевая карта
    input  wire        buf_wait,         // в выбранном буфере пусто, но ESP положит следующую часть
    output reg         buf_stb = 1'b0,   // такт: слово прочитано или записано
    output reg         buf_wr = 1'b0,
    output reg  [15:0] buf_wdata = 16'd0,
    input  wire [15:0] buf_rdata,        // слово под указателем
    input  wire        buf_last,         // это обращение закончит блок
    input  wire [7:0]  disk_status,
    output reg         disk_cmd = 1'b0,  // такт: записана команда диска

    // Со стороны ESP (LINK).
    input  wire        tab_we,           // запись слова таблицы
    input  wire [9:0]  tab_wa,
    input  wire [17:0] tab_wd,
    input  wire        ring_rclk,        // чтение кольца тактом LINK
    input  wire [8:0]  ring_ra,
    output reg  [31:0] ring_rd = 32'd0,
    output reg  [8:0]  ring_wp = 9'd0,   // куда ляжет следующее событие
    input  wire [8:0]  ring_rp,          // до какого слова ESP дочитал
    output wire [31:0] wait_word,        // [31] есть запрос, [30] запись, [25:16] порт, [7:0] байт
    input  wire        resp_stb,         // ответ ESP
    input  wire [7:0]  resp_data,
    output reg  [23:0] now = 24'd0       // время, единица 8 мкс
);

    // ---------------------------------------------------------------- время
    reg [8:0] tick_div = 9'd0;
    always @(posedge clk) begin
        if (tick_div == TICK_DIV - 1) begin
            tick_div <= 9'd0;
            now      <= now + 24'd1;
        end else begin
            tick_div <= tick_div + 9'd1;
        end
    end

    // ---------------------------------------------------------------- таблица портов
    reg  [17:0] tab [0:1023];
    initial $readmemh(TABLE_HEX, tab);
    reg  [1:0]  lane = 2'd0;                         // какой байт слова разбираем
    wire [9:0]  port = {req_port[9:2], lane};        // его порт
    reg  [17:0] ent  = 18'd0;                        // слово таблицы этого порта
    wire        echo_we;                              // режим записи 7: байт — в таблицу (ниже, в автомате)
    always @(posedge clk) begin
        if (tab_we) tab[tab_wa] <= tab_wd;
        else if (echo_we) tab[port] <= {ent[17:8], req_wdata[8*lane +: 8]};
        ent <= tab[port];
    end
    wire        high   = |req_port[15:10];            // порт выше 3FFh: таблица не действует
    wire        priv   = req_port[15:8] == 8'h05;     // служебные порты VGA
    reg         quad   = 1'b0;                        // второе слово четырёхбайтного обращения к буферу диска
    wire [2:0]  rmode  = quad ? 3'd5 : high ? (priv ? 3'd4 : 3'd0) : ent[10:8];
    wire [2:0]  wmode  = quad ? 3'd5 : high ? (priv ? 3'd3 : 3'd0) : ent[13:11];
    wire [2:0]  dev    = high ? 3'd7 : ent[16:14];

    // ---------------------------------------------------------------- кольцо событий
    reg  [31:0] ring [0:511];
    reg         push = 1'b0;
    reg  [31:0] push_word = 32'd0;
    wire        ring_full = (ring_wp + 9'd1) == ring_rp;
    always @(posedge clk) begin
        if (push) ring[ring_wp] <= push_word;
    end
    always @(posedge ring_rclk) ring_rd <= ring[ring_ra];

    // ---------------------------------------------------------------- автомат
    localparam [3:0] S_IDLE = 4'd0, S_LOOK = 4'd1, S_ACT = 4'd2, S_LOC = 4'd3, S_WAIT = 4'd4,
                     S_PUSH = 4'd5, S_NEXT = 4'd6, S_FIN = 4'd7, S_BUF = 4'd8, S_ECHO = 4'd9;
    reg  [3:0]  state = S_IDLE;
    reg  [7:0]  byte_r = 8'hff;          // байт, прочитанный на этом шаге
    reg         two = 1'b0;              // шаг занял два байта (слово буфера диска)
    reg  [7:0]  hi_r = 8'hff;            // старший байт такого слова
    reg         pend = 1'b0;             // ждём ESP
    reg         again = 1'b0;            // ждали не байт, а следующую часть блока: после ответа повторить обращение
    assign      buf_sel = req_port[9];
    reg         echo = 1'b0;             // после события байт записать в таблицу
    assign      echo_we = state == S_ECHO && !tab_we;
    reg  [31:0] ev = 32'd0;              // событие, которое надо положить в кольцо
    wire [7:0]  wbyte = req_wdata[8*lane +: 8];
    wire [7:0]  wnext = req_wdata[8*(lane + 2'd1) +: 8];   // следующий байт (для слова при lane 0 и 2)
    wire        word_ok = !lane[0] && req_be[lane + 2'd1]; // вместе с байтом идёт следующий
    wire [1:0]  after = two ? lane + 2'd2 : lane + 2'd1;   // байт, с которого искать дальше
    // следующий выбранный байт после разобранного (4 — больше нет)
    reg  [2:0]  nxt;
    always @* begin
        nxt = 3'd4;
        if (!(two && lane == 2'd2) && !(lane == 2'd3)) begin
            if      (after == 2'd1 && req_be[1]) nxt = 3'd1;
            else if (after <= 2'd2 && req_be[2]) nxt = 3'd2;
            else if (req_be[3])                  nxt = 3'd3;
        end
    end

    assign loc_port  = {req_port[15:2], 2'b00};
    assign loc_wdata = req_wdata;
    assign wait_word = {pend, req_wr, 4'b0, port, 8'b0, wbyte};

    always @(posedge clk) begin
        loc_stb  <= 1'b0;
        buf_stb  <= 1'b0;
        disk_cmd <= 1'b0;
        push     <= 1'b0;
        if (push) ring_wp <= ring_wp + 9'd1;

        if (!rst_n) begin
            state <= S_IDLE; fin <= 1'b0; pend <= 1'b0; ring_wp <= 9'd0;
        end else if (!cpu_rst_n) begin
            state <= S_IDLE; fin <= 1'b0; pend <= 1'b0;
        end else case (state)
            // Ждём запрос. Первый выбранный байт — младший из be.
            S_IDLE: if (req && !fin) begin
                rdata <= 32'hffffffff;
                quad  <= 1'b0;
                lane  <= req_be[0] ? 2'd0 : req_be[1] ? 2'd1 : req_be[2] ? 2'd2 : 2'd3;
                state <= (req_be == 4'd0) ? S_FIN : S_LOOK;
            end
            // Такт на чтение таблицы.
            S_LOOK: begin again <= 1'b0; state <= S_ACT; end
            // Слово таблицы готово: действуем по режиму.
            S_ACT: begin
                two    <= 1'b0;
                echo   <= 1'b0;
                byte_r <= 8'hff;
                if ((req_wr ? wmode : rmode) == 3'd5 && buf_wait && !again) begin
                    again <= 1'b1; pend <= 1'b1; state <= S_WAIT;
                end else if (!req_wr) case (rmode)
                    3'd1: begin byte_r <= ent[7:0]; state <= S_NEXT; end
                    3'd2: begin byte_r <= ent[7:0]; ev <= {2'd1, port, now[11:0], 8'h00}; state <= S_PUSH; end
                    3'd3: begin pend <= 1'b1; state <= S_WAIT; end
                    3'd4: begin loc_stb <= 1'b1; loc_wr <= 1'b0; loc_dev <= dev; loc_be <= 4'b0001 << lane;
                                state <= S_LOC; end
                    3'd5: begin buf_stb <= 1'b1; buf_wr <= 1'b0; byte_r <= buf_rdata[7:0]; hi_r <= buf_rdata[15:8];
                                two <= word_ok; quad <= lane == 2'd0 && req_be == 4'b1111;
                                ev <= {2'd2, req_port[9:2], 2'b00, now[11:0], 8'h00};
                                state <= buf_last ? S_PUSH : S_BUF; end
                    3'd6: begin byte_r <= disk_status; state <= S_NEXT; end
                    default: state <= S_NEXT;
                endcase else case (wmode)
                    3'd1: begin ev <= {2'd0, port, now[11:0], wbyte}; state <= S_PUSH; end
                    3'd2: begin pend <= 1'b1; state <= S_WAIT; end
                    3'd3: begin loc_stb <= 1'b1; loc_wr <= 1'b1; loc_dev <= dev; loc_be <= 4'b0001 << lane;
                                state <= S_NEXT; end
                    3'd4: begin loc_stb <= 1'b1; loc_wr <= 1'b1; loc_dev <= dev; loc_be <= 4'b0001 << lane;
                                ev <= {2'd0, port, now[11:0], wbyte}; state <= S_PUSH; end
                    3'd5: begin buf_stb <= 1'b1; buf_wr <= 1'b1; buf_wdata <= {word_ok ? wnext : 8'h00, wbyte};
                                two <= word_ok; quad <= lane == 2'd0 && req_be == 4'b1111;
                                ev <= {2'd2, req_port[9:2], 2'b00, now[11:0], 8'h01};
                                state <= buf_last ? S_PUSH : S_BUF; end
                    3'd6: begin disk_cmd <= 1'b1; ev <= {2'd0, port, now[11:0], wbyte}; state <= S_PUSH; end
                    3'd7: begin echo <= 1'b1; ev <= {2'd0, port, now[11:0], wbyte}; state <= S_PUSH; end
                    default: state <= S_NEXT;
                endcase
            end
            // Идёт такт строба: местное устройство отвечает в нём же.
            S_LOC:  begin byte_r <= loc_rdata[8*lane +: 8]; state <= S_NEXT; end
            // Буфер диска: такт, чтобы указатель сдвинулся и под ним появилось следующее слово.
            S_BUF:  state <= S_NEXT;
            // Процессор стоит, пока ESP не ответит.
            S_WAIT: if (resp_stb) begin
                pend   <= 1'b0;
                byte_r <= resp_data;
                state  <= again ? S_ACT : S_NEXT;
            end
            // Событие — в кольцо; если оно полно, ждём, пока ESP его дочитает.
            S_PUSH: if (!ring_full) begin
                push      <= 1'b1;
                push_word <= ev;
                state     <= echo ? S_ECHO : S_NEXT;
            end
            // Режим 7: байт — в таблицу. Если в этот такт таблицу пишет ESP, ждём такт.
            S_ECHO: if (!tab_we) state <= S_NEXT;
            // Байт разобран: кладём ответ на его место и берём следующий.
            S_NEXT: begin
                if (!req_wr) begin
                    rdata[8*lane +: 8] <= byte_r;
                    if (two) rdata[8*(lane + 2'd1) +: 8] <= hi_r;
                end
                if (nxt == 3'd4) begin
                    fin   <= 1'b1;
                    state <= S_FIN;
                end else begin
                    lane  <= nxt[1:0];
                    state <= S_LOOK;
                end
            end
            // Ответ выставлен: ждём, пока шина его примет.
            S_FIN: begin
                fin <= 1'b1;
                if (ack) begin fin <= 1'b0; state <= S_IDLE; end
            end
            default: state <= S_IDLE;
        endcase
    end
endmodule

// Буфер диска и живой статус (22.12.2026).
//
// ЗАЧЕМ. Сектор диска процессор читает из порта данных IDE 256 раз подряд — ждать ESP на каждом слове
// нельзя. Поэтому данные лежат здесь, в блочной памяти: ESP кладёт блок целиком, процессор выбирает его
// на полной скорости. Запись сектора — наоборот.
//
// Статус диска тоже здесь, а не в таблице портов: как только блок выбран до конца, статус должен
// смениться сразу (обычно на «занят»), иначе программа успеет прочитать «данные готовы» и полезет за
// следующим сектором, которого ESP ещё не положил. Значение, которое статус примет в конце блока, ESP
// задаёт заранее.
//
// Блок общий для жёсткого диска и CD-ROM: у них одни регистры IDE, различие — в программе ESP.
// Второй такой же блок — у порта данных сетевой карты (статус там не нужен).
// Память — 1024 слова по 16 бит (2 КБ: сектор компакт-диска).
module pc_blkbuf (
    input  wire        clk,
    input  wire        rst_n,
    // Процессор (через диспетчер).
    input  wire        stb,          // слово прочитано (wr = 0) или записано (wr = 1)
    input  wire        wr,
    input  wire [15:0] wdata,
    output wire [15:0] rdata,        // слово под указателем
    output wire        last,         // указатель стоит на последнем слове блока
    input  wire        cmd,          // записана команда: статус := 80h (занят)
    output reg  [7:0]  status = 8'h00,
    // ESP (слова LINK уже в домене clk).
    input  wire        ctl_we,       // [10:0] длина блока в словах (1…1024), [23:16] статус в конце блока,
    input  wire [31:0] ctl_d,        // [24] начать блок: указатель в 0
    input  wire        st_we,        // записать статус
    input  wire [7:0]  st_d,
    input  wire        mem_we,       // слово данных от ESP
    input  wire [9:0]  mem_wa,
    input  wire [15:0] mem_wd,
    input  wire        mem_rclk,     // чтение данных ESP тактом LINK
    input  wire [9:0]  mem_ra,
    output reg  [15:0] mem_rd = 16'd0,
    output wire [31:0] state_word    // [31] блок идёт, [26:16] указатель, [10:0] длина
);
    reg  [15:0] mem [0:1023];
    reg  [10:0] ptr = 11'd0, len = 11'd0;
    reg  [7:0]  end_status = 8'h80;
    reg         active = 1'b0;
    reg  [15:0] a_q = 16'd0;

    wire        cpu_wr = stb && wr && active;
    wire        a_we   = cpu_wr || mem_we;
    wire [9:0]  a_addr = cpu_wr ? ptr[9:0] : mem_we ? mem_wa : ptr[9:0];
    // В такт записи чтения нет: блочная память этой ПЛИС с двумя портами не умеет «прочитать старое
    // и записать новое» разом. Слово под указателем появляется через такт после записи — этого хватает.
    always @(posedge clk) begin
        if (a_we) mem[a_addr] <= cpu_wr ? wdata : mem_wd;
        else a_q <= mem[a_addr];
    end
    always @(posedge mem_rclk) mem_rd <= mem[mem_ra];

    assign rdata      = active ? a_q : 16'hffff;
    assign last       = active && (ptr + 11'd1 == len);
    assign state_word = {active, 4'b0, ptr, 5'b0, len};

    always @(posedge clk) begin
        if (!rst_n) begin
            active <= 1'b0; status <= 8'h00; ptr <= 11'd0;
        end else begin
            if (stb && active) begin
                ptr <= ptr + 11'd1;
                if (last) begin active <= 1'b0; status <= end_status; end
            end
            if (cmd) status <= 8'h80;
            if (ctl_we) begin
                len        <= ctl_d[10:0];
                end_status <= ctl_d[23:16];
                if (ctl_d[24]) begin ptr <= 11'd0; active <= ctl_d[10:0] != 11'd0; end
            end
            if (st_we) status <= st_d;
        end
    end
endmodule
`default_nettype wire
