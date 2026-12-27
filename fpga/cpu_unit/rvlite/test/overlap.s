# Accesses to the field engine and the data port right after each other, see ../vhdl_sim/tb_fe_overlap.vhd
    .global _start
_start:
    lui   s0, 0x10000       # I/O
    lui   s1, 0x20000       # field engine: operands
    lui   s2, 0x20004       # field engine: command / status
    lui   s3, 0x20002       # field engine: modulus
    li    t0, 2
    sw    t0, 8(s2)         # two words per operand
    li    t0, -1
    sw    t0, 0(s3)
    srli  t0, t0, 1
    sw    t0, 4(s3)
    sw    zero, 0(s1)       # r0 = 0
    sw    zero, 4(s1)
    li    t0, 1
    sw    t0, 64(s1)        # r1 = 1
    sw    zero, 68(s1)
    lui   s4, 0x1000
    addi  s4, s4, 1         # command: r0 = r0 + r1
1:
    lw    a0, 0(s2)         # field engine is busy during the I/O read
    lbu   a1, 0(s0)
    sw    a1, 0x600(zero)
    lw    a0, 0(s2)         # field engine is busy during the I/O write
    sb    a1, 4(s0)
    lbu   a2, 8(s0)         # data port is busy during the command
    sw    s4, 0(s2)
    lw    a3, 0(s1)
    sw    a3, 0x604(zero)
    j     1b
