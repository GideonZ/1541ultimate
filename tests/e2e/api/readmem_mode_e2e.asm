; Longest time between two passes of a tight loop, in cycles, so a host can tell whether
; something stopped the 6510. Used by readmem_mode_test.py.
;
; CIA2 timer A runs free from $FFFF. Interrupts are off and the screen is blanked, so no
; badline and no handler stretches a pass: what is left is the loop itself and whatever
; halts the processor. A halt of up to 65535 cycles is measured.
;
; $CF00/1  longest pass so far
; $CF02/3  passes, so the host can see that the program runs
; $CF04    the host writes 1 to start a new measurement; the program clears it

MAXGAP  = $CF00
PASSES  = $CF02
RESTART = $CF04
PREV    = $FB
NOW     = $FD

        * = $0801
        .word nextline
        .word 10
        .byte $9e
        .text "2061"
        .byte 0
nextline
        .word 0

        sei
        lda #$0b                ; display off: no badlines
        sta $d011
        lda #$ff
        sta $dd04
        sta $dd05
        lda #$11                ; load and start, continuous
        sta $dd0e

clear   lda #0
        sta MAXGAP
        sta MAXGAP+1
        sta RESTART
        jsr readtimer
        lda NOW
        sta PREV
        lda NOW+1
        sta PREV+1

loop    lda RESTART
        bne clear
        jsr readtimer
        sec                     ; the timer counts down: gap = previous - now
        lda PREV
        sbc NOW
        tax
        lda PREV+1
        sbc NOW+1
        tay
        lda NOW
        sta PREV
        lda NOW+1
        sta PREV+1
        cpy MAXGAP+1
        bcc counted
        bne longer
        cpx MAXGAP
        bcc counted
longer  stx MAXGAP
        sty MAXGAP+1
counted inc PASSES
        bne loop
        inc PASSES+1
        jmp loop

; The timer as one 16-bit value: read the high byte again and retry if it moved.
readtimer
        lda $dd05
        sta NOW+1
        lda $dd04
        sta NOW
        lda $dd05
        cmp NOW+1
        bne readtimer
        rts
