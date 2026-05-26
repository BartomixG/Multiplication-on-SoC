/* verilator lint_off UNUSED */
/* verilator lint_off UNDRIVEN */
/* verilator lint_off MULTIDRIVEN */
/* verilator lint_off COMBDLY */
/* verilator lint_off WIDTH */

module gpioemu(
    n_reset,
    saddress, srd, swr,
    sdata_in, sdata_out,
    gpio_in, gpio_latch,
    gpio_out,
    clk,
    gpio_in_s_insp
);

    input           n_reset;
    input  [15:0]   saddress;
    input           srd;
    input           swr;
    input  [31:0]   sdata_in;
    output [31:0]   sdata_out;
    input  [31:0]   gpio_in;
    input           gpio_latch;
    output [31:0]   gpio_out;
    input           clk;
    output [31:0]   gpio_in_s_insp;

    // Rejestry interfejsu QEMU
    reg [31:0] sdata_out;
    reg [31:0] gpio_in_s;

    // Rejestry zgodne z mapą adresow ze specyfikacji.
    reg [31:0] a1_hi;
    reg [31:0] a1_lo;
    reg [31:0] a2_hi;
    reg [31:0] a2_lo;
    reg [31:0] res_hi;
    reg [31:0] res_lo;
    reg [31:0] status_reg;
    reg [3:0]  state;

    /* Rejestry robocze uzywane podczas mnozenia mantys i pakowania wyniku. */
    reg        work_sign;
    reg [14:0] work_exp1;
    reg [14:0] work_exp2;
    reg [95:0] product;
    reg [95:0] multiplicand;
    reg [47:0] multiplier;
    reg [5:0]  mul_count;
    reg [47:0] rounded_mant;
    reg [17:0] rounded_exp;

    wire [63:0] arg1 = {a1_hi, a1_lo};
    wire [63:0] arg2 = {a2_hi, a2_lo};

    /* Rozbicie slow 64-bitowych na znak, mantyse i exponent. */
    wire        arg1_sign = arg1[63];
    wire        arg2_sign = arg2[63];
    wire [47:0] arg1_mant = arg1[62:15];
    wire [47:0] arg2_mant = arg2[62:15];
    wire [14:0] arg1_exp  = arg1[14:0];
    wire [14:0] arg2_exp  = arg2[14:0];

    wire arg1_zero      = (arg1_exp == 15'd0) && (arg1_mant == 48'd0);
    wire arg2_zero      = (arg2_exp == 15'd0) && (arg2_mant == 48'd0);
    wire arg1_subnormal = (arg1_exp == 15'd0) && (arg1_mant != 48'd0);
    wire arg2_subnormal = (arg2_exp == 15'd0) && (arg2_mant != 48'd0);
    wire arg1_special   = (arg1_exp == 15'h7fff);
    wire arg2_special   = (arg2_exp == 15'h7fff);
    wire arg1_bad_norm  = (arg1_exp != 15'd0) && (arg1_exp != 15'h7fff) && (arg1_mant[47] == 1'b0);
    wire arg2_bad_norm  = (arg2_exp != 15'd0) && (arg2_exp != 15'h7fff) && (arg2_mant[47] == 1'b0);

    /*
     * Normalizacja mantysy.
     * product_ge_2 mowi, czy iloczyn mantys jest w [2,4), czy w [1,2).
     * Nadmiarowe mlodsze bity sa obcinane.
     */
    wire product_ge_2 = product[95];
    wire [47:0] mant_trunc = product_ge_2 ? product[95:48] : product[94:47];
    wire [17:0] exp_sum_after_trunc = {3'd0, work_exp1} + {3'd0, work_exp2} + {17'd0, product_ge_2};
    wire [17:0] exp_after_trunc = exp_sum_after_trunc - 18'd16383;

    /* Stany automatu sterujacego obliczeniem. */
    localparam ST_IDLE      = 4'd0;
    localparam ST_PREPARE   = 4'd1;
    localparam ST_MUL       = 4'd2;
    localparam ST_NORMALIZE = 4'd3;
    localparam ST_PACK      = 4'd4;
    localparam ST_DONE      = 4'd5;
    localparam ST_ERR       = 4'd6;

    /* Bity STATUS odczytywane przez modul jadra i program testowy. */
    localparam STATUS_IDLE      = 32'h00000000;
    localparam STATUS_BUSY      = 32'h00000001;
    localparam STATUS_DONE      = 32'h00000002;
    localparam STATUS_ZERO      = 32'h00000004;
    localparam STATUS_UNDERFLOW = 32'h00000008;
    localparam STATUS_OVERFLOW  = 32'h00000010;
    localparam STATUS_BAD_CTRL  = 32'h00000020;
    localparam STATUS_NEGATIVE  = 32'h00000040;

    /* Reset zeruje rejestry i ustawia automat w stanie IDLE. */
    always @(negedge n_reset) begin
        a1_hi        <= 32'd0;
        a1_lo        <= 32'd0;
        a2_hi        <= 32'd0;
        a2_lo        <= 32'd0;
        res_hi       <= 32'd0;
        res_lo       <= 32'd0;
        status_reg   <= STATUS_IDLE;
        sdata_out    <= 32'd0;
        gpio_in_s    <= 32'd0;
        state        <= ST_IDLE;
        work_sign    <= 1'b0;
        work_exp1    <= 15'd0;
        work_exp2    <= 15'd0;
        product      <= 96'd0;
        multiplicand <= 96'd0;
        multiplier   <= 48'd0;
        mul_count    <= 6'd0;
        rounded_mant <= 48'd0;
        rounded_exp  <= 18'd0;
    end

    /* Zatrzask pomocniczego wejscia GPIO */
    always @(posedge gpio_latch) begin
        gpio_in_s <= gpio_in;
    end

    /*
     * Zapis z procesora do rejestrow MMIO.
     * Argumenty sa zapisywane po 32 bity, a CTRL uruchamia albo czysci modul.
     */
    always @(posedge swr) begin
        if (saddress == 16'h00f8) begin
            a1_hi <= sdata_in;
        end else if (saddress == 16'h00f0) begin
            a1_lo <= sdata_in;
        end else if (saddress == 16'h0108) begin
            a2_hi <= sdata_in;
        end else if (saddress == 16'h0100) begin
            a2_lo <= sdata_in;
        end else if (saddress == 16'h0128) begin
            if (sdata_in == 32'h00000001) begin
                if (state == ST_IDLE || state == ST_DONE || state == ST_ERR) begin
                    status_reg <= STATUS_BUSY;
                    state <= ST_PREPARE;
                end
            end else if (sdata_in == 32'h00000002) begin
                res_hi <= 32'd0;
                res_lo <= 32'd0;
                status_reg <= STATUS_IDLE;
                state <= ST_IDLE;
            end else begin
                status_reg <= STATUS_BAD_CTRL;
                state <= ST_ERR;
            end
        end
    end

    /*
     * Glowny automat obliczeniowy.
     * Iteracyjne mnożenie mantys: jeden bit mnoznika na jeden krok.
     */
    always @(posedge clk) begin
        if (state == ST_PREPARE) begin
            work_sign <= arg1_sign ^ arg2_sign;
            work_exp1 <= arg1_exp;
            work_exp2 <= arg2_exp;
            product <= 96'd0;
            multiplicand <= {48'd0, arg1_mant};
            multiplier <= arg2_mant;
            mul_count <= 6'd0;

            if (arg1_zero || arg2_zero) begin
                /* Mnozenie przez zero konczy sie od razu statusem DONE|ZERO. */
                res_hi <= 32'd0;
                res_lo <= 32'd0;
                status_reg <= STATUS_DONE | STATUS_ZERO;
                state <= ST_DONE;
            end else if (arg1_special || arg2_special) begin
                /* Exponent 0x7fff traktujemy jako przypadek specjalny spoza specyfikacji. */
                res_hi <= 32'h7fffffff;
                res_lo <= 32'hffffffff;
                status_reg <= STATUS_BAD_CTRL;
                state <= ST_ERR;
            end else if (arg1_subnormal || arg2_subnormal || arg1_bad_norm || arg2_bad_norm) begin
                /* Liczby subnormalne i niekanoniczne nie sa liczone jako normalne dane. */
                res_hi <= 32'd0;
                res_lo <= 32'd0;
                status_reg <= STATUS_BAD_CTRL;
                state <= ST_ERR;
            end else begin
                status_reg <= STATUS_BUSY;
                state <= ST_MUL;
            end
        end else if (state == ST_MUL) begin
            /* Jesli aktualny bit mnoznika jest 1, dodajemy przesunieta mantyse. */
            if (multiplier[0]) begin
                product <= product + multiplicand;
            end
            multiplicand <= multiplicand << 1;
            multiplier <= multiplier >> 1;
            mul_count <= mul_count + 6'd1;
            if (mul_count == 6'd47) begin
                state <= ST_NORMALIZE;
            end
        end else if (state == ST_NORMALIZE) begin
            /* Zatrzaskujemy uciety wynik normalizacji przed sprawdzeniem zakresu exponentu. */
            rounded_mant <= mant_trunc;
            rounded_exp <= exp_after_trunc;
            state <= ST_PACK;
        end else if (state == ST_PACK) begin
            if (rounded_exp == 18'd0 || rounded_exp[17]) begin
                /* Exponent poza dolnym zakresem oznacza underflow. */
                res_hi <= 32'd0;
                res_lo <= 32'd0;
                status_reg <= STATUS_UNDERFLOW;
                state <= ST_ERR;
            end else if (rounded_exp > 18'd32766) begin
                /* Exponent wiekszy niz 32766 oznacza overflow. */
                res_hi <= {work_sign, 31'h7fffffff};
                res_lo <= 32'hffffffff;
                status_reg <= STATUS_OVERFLOW | (work_sign ? STATUS_NEGATIVE : 32'd0);
                state <= ST_ERR;
            end else begin
                res_hi <= {work_sign, rounded_mant[47:17]};
                res_lo <= {rounded_mant[16:0], rounded_exp[14:0]};
                status_reg <= STATUS_DONE | (work_sign ? STATUS_NEGATIVE : 32'd0);
                state <= ST_DONE;
            end
        end
    end

    /* Odczyt rejestrow MMIO przez procesor. */
    always @(posedge srd) begin
        if (saddress == 16'h0110) begin
            sdata_out <= status_reg;
        end else if (saddress == 16'h0120) begin
            sdata_out <= res_hi;
        end else if (saddress == 16'h0118) begin
            sdata_out <= res_lo;
        end else if (saddress == 16'h00f8) begin
            sdata_out <= a1_hi;
        end else if (saddress == 16'h00f0) begin
            sdata_out <= a1_lo;
        end else if (saddress == 16'h0108) begin
            sdata_out <= a2_hi;
        end else if (saddress == 16'h0100) begin
            sdata_out <= a2_lo;
        end else begin
            sdata_out <= 32'd0;
        end
    end

    /* gpio_out pokazuje status takze jako wyjscie GPIO emulatora. */
    assign gpio_out = status_reg;
    assign gpio_in_s_insp = gpio_in_s;

endmodule
