`timescale 1ns/1ps

/*
 * Testbench dla gpioemu.v.
 *
 * Sprawdza mape rejestrow, przenoszenie danych pod wymagane adresy,
 * podstawowe obliczenia oraz bity statusu. Generuje plik VCD do GTKWave:
 */
module gpioemu_tb;
    reg n_reset;
    reg [15:0] saddress;
    reg srd;
    reg swr;
    reg [31:0] sdata_in;
    wire [31:0] sdata_out;
    reg [31:0] gpio_in;
    reg gpio_latch;
    wire [31:0] gpio_out;
    reg clk;
    wire [31:0] gpio_in_s_insp;

    localparam A1_LO   = 16'h00f0;
    localparam A1_HI   = 16'h00f8;
    localparam A2_LO   = 16'h0100;
    localparam A2_HI   = 16'h0108;
    localparam STATUS  = 16'h0110;
    localparam RES_LO  = 16'h0118;
    localparam RES_HI  = 16'h0120;
    localparam CTRL    = 16'h0128;

    localparam CTRL_START = 32'h00000001;
    localparam CTRL_CLEAR = 32'h00000002;

    localparam ST_BUSY     = 32'h00000001;
    localparam ST_DONE     = 32'h00000002;
    localparam ST_ZERO     = 32'h00000004;
    localparam ST_UNDERFLOW = 32'h00000008;
    localparam ST_OVERFLOW = 32'h00000010;
    localparam ST_BAD_CTRL = 32'h00000020;
    localparam ST_NEGATIVE = 32'h00000040;

    gpioemu dut(
        n_reset,
        saddress, srd, swr,
        sdata_in, sdata_out,
        gpio_in, gpio_latch,
        gpio_out,
        clk,
        gpio_in_s_insp
    );

    always #5 clk <= ~clk;

    task bus_write;
        input [15:0] addr;
        input [31:0] val;
        begin
            saddress = addr;
            sdata_in = val;
            #1 swr = 1'b1;
            #1 swr = 1'b0;
            #8;
        end
    endtask

    task bus_read;
        input [15:0] addr;
        output [31:0] val;
        begin
            saddress = addr;
            #1 srd = 1'b1;
            #1 val = sdata_out;
            srd = 1'b0;
            #8;
        end
    endtask

    task check32;
        input [511:0] name;
        input [31:0] got;
        input [31:0] expected;
        begin
            if (got !== expected) begin
                $display("BLAD %0s: got=0x%08x expected=0x%08x", name, got, expected);
                $finish;
            end
            $display("OK %0s: 0x%08x", name, got);
        end
    endtask

    task write_word;
        input [15:0] hi_addr;
        input [15:0] lo_addr;
        input [63:0] word;
        begin
            bus_write(hi_addr, word[63:32]);
            bus_write(lo_addr, word[31:0]);
        end
    endtask

    task wait_not_busy;
        integer i;
        reg [31:0] st;
        begin
            for (i = 0; i < 120; i = i + 1) begin
                #10;
                bus_read(STATUS, st);
                if ((st & ST_BUSY) == 0)
                    i = 120;
            end
        end
    endtask

    task check_status_result;
        input [511:0] name;
        input [31:0] expected_status;
        input [63:0] expected_result;
        reg [31:0] st;
        reg [31:0] res_h;
        reg [31:0] res_l;
        begin
            bus_read(STATUS, st);
            bus_read(RES_HI, res_h);
            bus_read(RES_LO, res_l);
            check32("status wyniku", st, expected_status);
            if ({res_h, res_l} !== expected_result) begin
                $display("BLAD %0s result: got=0x%016x expected=0x%016x",
                         name, {res_h, res_l}, expected_result);
                $finish;
            end
            $display("OK %0s result: 0x%016x", name, {res_h, res_l});
        end
    endtask

    reg [31:0] got;

    initial begin
        $dumpfile("./gpioemu_register_tb.vcd");
        $dumpvars(0, gpioemu_tb);

        clk = 1'b0;
        n_reset = 1'b1;
        saddress = 16'd0;
        srd = 1'b0;
        swr = 1'b0;
        sdata_in = 32'd0;
        gpio_in = 32'd0;
        gpio_latch = 1'b0;

        #2 n_reset = 1'b0;
        #2 n_reset = 1'b1;
        #10;

        $display("\nTEST 1: mapa rejestrow argumentow");
        bus_write(A1_HI, 32'ha1a1a1a1);
        bus_write(A1_LO, 32'h11111111);
        bus_write(A2_HI, 32'ha2a2a2a2);
        bus_write(A2_LO, 32'h22222222);
        bus_read(A1_HI, got); check32("A1_HI @0x00f8", got, 32'ha1a1a1a1);
        bus_read(A1_LO, got); check32("A1_LO @0x00f0", got, 32'h11111111);
        bus_read(A2_HI, got); check32("A2_HI @0x0108", got, 32'ha2a2a2a2);
        bus_read(A2_LO, got); check32("A2_LO @0x0100", got, 32'h22222222);
        bus_read(16'h0bad, got); check32("nieznany adres", got, 32'h00000000);

        $display("\nTEST 2: clear, latch GPIO i gpio_out=status");
        bus_write(CTRL, CTRL_CLEAR);
        bus_read(STATUS, got); check32("STATUS po CLEAR", got, 32'h00000000);
        check32("gpio_out po CLEAR", gpio_out, 32'h00000000);
        gpio_in = 32'h55aa00ff;
        #1 gpio_latch = 1'b1;
        #1 gpio_latch = 1'b0;
        #5 check32("gpio_in_s_insp po latch", gpio_in_s_insp, 32'h55aa00ff);

        $display("\nTEST 3: 1.5 * 1.5");
        bus_write(CTRL, CTRL_CLEAR);
        write_word(A1_HI, A1_LO, 64'h6000000000003fff);
        write_word(A2_HI, A2_LO, 64'h6000000000003fff);
        bus_write(CTRL, CTRL_START);
        bus_read(STATUS, got); check32("STATUS tuz po START", got, ST_BUSY);
        wait_not_busy();
        check_status_result("1.5*1.5", ST_DONE, 64'h4800000000004000);
        check32("gpio_out po DONE", gpio_out, ST_DONE);

        $display("\nTEST 4: wynik ujemny");
        bus_write(CTRL, CTRL_CLEAR);
        write_word(A1_HI, A1_LO, 64'hd000000000003fff);
        write_word(A2_HI, A2_LO, 64'h4000000000004000);
        bus_write(CTRL, CTRL_START);
        wait_not_busy();
        check_status_result("-1.25*2.0", ST_DONE | ST_NEGATIVE, 64'hd000000000004000);

        $display("\nTEST 5: zero, bad_ctrl, overflow, underflow");
        bus_write(CTRL, CTRL_CLEAR);
        write_word(A1_HI, A1_LO, 64'h0000000000000000);
        write_word(A2_HI, A2_LO, 64'h7000000000004002);
        bus_write(CTRL, CTRL_START);
        wait_not_busy();
        check_status_result("zero", ST_DONE | ST_ZERO, 64'h0000000000000000);

        bus_write(CTRL, CTRL_CLEAR);
        bus_write(CTRL, 32'hdeadbeef);
        bus_read(STATUS, got); check32("BAD_CTRL", got, ST_BAD_CTRL);

        bus_write(CTRL, CTRL_CLEAR);
        write_word(A1_HI, A1_LO, 64'h4000000000007ffe);
        write_word(A2_HI, A2_LO, 64'h4000000000004000);
        bus_write(CTRL, CTRL_START);
        wait_not_busy();
        bus_read(STATUS, got); check32("OVERFLOW", got, ST_OVERFLOW);

        bus_write(CTRL, CTRL_CLEAR);
        write_word(A1_HI, A1_LO, 64'h4000000000000001);
        write_word(A2_HI, A2_LO, 64'h4000000000000001);
        bus_write(CTRL, CTRL_START);
        wait_not_busy();
        bus_read(STATUS, got); check32("UNDERFLOW", got, ST_UNDERFLOW);

        $display("\nWszystkie testy Verilog zakonczone powodzeniem.");
        $finish;
    end
endmodule
