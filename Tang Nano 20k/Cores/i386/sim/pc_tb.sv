// SPDX-License-Identifier: Apache-2.0
// Стенд модели ПК VDAC4 (22.12.2026): машина pc_core целиком (процессор z386, память, VGA, диспетчер портов)
// и модель встроенной SDRAM. Такты и сторону ESP ведёт pc_model.cpp — прямо по связям pc_core, без LINK:
// так проверяется сама машина; обмен QSPI проверен в других ядрах и здесь тот же.
module pc_tb(
    input  wire        clk2, clk, hclk, reset_n, lock,
    input  wire        esp_run, esp_reset, kbc_a20, video_enabled,
    input  wire [15:0] esp_irq, esp_irq_drop,
    output wire        ram_ready,
    input  wire        tab_we,
    input  wire [9:0]  tab_wa,
    input  wire [17:0] tab_wd,
    input  wire        link_rclk,
    input  wire [8:0]  ring_ra,
    output wire [31:0] ring_rd,
    output wire [8:0]  ring_wp,
    input  wire [8:0]  ring_rp,
    output wire [31:0] wait_word,
    input  wire        resp_stb,
    input  wire [7:0]  resp_data,
    output wire [23:0] now,
    input  wire        buf_ctl_we,
    input  wire [31:0] buf_ctl_d,
    input  wire        buf_st_we,
    input  wire [7:0]  buf_st_d,
    input  wire        buf_mem_we,
    input  wire [9:0]  buf_mem_wa,
    input  wire [15:0] buf_mem_wd,
    input  wire [9:0]  buf_ra,
    output wire [15:0] buf_rd,
    output wire [31:0] buf_state,
    input  wire        net_ctl_we,
    input  wire        net_mem_we,
    output wire [15:0] net_rd,
    input  wire        dma_req, dma_wr,
    input  wire [22:0] dma_addr,
    input  wire [31:0] dma_data,
    output wire        dma_grant, dma_done,
    output wire [31:0] mem_word,
    output wire [23:0] rgb,
    output wire        de, hs, vs,
    // Только для модели: обращения процессора к портам и где он сейчас исполняет код. По ним модель печатает
    // отладочный текст BIOS (порты 402h/403h Bochs) и видит, где программа стоит.
    output wire        dbg_io, dbg_io_wr,
    output wire [15:0] dbg_port,
    output wire [3:0]  dbg_be,
    output wire [31:0] dbg_wdata,
    output wire [15:0] dbg_cs,
    // обращения машины к SDRAM (для счёта в модели): импульсы чтения, записи, регенерации, адрес и число слов
    output wire        dbg_mrd, dbg_mwr, dbg_mref,
    output wire [22:0] dbg_maddr,
    output wire [3:0]  dbg_mwords,
    output wire [31:0] dbg_eip,
    output wire        dbg_fault,       // процессор начал обработку отказа (исключения)
    output wire [31:0] dbg_gdt_base,    // регистр таблицы описателей GDTR и селектор, который процессор грузит
    output wire [15:0] dbg_gdt_limit, dbg_selector,
    // Для счёта «на что уходит время» (PC_MODEL_PROF): процессор ждёт память, состояния кэшей и шины машины
    output wire        dbg_stall_mem, dbg_pf_empty, dbg_dc_write,
    output wire [3:0]  dbg_ic_state, dbg_bus_state,
    output wire [2:0]  dbg_dc_state
);
assign dbg_stall_mem = core.cpu.stall_mem;
// «нет кода»: процессор готов взять следующую команду, а разобранной команды в очереди нет
assign dbg_pf_empty  = (core.cpu.i_rni || core.cpu.i_rni_delay || ~core.cpu.uc_active) && ~core.cpu.halted &&
                       !core.cpu.stall && core.cpu.decq_empty;
assign dbg_dc_write  = core.cpu.dcache_inst.write_r;
assign dbg_ic_state  = core.cpu.icache_inst.state;
assign dbg_dc_state  = core.cpu.dcache_inst.state;
assign dbg_bus_state = core.state;
assign dbg_gdt_base  = core.cpu.seg_cache[10].base;
assign dbg_gdt_limit = core.cpu.seg_cache[10].limit[15:0];
assign dbg_selector  = core.cpu.slctr_fwd[15:0];
assign dbg_fault = core.cpu.uc_addr == 12'h890;
assign dbg_io    = core.valid && core.ready && core.io && !core.inta;
assign dbg_io_wr = core.write;
assign dbg_port  = core.bus_addr[15:0];
assign dbg_be    = core.be;
assign dbg_wdata = core.dout;
assign dbg_cs    = core.cpu.dbg_CS;
assign dbg_mrd = core.rd, dbg_mwr = core.wr, dbg_mref = core.refresh, dbg_maddr = core.mem_addr, dbg_mwords = core.mem_read_words;
assign dbg_eip   = core.cpu.dbg_EIP;
wire sclk, scke, scs_n, scas_n, sras_n, swe_n;
// Блока растяжки (fpga/pc_scaler.sv) в этой модели нет: здесь проверяется сама машина. Вместо него — простейший
// заказчик строк: машина дорисовала строку и ждёт (v_wait) — сразу просим следующую. Строки идут подряд, быстрее,
// чем их просит кадр HDMI, так что подкачке из SDRAM здесь труднее, чем в ядре. Кадр модели — строки режима как
// есть: 640 точек и 400, 350 или 480 строк.
wire v_wait;
reg  v_go = 1'b0, v_sent = 1'b0;
always @(posedge hclk) begin
    if (v_wait && !v_sent) begin v_go <= ~v_go; v_sent <= 1'b1; end
    else if (!v_wait) v_sent <= 1'b0;
