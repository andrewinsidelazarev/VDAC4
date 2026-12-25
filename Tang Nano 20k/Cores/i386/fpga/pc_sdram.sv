// SPDX-License-Identifier: Apache-2.0
//
// Контроллер SDRAM ПК для VDAC4 (22.12.2026): память на удвоенной частоте процессора.
//
// ЗАЧЕМ СВОЙ. У автора Nano386 память работает на учетверённой частоте (132 МГц) с подбором фазы при
// каждом включении. На плате VDAC4 такие частоты ненадёжны, а у наших ядер отработана схема «память вдвое
// быстрее машины от одной ФАПЧ» (C64: 66 и 33 МГц). Здесь та же схема, но слова 32 бита и чтение пачкой.
//
// ТАКТЫ. clk — процессор (30,94 МГц; до ядра 0.11 — 33), clk2 — вдвое быстрее, от той же ФАПЧ: каждый фронт clk совпадает
// с фронтом clk2. Синхронизаторов между ними нет — переходы считает анализ времени (такты родственные).
// Такт самой микросхемы — clk2, перевёрнутый через ODDR (как в sdram8 ядра C64): микросхема берёт
// команду в середине такта clk2.
//
// ЗАПРОС (как у контроллера автора, чтобы верхний уровень почти не менять): импульс rd, wr или refresh
// длиной в такт clk; адрес и данные стоят вместе с импульсом. Чтение — 1, 4 или 8 слов подряд (addr —
// байтовый, кратен 4; пачка не выходит за строку микросхемы — 1 КБ). На каждое слово — импульс
// data_ready, в его такте слово стоит на dout32. Запись — одно слово; wide_mask: 1 — байт пишется.
// Новую команду верхний уровень даёт не раньше, чем через 3 такта clk после записи или регенерации
// и не раньше последнего слова чтения, — так устроен его автомат, отдельного «занят» для этого нет.
// busy = 1 только пока идёт включение микросхемы.
//
// ХОД ЧТЕНИЯ n слов. Номера — фронты clk2; фронт 0 — фронт clk, на котором появился импульс rd.
//   1       ACTIVE (строка)               — импульс виден уже через такт clk2
//   3…2+n   READ, по команде на слово     — tRCD 18 нс: два такта после ACTIVE; пакет длиной 1, CL = 2
//   3+n     PRECHARGE                     — tRP 18 нс: следующая команда не раньше фронта 5+n
//   слово k микросхема держит на шине примерно от фронта 4,9+k до 5,7+k (tAC 6 нс, tOH 2,5 нс);
//   берём его по спаду — это фронт 5,5+k, середина окна. Приёмник — регистр IDDR прямо в ячейке вывода:
//   пути от вывода до триггера нет, и момент приёма не зависит от разводки (расчёт tools/sdram_pins.py
//   показал: с триггерами в логике слово при медленных условиях опаздывало на 1,6 нс). IDDR отдаёт слово
//   с фронта 6+k, на фронте 7+k оно в буфере пачки.
//   Процессору: data_ready слова k — на фронте clk номер 3+k, берёт он слово на фронте 4+k (фронт clk2 8+2k).
// ЗАПИСЬ: 1 ACTIVE, 3 WRITE, 5 PRECHARGE (tWR — два такта), свободно с фронта 7. Выходы данных включаются
// на такт раньше команды — с фронта 2: сигнал включения идёт до выводов через логику несколько наносекунд.
// Адрес и банк на каждом такте задаются заново (не «держатся»): такой триггер Gowin кладёт в ячейку вывода.
// РЕГЕНЕРАЦИЯ: 1 AUTO REFRESH, свободно с фронта 5 (tRC 60 нс). Строки после каждой команды закрыты,
// поэтому отдельного PRECHARGE перед регенерацией не нужно.
//
// Адрес: [22:21] банк, [20:10] строка, [9:2] столбец — память GW2AR-18: 4 банка × 2048 строк × 256 слов.
`default_nettype none
module pc_sdram #(
    parameter integer INIT_WAIT = 13200     // пауза после включения, не меньше 200 мкс (на 61,875 МГц — 213 мкс)
) (
    input  wire        clk,                 // такт процессора
    input  wire        clk2,                // удвоенный такт
    input  wire        resetn,

    input  wire        rd, wr, refresh,     // импульсы в такт clk
    input  wire [3:0]  read_words,          // 1, 4 или 8
    input  wire [22:0] addr,
    input  wire [31:0] wide_data,
    input  wire [3:0]  wide_mask,           // 1 — байт пишется
    output wire [31:0] dout32,
    output reg         data_ready = 1'b0,
    output wire        busy,

    inout  wire [31:0] SDRAM_DQ,
    output reg  [10:0] SDRAM_A = 11'd0,
    output reg  [1:0]  SDRAM_BA = 2'd0,
    output wire        SDRAM_nCS,
    output wire        SDRAM_nRAS,
    output wire        SDRAM_nCAS,
    output wire        SDRAM_nWE,
    output wire        SDRAM_CLK,
    output wire        SDRAM_CKE,
    output reg  [3:0]  SDRAM_DQM = 4'b1111
);
    // команды: {nCS, nRAS, nCAS, nWE}
    localparam [3:0] C_NOP = 4'b0111, C_ACT = 4'b0011, C_READ = 4'b0101, C_WRITE = 4'b0100,
                     C_PRE = 4'b0010, C_REF = 4'b0001, C_MRS = 4'b0000, C_INH = 4'b1111;
    // режим: пакет 1, CL 2, запись одиночная
    localparam [10:0] MODE = 11'b0_1_00_010_0_000;
    localparam [1:0] K_RD = 2'd0, K_WR = 2'd1, K_REF = 2'd2;

    // ---------------------------------------------------------------- микросхема, такт clk2
    reg  [3:0]  cmd = C_INH;
    assign {SDRAM_nCS, SDRAM_nRAS, SDRAM_nCAS, SDRAM_nWE} = cmd;
    assign SDRAM_CKE = 1'b1;
`ifdef PC_SIM
    assign SDRAM_CLK = ~clk2;
