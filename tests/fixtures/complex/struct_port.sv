typedef struct packed {
    logic [3:0] opcode;
    logic [7:0] operand;
} instr_t;

module top (
    input  wire     clk,
    input  instr_t  instr,
    output wire     valid
);
endmodule
