// Одновременно приходят запрос данных без предварительного предупреждения
// и выборка команды. Во время чтения данных меняется адрес исполнения.
// Ещё один переход проверяет, что уже принятое обращение нельзя отменять.
`timescale 1ns/1ps
module tb_fetch_arb;
    reg clk=0, reset_n=0;
    always #5 clk=~clk;
    reg [31:0] target=0;
    reg flush=0, demand=0, done_d=0, done_i=0, ready_i=1;
    reg [127:0] line=0;
    wire req, ack, queued, fault, empty, valid_i, valid_d;
    wire [31:0] addr, front;
    wire [24:0] physical;
    wire [127:0] data;
    wire accept_i=valid_i && ready_i;
    integer issued=0;
    always @(posedge clk) if (reset_n && accept_i) issued<=issued+1;

    prefetch pf(.clk(clk), .reset_n(reset_n), .pf_linear_addr(addr),
        .q_window(front), .q_pop_bytes(3'd0), .q_empty(empty),
        .q_flush(flush), .pf_flush_addr(target), .pf_req_toggle(req),
        .pf_redirect_queued(queued), .pf_ack_toggle(ack), .pf_rdata(data),
        .pf_fault(fault), .pf_retry(1'b0), .pf_suspend(1'b0), .halt_speculative(1'b0));
    paging_unit pg(.clk(clk), .reset_n(reset_n),
        .cr0(32'd0), .cr3(32'd0), .cr3_write(1'b0),
        .mem_req(demand), .mem_req_precheck(demand), .mem_req_upcoming(1'b0),
        .linear_addr(32'h8010), .live_valid(1'b1), .mem_op_size(2'd2),
        .mem_ea_read(1'b0), .mem_write(1'b0), .mem_wdata(32'd0), .mem_rd_ind(1'b0),
        .is_write_access(1'b0), .mem_check_only(1'b0), .cpl(2'd0),
        .mem_is_io(1'b0), .mem_is_inta(1'b0), .mem_be(4'hf),
        .pf_req_toggle(req), .pf_ack_toggle(ack), .pf_linear_addr(addr),
        .pf_redirect_queued(queued), .pf_rdata(data), .pf_fault(fault),
        .dcache_req_valid(valid_d), .dcache_req_accepted(valid_d),
        .dcache_req_complete(done_d), .dcache_rdata(32'h12345678),
        .icache_req_valid(valid_i), .icache_req_phys_addr(physical),
        .icache_req_accepted(accept_i), .icache_req_complete(done_i), .icache_rdata(line));

    task automatic branch(input [31:0] dest);
        begin
            target=dest; flush=1;
            @(negedge clk); flush=0;
        end
    endtask
    initial begin
        #2000 $fatal(1,"FAIL fetch_arb timeout");
    end
    initial begin
        repeat(2) @(negedge clk);
        reset_n=1;
        branch(32'h1c190);
        demand=1;
        #1;
        if(req===ack || addr!==32'h1c190) $fatal(1,"FAIL missing fetch");
        if(valid_i!==0) $fatal(1,"FAIL untracked I-cache request %h",physical);
        @(negedge clk); demand=0;
        if(valid_d!==1) $fatal(1,"FAIL missing data read");
        branch(32'h1bca6);
        done_d=1;
        @(negedge clk); done_d=0;
        if(issued!==0) $fatal(1,"FAIL old fetch issued");
        ready_i=0;
        while(!valid_i) @(negedge clk);
        repeat(3) begin
            if(!valid_i || physical!==25'h1bca0) $fatal(1,"FAIL stalled fetch");
            @(negedge clk);
        end
        ready_i=1;
        @(negedge clk);
        ready_i=0;
        branch(32'h12343);
        repeat(4) begin
            if(req===ack || addr!==32'h1bca0 || !empty) $fatal(1,"FAIL early retirement");
            @(negedge clk);
        end
        line={16{8'hee}}; done_i=1;
        @(negedge clk); done_i=0;
        if(!empty) $fatal(1,"FAIL stale fill");
        while(!valid_i) @(negedge clk);
        if(physical!==25'h12340) $fatal(1,"FAIL wrong target");
        ready_i=1;
        @(negedge clk); ready_i=0;
        line=128'h0f0e0d0c0b0a09080706050403020100; done_i=1;
        @(negedge clk); done_i=0;
        if(issued!==2 || empty || front!==32'h06050403) $fatal(1,"FAIL decoder window %h",front);
        $display("PASS fetch_arb: demand priority, cancel, stall, late reply, decoder window");
        $finish;
    end
endmodule
