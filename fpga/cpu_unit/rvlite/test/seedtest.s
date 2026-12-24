# Test of the 'seed' CSR (Zkr), used by tb_seed.vhd, which holds a copy of the machine code.
# All results are written to address 0x1000 and up, which is where the testbench looks:
#   0x1000: random word, as read from the CSR (16 times)
#   0x1004: cause of a trap
#   0x1008: end of test
.equ seed, 0x015

.section .text
.globl _start

_start:
    la      t0, trap
    csrw    mtvec, t0
    lui     s0, 1
    li      s1, 16
    li      s2, 2
poll:
    csrrw   a0, seed, x0
    srli    a1, a0, 30
    bne     a1, s2, poll
    sw      a0, 0(s0)
    addi    s1, s1, -1
    bnez    s1, poll

    # These four are read-only accesses, and should trap
    csrrs   a0, seed, x0
    csrrc   a0, seed, x0
    csrrsi  a0, seed, 0
    csrrci  a0, seed, 0
    # These should not trap
    csrrwi  a0, seed, 0
    csrrsi  a0, seed, 1
    csrrs   a0, seed, s2
    csrrs   a0, mscratch, x0
    sw      x0, 8(s0)
end:
    j       end

    .balign 4
trap:
    csrr    t1, mcause
    sw      t1, 4(s0)
    csrr    t1, mepc
    addi    t1, t1, 4
    csrw    mepc, t1
    mret
