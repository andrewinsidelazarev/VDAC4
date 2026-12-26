"""Оптимизации i386 после генерации основных модулей. Набор для сравнительных прогонов задаёт вызывающий код."""


def optimize(gen, features='divp'):
    def edit(name, *changes):
        path = gen / (name + '.sv')
        text = path.read_text(encoding='utf-8')
        for old, new in changes:
            if text.count(old) != 1:
                raise ValueError(f'{path.name}: ожидалось одно вхождение {old!r}')
            text = text.replace(old, new)
        path.write_text(text, encoding='utf-8', newline='\n')

    if 'd' in features:
        # Внешний регистр шины держит адрес, данные и маску до ready.
        # Освобождаем кэш при передаче в этот регистр. Приём на шине
        # не должен повторно подтвердить уже следующую операцию.
        # На плотной раскладке 0.13.4 самый длинный путь начинался на
        # op_size_src. Ограничиваем число нагрузок его копий при синтезе.
        edit('z386',
            ('reg [1:0] op_size_src /* synthesis syn_preserve=1 */',
             'reg [1:0] op_size_src /* synthesis syn_preserve=1 */ /* synthesis syn_maxfan=8 */'),
            ('assign dcache_mem_ready = ext_dcache_accept;', '''// VDAC4: единственный слот ext_* — очередь записи для обычного ОЗУ.
wire ram_post = !ext_valid_r && ext_dcache_req && dcache_mem_write &&
                !dcache_mem_addr[24] && !dcache_mem_addr[23] &&
                (dcache_mem_addr[22:16] < 7'h0a ||
                 (dcache_mem_addr[22:16] >= 7'h10 && dcache_mem_addr[22:16] < 7'h78));
reg ram_posted;
always @(posedge clk)
    if (!reset_n) ram_posted <= 1'b0;
    else if (!ext_valid_r) ram_posted <= ram_post;
assign dcache_mem_ready = ram_post || (ext_dcache_accept && !ram_posted);'''),
            ('if (ext_dcache_accept && !dcache_mem_write)\n            dcache_rd_pending <= dcache_mem_burstcount;',
             'if (ext_dcache_accept && !ext_write_r)\n            dcache_rd_pending <= ext_burstcount_r;'))

    if 'i' in features:
        # При приёме нового чтения во второй такт snoop запись в RAM меток
        # происходит только при sn_hit. В этом случае повторяем чтение.
        edit('l1_icache',
            ('state==IDLE && !snoop && !sn_chk &&', 'state==IDLE && !snoop &&'),
            ('state<=lookup?LOOK:MISS;', 'state<=lookup ? (sn_hit ? LOOK_WAIT : LOOK) : MISS; // VDAC4: порт меток занят лишь при совпадении'),
            ('wire hit_return=state==LOOK && cacheable && !snoop && hit;', 'wire hit_return=state==LOOK && cacheable && !collision && hit;'),
            ('else if(snoop) state<=LOOK_WAIT;\n                  else if(hit) state<=IDLE;',
             'else if(hit && !collision) state<=IDLE;\n                  else if(snoop) state<=LOOK_WAIT;'))

    if 'v' in features:
        # Выбираем младший из оставшихся байтов. В такте wr команда уже
        # выставлена в SDRAM, можно удалить этот бит. Интервалы записей прежние.
        edit('pc_core',
            (' reg [2:0] lane;reg [1:0] raster_plane;', ''' reg [2:0] lane;reg [1:0] raster_plane;
 function automatic [2:0] first_lane(input [3:0] m);
    first_lane = m[0] ? 3'd0 : m[1] ? 3'd1 : m[2] ? 3'd2 : 3'd3;
 endfunction'''),
            ('if(write) state<=VGA_W_ISSUE;', 'if(write) begin lane<=first_lane(be); state<=VGA_W_ISSUE; end'),
            ('''        if(lane==4)state<=IDLE;
        else if(!mask[lane[1:0]] || vga_seq_map==0)lane<=lane+1'b1;''',
             '''        if(mask==0 || vga_seq_map==0)state<=IDLE;'''),
            ('VGA_W_WAIT: if(!wr && !busy)begin lane<=lane+1\'b1;state<=VGA_W_ISSUE;end', '''VGA_W_WAIT: begin
        if(wr) mask<=mask & (mask-4'd1);
        else if(!busy) begin
          lane<=first_lane(mask);
          state<=mask==0 ? IDLE : VGA_W_ISSUE;
        end
      end'''))

    if 'p' in features:
        # Передать цель сразу при свободном канале. Принятый запрос
        # не отзываем с шины. Не начатую выборку отменяет paging_unit.
        edit('prefetch',
            ('''            pf_drop_inflight <= pf_inflight;
            pf_redirect_queued <= 1'b0;''', '''            pf_drop_inflight <= pf_inflight;
            pf_redirect_queued <= pf_inflight;
            if (!pf_inflight && !pf_suspend) begin
                pf_req_toggle <= ~pf_req_toggle;
                pf_linear_addr <= {pf_flush_addr[31:4], 4'b0000};
            end'''),
            ('''        // A flush captures the target first; issue only on a later cycle.
        // Eliminates the second address-source mux and the unaligned seed
        // path (hardware reset vector and all captured targets are aligned).''',
             '        // VDAC4: последовательная выборка. В такте q_flush приоритет у цели перехода.'))
        edit('paging_unit',
            # Арбитраж одинаков для порта I-cache и перехода PG_IDLE → PG_PF_BIU_WAIT.
            # mem_req_upcoming предсказывает конфликт, но текущая операция может
            # занять такт и без предупреждения. Запрос, принятый только кэшем,
            # переживал отмену выборки и мог дать старую строку по новому адресу.
            ('wire fast_pf_candidate = idle_pf_req && cache_lookup_granted &&',
             '''// VDAC4: у запроса данных приоритет и на порту кэша, и в автомате.
wire fast_pf_candidate = idle_pf_req && !idle_mem_precheck && cache_lookup_granted &&'''),
            ('wire idle_pf_req = s_idle && pf_pending &&', 'wire idle_pf_req = s_idle && pf_pending && !pf_redirect_queued &&'),
            ('                if (idle_pf_req && !idle_mem_precheck) begin', '''                // VDAC4: выборка ещё не передана I-cache. Завершаем
                // устаревший запрос без похода в память.
                if (pf_pending && pf_redirect_queued)
                    pf_ack_toggle_r <= ~pf_ack_toggle_r;
                if (idle_pf_req && !idle_mem_precheck) begin'''))
