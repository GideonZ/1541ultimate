; The look at the bus that IDEDOS 0.91 (IDE64) takes before it opens a file ($AE4D-$AE82
; in bank 0 of the C64 cartridge): ATN and CLK taken together, DATA read at once, CLK
; released 12 cycles after it was taken ("ready to send"), a wait for every device to
; release DATA ("ready for data"), and ATN released again without a byte. IDEDOS tries
; that 256 times, then reports DEVICE NOT PRESENT.
;
; Mailbox, all set before GO:
;   $c000 GO (1), cleared when done     $c001 READY ($a5 once running)
;   $c002 CLK hold: 0 = IDEDOS's 12 cycles, n = 10 + 5n cycles
;   $c003 result: bit 7 set when no device pulled DATA 4 cycles after ATN
;   $c004 time from releasing CLK to DATA released, in 11-cycle steps, low byte first;
;         $ffff when DATA was still held after about 45 ms
; The pulse starts in the lower border, where no badline can stretch it.
* = $0801
    .word basic_end, 10
    .byte $9e
    .text "2061"
    .byte 0
basic_end
    .word 0
    lda #0
    sta $c000
    lda #$a5
    sta $c001
idle
    lda $c000
    beq idle
    sei
    jsr pulse
    cli
    lda #0
    sta $c000
    jmp idle

; One pulse and the wait after it; clobbers A, X, Y.
pulse
    ; wait for raster line 256 or later: below the last badline
lower_border
    bit $d011
    bpl lower_border
    ; the three values for $dd00: idle, ATN alone, ATN and CLK
    lda $dd00
    and #$c7                ; ATN, CLK and DATA released, VIC bank and TXD kept
    sta idle_bits
    ora #$08
    tax                     ; ATN alone
    ora #$10                ; ATN and CLK
    ldy $c002
    bne long_hold
    ; IDEDOS's own timing: STA $DD00, AND, BIT $DD00, BMI, STA $DD00
    sta $dd00               ; ATN and CLK taken ($AE57)
    bit $dd00               ; N = DATA released: nobody answered ($AE5C)
    nop
    nop
    stx $dd00               ; CLK released 12 cycles after it was taken ($AE61)
    php
    jmp wait_data
long_hold
    sta $dd00               ; ATN and CLK taken
    bit $dd00               ; N = DATA released: nobody answered
    php
hold_loop
    dey                     ; 5 cycles a step
    bne hold_loop
    stx $dd00               ; CLK released 10 + 5n cycles after it was taken
wait_data
    pla
    and #$80
    sta $c003
    ; count until every device has released DATA ($AE66-$AE70), 11 cycles a step
    ldx #0
    ldy #0
count
    bit $dd00
    bmi released
    iny
    bne count
    inx
    cpx #$10
    bne count
    ldx #$ff                ; not within 4096 steps, about 45 ms
    ldy #$ff
released
    sty $c004
    stx $c005
    lda idle_bits
    sta $dd00               ; ATN released without a byte ($AE82)
    rts

idle_bits
    .byte 0
