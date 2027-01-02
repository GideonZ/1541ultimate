;-----------------------------------------------------------------------
; FILE detectionwrapper.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2018 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Wrapper of dectection routines for system info and SIDFX support.
;-----------------------------------------------------------------------

; CONSTANTS
MODEL_8580 = 0
MODEL_6581 = 1
MODEL_UNKNOWN = 2

; detectSystem
;   input: none
;   output:
;   - AC: system clock type
;       00 = PAL (312 raster lines, 63 cycles per line)
;       01 = NTSC (263 raster lines, 65 cycles per line)
;       02 = NTSC (262 raster lines, 64 cycles per line, old VIC with bug)
;       04 = PAL Drean (312 raster lines, 65 cycles per line)
;   - YR: SID model
;       00 = 8580
;       01 = 6581
;       02 = unknown
;   - XR: SIDFX detection
;       00 = no SIDFX
;       01 = SIDFX found
detectSystem    jsr extraPlayer.codeStart + extraPlayer.detection.detectC64Clock
                pha
                jsr detectSidModel
                tay
                pla
                rts

detectSidModel  jsr sidFx.detectSidFx
                beq detectNormalSid

                jsr getRequiredSidInfo

                jsr sidFx.configureSidFx
                ; AC = detected SID model (0 = 8580, 1 = 6581, 2 = unknown)
                ldx #$01        ; 1 = SIDFX found
                rts

detectNormalSid jsr extraPlayer.codeStart + extraPlayer.detection.detectSidModel
                ldx #$00        ; XR: 0 = no SIDFX
                rts             ; AC: 0 = 8580, 1 = 6581, 2 = unknown

; detectSidModelAt: detects the SID model at a SID address with the same timing as
;                   detection.detectSidModel. The routine is copied to RAM where the
;                   SID address is patched into its instructions.
;   input:
;   - AC: SID address, e.g. $42 for $D420
;   output:
;   - AC: SID model
;       00 = 8580
;       01 = 6581
;       02 = unknown
DETECT_RAM = $0118                      ; after screenWrite at $0100
                .cerror DETECT_RAM <= screenBankTemp, "detectAt overlaps screenWrite"

detectSidModelAt
                pha
                ldy #detectAtEnd - detectAt - 1
-               lda detectAt,y
                sta DETECT_RAM,y
                dey
                bpl -
                pla
                pha
                lsr
                lsr
                lsr
                lsr
                ora #$d0
                sta TEMP        ; hi-byte of the SID address
                pla
                asl
                asl
                asl
                asl             ; lo-byte of the SID address
                ldx #detectAtOperandsEnd - detectAtOperands - 1
-               ldy detectAtOperands,x
                pha
                clc
                adc DETECT_RAM,y        ; add the SID register
                sta DETECT_RAM,y
                lda TEMP
                sta DETECT_RAM + 1,y
                pla
                dex
                bpl -
                jmp DETECT_RAM

detectAt
                .logical DETECT_RAM
                lda #$ff        ; make sure the check is not done on a bad line
-               cmp $d012
                bne -
                lda #$48        ; test bit should be set
detectAt1       sta $d012
detectAt2       sta $d00f
                lsr             ; activate sawtooth waveform
detectAt3       sta $d012
detectAt4       lda $d01b
                tax
                and #$fe
                bne +           ; unknown SID chip, most likely emulated or no SID at the address
detectAt5       lda $d01b       ; try to read another time where the value should always be $03 on a real SID for all SID models
                cmp #$03
                beq ++
+               ldx #$02
+               txa
                rts
                .here
detectAtEnd
                .cerror DETECT_RAM + detectAtEnd - detectAt > SIDS_ADDRESS, "detectAt overlaps SIDS_ADDRESS"

; offsets of the operands with a SID register in detectAt
detectAtOperands
                .byte detectAt1 + 1 - DETECT_RAM, detectAt2 + 1 - DETECT_RAM, detectAt3 + 1 - DETECT_RAM
                .byte detectAt4 + 1 - DETECT_RAM, detectAt5 + 1 - DETECT_RAM
detectAtOperandsEnd

getRequiredSidInfo
                ldy #$7a
                jsr readHeader
                beq monoSid

                cmp #$42
                bne +
                lda #$04        ; Stereo, SID#2 on $D420
                rts
+               cmp #$50
                bne +
                lda #$05        ; Stereo, SID#2 on $D500
                rts
+               cmp #$e0
                bne monoSid
                lda #$06        ; Stereo, SID#2 on $DE00
                rts

monoSid         ldy #$77
                jsr readHeader
                lsr
                lsr
                lsr
                lsr
                and #$03
                tax
                lda modelMapping,x
                rts             ; AC: 0 = 8580, 1 = 6581, 2 = unknown

modelMapping    .byte MODEL_UNKNOWN, MODEL_6581, MODEL_8580, MODEL_6581 ; when SID tune supports both models, then always force to play on 6581
