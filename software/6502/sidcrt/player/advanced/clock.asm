;-----------------------------------------------------------------------
; FILE clock.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Routines for displaying a clock. The counting of the clock should be
;   synced with the VIC chip and is adjusted based on the system's clock
;   frequency.
;
; Use 64tass version 1.53.1515 or higher to assemble the code
;-----------------------------------------------------------------------

OPCODE_INX = $e8
OPCODE_DEX = $ca

countClock      dec frameCounter
                bpl clockDone
fps             ldx #50 - 1             ; frames per second - 1, set by initClock
                dec adjustCounter
                bpl +
adjInterval     lda #7                  ; seconds between clock adjustments - 1, set by initClock
                sta adjustCounter
adjust          inx                     ; set by initClock: INX delays, DEX speeds up the clock by one frame
adjFlag         lda #$01                ; set by initClock: 1 = delay, 2 = speed up (see timebar.countTimeBar)
                sta frameAdjust
+               stx frameCounter

                ldx #$04                ; the colon at time+2 always carries, since limit+2 is ':'
-               lda time,x
                inc time,x
                cmp limit,x
                bne clockDone
                lda #'0'
                sta time,x
                dex
                bpl -
clockDone       rts

displayClock    lda #':'                ; restore the colon, countClock and resetClock overwrite it with '0'
                sta time+2
                ldx #$04
-               lda time,x
digit           sta $0798,x
                dex
                bpl -
                rts

initClock       jsr detection.detectC64Clock
                sta palntsc

                tax
                ldy #50 - 1
                and #$03
                beq +
                ldy #60 - 1             ; NTSC
+               sty fps+1

                lda clockAdjustValues,x
                sta adjInterval+1

                lda #OPCODE_INX         ; delay the clock (PAL, NTSC OLD and DREAN)
                ldy #$01
                dex
                bne +
                lda #OPCODE_DEX         ; speed up the clock (NTSC NEW)
                iny
+               sta adjust
                sty adjFlag+1
                rts

resetClock      ldx #$04
                lda #'0'
-               sta time,x
                dex
                bpl -

                lda fps+1
                sta frameCounter
                rts

                .section data
clockAdjustValues                       ; indexed by palntsc (0, 1, 2 or 4)
                .byte 7   ;PAL      312*63 / (0985248.611 - 312*63*50) - 1
                .byte 5   ;NTSC NEW 263*65 / (1022727.143 - 263*65*60) + 1
                .byte 0   ;NTSC OLD 262*64 / (1022727.143 - 262*64*60) - 1
adjustCounter   .byte 0   ;unused index 3 of clockAdjustValues
                .byte 1   ;DREAN    312*65 / (1023444.571 - 312*65*50) - 1

frameCounter    .byte 0

time            .byte '0', '0', ':', '0', '0'
limit           .byte '9', '9', ':', '5', '9'
                .send
