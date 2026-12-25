; printer_polled_e2e.asm - the C64 side of printer_polled_test.py (issue #1120).
;
; Chris's loop from c64bridge: OPEN 1,4,7 once, then per pass CHKOUT 1, four hex digits of the
; pass number, CR, CLRCHN. The numbers let the host find lost, repeated and damaged lines.
;
; The host reads while the loop runs:
;   $CF00/01  passes done           $CF02/03  passes that ended with ST<>0 or a KERNAL error
;   $CF04     $A5 once running
;
; Assemble with `make` in this directory (64tass).

PASSES  = $cf00
ERRORS  = $cf02
RUNNING = $cf04

SETLFS = $ffba
SETNAM = $ffbd
OPEN   = $ffc0
CHKOUT = $ffc9
CLRCHN = $ffcc
CHROUT = $ffd2
STATUS = $90

        * = $0801
        .word next, 10
        .byte $9e
        .text "2064"
        .byte 0
next    .word 0

        * = $0810

start:
        lda #0
        sta PASSES
        sta PASSES+1
        sta ERRORS
        sta ERRORS+1
        lda #$a5
        sta RUNNING
        lda #1                  ; logical file 1, device 4, secondary 7
        ldx #4
        ldy #7
        jsr SETLFS
        lda #0
        jsr SETNAM
        jsr OPEN

loop:
        lda #0
        sta STATUS
        ldx #1
        jsr CHKOUT
        bcs bad
        lda PASSES+1
        lsr
        lsr
        lsr
        lsr
        jsr digit
        lda PASSES+1
        and #15
        jsr digit
        lda PASSES
        lsr
        lsr
        lsr
        lsr
        jsr digit
        lda PASSES
        and #15
        jsr digit
        lda #13
        jsr CHROUT
        jsr CLRCHN
        lda STATUS
        bne bad
        jmp again
bad:    jsr CLRCHN
        inc ERRORS
        bne +
        inc ERRORS+1
+       lda #0
        sta STATUS
again:  inc PASSES
        bne loop
        inc PASSES+1
        jmp loop

digit:  cmp #10
        bcc +
        adc #6
+       adc #$30
        jmp CHROUT
