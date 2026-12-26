# Program for tb_debug. It computes a signature, that may not change when the
# debugger halts, steps and inspects the core at random moments.
#
# I/O at 0x10000000: 0 = write: acknowledge interrupt
#                    4 = write: one per loop; the testbench counts them
#                    8 = write: done
        .equ    LOOPS, 60
        .globl  _start
_start: j       main
        .org    0x10
trap:   csrw    mscratch, t0
        csrr    t0, mcause
        bltz    t0, irq
        csrr    t0, mepc                # ecall or illegal instruction: skip it, and count
        addi    t0, t0, 4
        csrw    mepc, t0
        lw      t0, 0x704(zero)
        addi    t0, t0, 1
        sw      t0, 0x704(zero)
        csrr    t0, mscratch
        mret
irq:    lui     t0, 0x10000
        sb      zero, 0(t0)
        lw      t0, 0x708(zero)
        addi    t0, t0, 1
        sw      t0, 0x708(zero)
        csrr    t0, mscratch
        mret

main:   li      sp, 0x2000
        li      t0, 0x10
        csrw    mtvec, t0
        li      s10, 0x10000000
        sw      zero, 0x704(zero)
        sw      zero, 0x708(zero)
        li      t0, 0x714               # pointer
        sw      t0, 0x710(zero)
        li      t0, 0x800
        csrw    mie, t0
        csrsi   mstatus, 8
        li      s0, 0x12345678          # signature
        li      s1, LOOPS
        li      s2, 0x1000              # buffer
loop:   mv      a0, s0
        call    mix
        mv      s0, a0
        andi    t1, s0, 0x7C            # store and load at pseudo random places
        add     t1, t1, s2
        sw      s0, 0(t1)
        sb      s1, 1(t1)
        lw      t2, 0(t1)
        add     s0, s0, t2
        lbu     t2, 1(t1)
        xor     s0, s0, t2
watched:
        sw      s0, 0x700(zero)
        lh      t2, 0x702(zero)
        sub     s0, s0, t2
        lw      t0, 0x710(zero)         # address from a load, that is still in the pipeline
pointer:
        sw      s0, 0(t0)
        ecall
        andi    t1, s1, 7
        bnez    t1, 1f
        .word   0                       # illegal
1:      sb      s1, 4(s10)
# self modifying code: change the immediate of an instruction that is in the cache
        la      t0, patch
        lw      t1, 0(t0)
        li      t2, 0x00100000
        add     t1, t1, t2
        j       modify
# The second fence.i waits for the slow I/O read, while the cache fills the next line,
# which the first fence.i removed. The flush should not get lost.
        .balign 32
modify: fence.i
        call    patch                   # old instruction is in the cache again
        sw      t1, 0(t0)
        nop
        nop
        nop
        lbu     t2, 12(s10)
        fence.i
        call    patch                   # next line
        add     s0, s0, t3
        addi    s1, s1, -1
        bnez    s1, loop
        lw      t0, 0x704(zero)
        add     s0, s0, t0
        sw      s0, 0x70C(zero)
        csrci   mstatus, 8
        sb      s0, 8(s10)
stop:   j       stop

mix:    addi    sp, sp, -16
        sw      ra, 0(sp)
        sw      s3, 4(sp)
        mv      s3, a0
        slli    a1, a0, 13
        xor     a0, a0, a1
        srli    a1, a0, 17
        xor     a0, a0, a1
        slli    a1, a0, 5
        xor     a0, a0, a1
        csrw    mscratch, a0            # may be changed by the trap handler; not used
        andi    a1, a0, 1
        beqz    a1, 2f
        call    leaf
2:      add     a0, a0, s3
        lw      s3, 4(sp)
        lw      ra, 0(sp)
        addi    sp, sp, 16
        ret
leaf:   addi    a0, a0, 0x123
        ret
        .balign 32
patch:  addi    t3, zero, 0
        ret
