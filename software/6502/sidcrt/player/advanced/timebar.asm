;-----------------------------------------------------------------------
; FILE timebar.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Routines for displaying the time bar used by the advanced player.
;
;   The bar is sprite 0 moving from x = 0 to x = 320 during the song. The
;   sprite x-position ($d000/$d010) is used as the bar position.
;
;   The bar must move 320 pixels in 10 * frm frames (frm = song length in
;   frames / 10), so 32 pixels every frm frames. Each frame 32 is added to
;   frameAcc and for every time frm fits in frameAcc, frm is subtracted and
;   the bar is moved by one pixel.
;
; Use 64tass version 1.53.1515 or higher to assemble the code
;-----------------------------------------------------------------------

barLength = math.inOut          ; song length in frames / 10, minus 1

initTimeBar     lda #$06
                sta $d027     ; sprite 0 color
                lda #$f6
                sta $d001     ; y-pos
                lda #$00
                sta $d015
                sta $d000     ; x-pos
                sta $d010
                sta $d017
                sta $d01b     ; sprite in front of char
                sta $d01c
                sta $d01d
                sta frameAcc+0
                sta frameAcc+1
                sta math.inOut+1

                ; calculate song length in seconds
                lda currentSong
                asl
                tax

                lda extraPlayLoc
                adc #>songLength
                sta slDataLoc2+2
                sta slDataLoc3+2

slDataLoc3      lda songLength+1,x        ; seconds (BCD)
                pha
slDataLoc2      lda songLength+0,x        ; minutes (BCD)
                jsr math.bcdToBin
                sta math.inOut+0
                jsr math.multiply60
                pla
                jsr math.bcdToBin         ; returns with C = 0
                adc math.inOut+0
                sta math.inOut+0
                bcc +
                inc math.inOut+1
+
                jsr lengthToFrames        ; math.inOut = song length in frames / 10

                ; barLength = frm - 1, a song length of 0:00 gives $ffff so
                ; the bar won't move instead of moving endlessly
                lda barLength+0
                bne +
                dec barLength+1
+               dec barLength+0
                rts

afterInit       ldx #12
                lda #$ff
-               dex
spriteLocation  sta $0380,x
                bne -

                inx           ; enable first sprite
                stx $d015
                rts

countTimeBar    lsr frameAdjust           ; bit 0: skip a frame to stay in sync with the clock
                bcs noMove
                lsr frameAdjust           ; bit 1: count an extra frame to stay in sync with the clock
                bcc addFrame
                jsr addFrame

addFrame        clc
                lda frameAcc+0
                adc #32
                sta frameAcc+0
                bcc checkMove
                inc frameAcc+1

checkMove       lda barLength+0           ; move when frameAcc > barLength (frameAcc >= frm)
                cmp frameAcc+0
                lda barLength+1
                sbc frameAcc+1
                bcs noMove

                lda frameAcc+0            ; C = 0, so subtract barLength + 1 = frm
                sbc barLength+0
                sta frameAcc+0
                lda frameAcc+1
                sbc barLength+1
                sta frameAcc+1

                inc $d000                 ; move bar by one pixel
                bne +
                inc $d010
+               lda $d000
                and #$07
                bne checkMove             ; the bar only passes a char every 8 pixels

                lda $d010                 ; YR = x / 8 = number of chars passed (1 - 40)
                lsr
                lda $d000
                ror
                lsr
                lsr
                tay
                lda #$06
                sta $dbc0-1,y             ; colour the char that the bar just passed
                cpy #$28
                bcc checkMove             ; x < 320

                lda #$ff                  ; bar is full, stop moving
                sta barLength+0
                sta barLength+1
noMove          rts

lengthToFrames  lda palntsc
                and #$03
                bne math.multiply6        ; multiply by 6 for NTSC
                jmp math.multiply5        ; multiply by 5 for PAL

                .section data
frameAcc        .byte 0, 0
                .send
