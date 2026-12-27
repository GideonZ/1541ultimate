; Stimulus for menu_freeze_dma_test.py: masks every interrupt, fills the stack
; page with one value and then only counts. The 6510 pushes nothing after that,
; so a changed stack page means something else ran on it.

FILL  = $a5
count = $c100                   ; 16 bits, moves while the program runs

*=$0801
        .word basic_end, 10
        .null $9e, format("%d", start)
basic_end:
        .word 0

start:
        sei
        lda #$7f
        sta $dc0d
        sta $dd0d
        lda $dc0d
        lda $dd0d
        ldx #$ff
        txs
        inx
        lda #FILL
-       sta $0100,x
        inx
        bne -
loop:
        inc count
        bne loop
        inc count+1
        jmp loop