end
wire [10:0] saddr; wire [1:0] sba; wire [3:0] sdqm; wire [31:0] sdq;
pc_core core(.clk(clk), .clk2(clk2), .reset_n(reset_n), .pixel_clk(hclk), .pixel_locked(lock),
    .O_sdram_clk(sclk), .O_sdram_cke(scke), .O_sdram_cs_n(scs_n), .O_sdram_cas_n(scas_n),
    .O_sdram_ras_n(sras_n), .O_sdram_wen_n(swe_n), .IO_sdram_dq(sdq),
    .O_sdram_addr(saddr), .O_sdram_ba(sba), .O_sdram_dqm(sdqm),
    .video_rgb(rgb), .video_de(de), .video_hs(hs), .video_vs(vs),
    .video_go(v_go), .video_wait(v_wait), .video_ready(), .video_y(), .video_ny(), .video_lines(),
    .esp_run(esp_run), .esp_reset(esp_reset), .kbc_a20(kbc_a20), .video_enabled(video_enabled), .esp_irq(esp_irq),
    .esp_irq_drop(esp_irq_drop), .ram_ready(ram_ready),
    .tab_we(tab_we), .tab_wa(tab_wa), .tab_wd(tab_wd), .link_rclk(link_rclk),
    .ring_ra(ring_ra), .ring_rd(ring_rd), .ring_wp(ring_wp), .ring_rp(ring_rp),
    .wait_word(wait_word), .resp_stb(resp_stb), .resp_data(resp_data), .now(now),
    .buf_ctl_we(buf_ctl_we), .buf_ctl_d(buf_ctl_d), .buf_st_we(buf_st_we), .buf_st_d(buf_st_d),
    .buf_mem_we(buf_mem_we), .buf_mem_wa(buf_mem_wa), .buf_mem_wd(buf_mem_wd), .buf_ra(buf_ra), .buf_rd(buf_rd),
    .buf_state(buf_state), .net_ctl_we(net_ctl_we), .net_mem_we(net_mem_we), .net_rd(net_rd),
    .dma_req(dma_req), .dma_wr(dma_wr), .dma_addr(dma_addr), .dma_data(dma_data),
    .dma_grant(dma_grant), .dma_done(dma_done), .mem_word(mem_word));
sdram_sim chip(.clk2(clk2), .dq(sdq), .addr(saddr), .dqm(sdqm), .ba(sba),
    .cs_n(scs_n), .ras_n(sras_n), .cas_n(scas_n), .we_n(swe_n));

`ifdef PC_CHECK_FETCH
// Каждый физический запрос кэша кода принадлежит одной выборке.
// Если в PG_IDLE выигрывают данные, автомат не ждёт ответа I-cache.
// Нельзя пускать запрос в кэш отдельно от перехода автомата в ожидание:
// после отмены на переходе поздний ответ иначе уйдёт новой выборке.
reg code_pending;
reg [31:4] code_line;
reg [24:4] code_phys;
always @(posedge clk) begin
    if (!core.cpu.reset_n) code_pending <= 1'b0;
    else begin
        if (core.cpu.icache_inst.accept) begin
            if (code_pending || (core.cpu.paging_inst.idle_mem_precheck &&
                                 core.cpu.paging_inst.fast_pf_candidate))
                $fatal(1, "I-cache arbitration failed at %h:%h, fetch %h",
                       core.cpu.CS, core.cpu.EIP, core.cpu.pf_linear_addr);
            code_pending <= 1'b1;
            code_line <= core.cpu.pf_linear_addr[31:4];
            code_phys <= core.cpu.icache_a20_addr[24:4];
        end
        if (core.cpu.icache_req_complete) begin
            if (!code_pending || code_line != core.cpu.pf_linear_addr[31:4] ||
                code_phys != core.cpu.icache_inst.addr_r[24:4])
                $fatal(1, "Orphan I-cache response at %h:%h, pending %h, fetch %h",
                       core.cpu.CS, core.cpu.EIP, code_line, core.cpu.pf_linear_addr);
            code_pending <= 1'b0;
        end
        if (core.cpu.prefetch_inst.fill_commit &&
            (!core.cpu.icache_req_complete ||
             core.cpu.prefetch_inst.pf_fetch_addr[31:4] != core.cpu.pf_linear_addr[31:4] ||
             code_phys[11:4] != core.cpu.pf_linear_addr[11:4]))
            $fatal(1, "Wrong prefetch line at %h:%h", core.cpu.CS, core.cpu.EIP);
    end
end
`endif

endmodule