`else
    ODDR #(.TXCLK_POL(1'b0), .INIT(1'b0)) clk_ddr (.Q0(SDRAM_CLK), .Q1(), .D0(1'b0), .D1(1'b1), .TX(1'b0), .CLK(clk2));
`endif
    reg  [31:0] dq_out = 32'd0;
    reg         dq_oen = 1'b1;              // 0 — выходы данных включены
    assign SDRAM_DQ = dq_oen ? 32'hzzzz_zzzz : dq_out;

    reg  [4:0]  step = 5'd0;                // 0 — свободен; иначе номер ближайшего фронта clk2 от начала команды
    reg  [1:0]  kind = K_RD;
    reg  [3:0]  n = 4'd1;                   // слов в этом чтении
    reg  [7:0]  col = 8'd0;
    reg  [1:0]  bank = 2'd0;
    reg  [31:0] wdat = 32'd0;
    reg  [3:0]  wmsk = 4'd0;
    reg  [14:0] init_cnt = 15'd0;
    reg         init_run = 1'b0;            // пауза после включения прошла, идут команды настройки
    reg         init_ok = 1'b0;

    // слова с шины: приём по спаду clk2 в ячейке вывода, со следующего фронта — в такте clk2
    wire [31:0] dq_fall;
`ifdef PC_SIM
    reg  [31:0] dq_n = 32'd0, dq_p = 32'd0;
    always @(negedge clk2) dq_n <= SDRAM_DQ;
    always @(posedge clk2) dq_p <= dq_n;
    assign dq_fall = dq_p;
`else
    genvar gi;
    generate for (gi = 0; gi < 32; gi = gi + 1) begin : dq_in
        IDDR iddr (.D(SDRAM_DQ[gi]), .CLK(clk2), .Q0(), .Q1(dq_fall[gi]));
    end endgenerate
