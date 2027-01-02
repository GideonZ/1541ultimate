;-----------------------------------------------------------------------
; FILE math.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Math routines used by the advanced player.
;
; Don't add routines to the file that are not used by the
; advanced player, otherwise the player will grow in size.
;
; Use 64tass version 1.53.1515 or higher to assemble the code
;-----------------------------------------------------------------------

; multiply60, multiply6, multiply5
;   input:
;   - 16-bit number in inOut
;   output:
;   - 16-bit number in inOut
;   - XR, YR: destroyed
multiply60      ; 60x = 2 * 5 * 6
                asl inOut
                rol inOut+1
                jsr multiply5

multiply6       ; 6x = 2 * (2 + 1)
                asl inOut
                rol inOut+1
                ldy #1
                bne +               ; always; no bit $xxxx trick, the relocator
                                    ; would see it as an address and relocate it

multiply5       ; 5x = 4 + 1
                ldy #2
+               ldx inOut+1
                lda inOut
-               asl
                rol inOut+1
                dey
                bne -

                clc
                adc inOut
                sta inOut
                txa
                adc inOut+1
                sta inOut+1
                rts

; convertNumToDecDigit
;   input:
;   - AC: number n (0 - 255)
;   output:
;   - AC, XR, YR: digits (PETSCII) of n + 1 (001 - 256)
;   this routine is also called from outside the player at its
;   unrelocated address, so it must stay position independent
convertNumToDecDigit
                ldx #'0'
                sec
                sbc #99             ; (n + 1) - 100, without the overflow of n + 1
                bcc +
-               inx
                sbc #100
                bcs -
+               adc #100            ; AC = (n + 1) mod 100, C = 1
                tay
                txa
                pha                 ; hundreds digit

                tya
                ldx #'0' - 1
-               inx
                sbc #10
                bcs -
                adc #10 + '0'
                tay                 ; ones digit
                pla
                rts

; bcdToBin
;   input:
;   - AC: BCD number
;   output:
;   - AC: binary number
;   - C = 0
;   - XR, YR: destroyed
bcdToBin        tax
                and #$0f
                tay
                txa
                lsr
                lsr
                lsr
                lsr
                tax
                tya
                clc
                adc bcdConvert10,x
                rts

                .section data
inOut           .byte 0, 0

bcdConvert10    .byte 0, 10, 20, 30, 40, 50, 60, 70, 80, 90
                .send