`endif
    reg  [3:0]  tok0 = 4'd0, tok1 = 4'd0, tok2 = 4'd0, tok3 = 4'd0;   // {есть слово, его номер}: путь от READ до буфера
    reg  [31:0] cap [0:7];                                   // принятые слова пачки
    always @(posedge clk2) begin
        tok1 <= tok0;
        tok2 <= tok1;
        tok3 <= tok2;
        if (tok3[3]) cap[tok3[2:0]] <= dq_fall;
    end

    always @(posedge clk2) begin
        cmd       <= C_NOP;
        dq_oen    <= 1'b1;
        tok0      <= 4'd0;
        SDRAM_DQM <= 4'b0000;
        SDRAM_A   <= {3'b000, col};        // столбец; строка и «закрыть все» ставятся ниже
        SDRAM_BA  <= bank;

        if (!resetn) begin
            init_cnt <= 15'd0; init_run <= 1'b0; init_ok <= 1'b0; step <= 5'd0; cmd <= C_INH;
        end else if (!init_ok) begin
            // включение: пауза, закрыть все строки, две регенерации, записать режим
            init_cnt <= init_cnt + 15'd1;
            if (!init_run) begin
                cmd <= C_INH;
                if (init_cnt == INIT_WAIT) begin init_run <= 1'b1; init_cnt <= 15'd0; end
            end else begin
                if (init_cnt == 15'd0)  begin cmd <= C_PRE; SDRAM_A <= 11'b100_0000_0000; end
                if (init_cnt == 15'd4)  cmd <= C_REF;
                if (init_cnt == 15'd12) cmd <= C_REF;
                if (init_cnt == 15'd20) begin cmd <= C_MRS; SDRAM_A <= MODE; SDRAM_BA <= 2'd0; end
                if (init_cnt == 15'd24) init_ok <= 1'b1;
            end
        end else if (step == 5'd0) begin
            // Свободен. Импульс запроса длится два такта clk2; ловим его на первом (середина такта clk),
            // на втором автомат уже занят. Адрес и данные берём сразу: верхний уровень вправе их сменить.
            if (rd || wr || refresh) begin
                kind <= refresh ? K_REF : wr ? K_WR : K_RD;
                n    <= read_words;
                col  <= addr[9:2];
                bank <= addr[22:21];
                wdat <= wide_data;
                wmsk <= wide_mask;
                step <= 5'd2;
                if (refresh) cmd <= C_REF;
                else begin
                    cmd      <= C_ACT;
                    SDRAM_BA <= addr[22:21];
                    SDRAM_A  <= addr[20:10];
                end
            end
        end else begin
            step <= step + 5'd1;
            case (kind)
                K_RD: begin
                    if (step >= 5'd3 && step < 5'd3 + {1'b0, n}) begin
                        cmd     <= C_READ;
                        col     <= col + 8'd1;
                        tok0    <= {1'b1, step[2:0] - 3'd3};
                    end
                    if (step == 5'd3 + {1'b0, n}) begin cmd <= C_PRE; SDRAM_A <= 11'b100_0000_0000; end
                    if (step == 5'd4 + {1'b0, n}) step <= 5'd0;
                end
                K_WR: begin
                    if (step == 5'd2) begin dq_out <= wdat; dq_oen <= 1'b0; end      // выходы — на такт раньше
                    if (step == 5'd3) begin
                        cmd       <= C_WRITE;
                        dq_oen    <= 1'b0;
                        SDRAM_DQM <= ~wmsk;
                    end
                    if (step == 5'd5) begin cmd <= C_PRE; SDRAM_A <= 11'b100_0000_0000; end
                    if (step == 5'd6) step <= 5'd0;
                end
                default: begin
                    if (step == 5'd4) step <= 5'd0;        // регенерация: tRC
                end
            endcase
        end
    end

    // ---------------------------------------------------------------- такт clk: выдача слов процессору
    // Импульс rd здесь виден на фронте clk номер 1 (фронт clk2 номер 2). Слово k принято на фронте clk2
    // номер 6+k; data_ready слова k ставим на фронте clk номер 3+k — оно уже лежит в cap.
    reg         init_ok_s = 1'b0;
    reg  [3:0]  give_left = 4'd0;           // слов осталось отдать
    reg  [2:0]  give_idx = 3'd0;            // какое слово отдаём следующим
    reg  [2:0]  out_idx = 3'd0;             // какое слово сейчас на dout32
    reg         give_wait = 1'b0;           // такт clk до первого слова
    assign busy   = !init_ok_s;
    assign dout32 = cap[out_idx];
    always @(posedge clk) begin
        init_ok_s  <= init_ok;
        data_ready <= 1'b0;
        if (give_wait) give_wait <= 1'b0;
        else if (give_left != 4'd0) begin
            data_ready <= 1'b1;
            out_idx    <= give_idx;
            give_idx   <= give_idx + 3'd1;
            give_left  <= give_left - 4'd1;
        end
        if (!resetn) begin
            give_left <= 4'd0; give_wait <= 1'b0;
        end else if (rd) begin
            give_left <= read_words;
            give_idx  <= 3'd0;
            give_wait <= 1'b1;
        end
    end
endmodule
`default_nettype wire
