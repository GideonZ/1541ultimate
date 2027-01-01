;-----------------------------------------------------------------------
; FILE songlengths.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Reads the song lengths from the associated SSL file.
;   More information about SSL files can be found here:
;     HVSC/C64Music/DOCUMENTS/Songlengths.faq
;-----------------------------------------------------------------------

; CONSTANTS
LOCATION_SSL = $9e00                    ; the last 512 bytes of the 8K cartridge
DEFAULT_SONG_LENGTH = $ac

                .cerror (LOCATION_SSL & $ff) != 0, "LOCATION_SSL must be page aligned"

; loadSongLengths: Loads the song lengths to specified address.
;                  The song lengths will be placed at $9E00 of the cartridge ROM when
;                  an associated SSL file is found during the load of the SID/MUS file.
;                  When there is an invalid value located at $9E00 or the value
;                  is interpreted as 00:00 seconds then the default time is set.
; input:
;   - XR: number of songs where value $00 means 1 song and value $ff means 256 songs.
;   - $aa: lo-byte of address where the song lengths should be written to.
;   - $ab: hi-byte of address where the song lengths should be written to.
;   - $ac: default song length in minutes
loadSongLengths
                ldy #<LOCATION_SSL
                sty $ad
                lda #>LOCATION_SSL
                sta $ae
                jsr isSslValid      ; C = 0 when no SSL is found, writeAddress preserves C

                inx
-               lda DEFAULT_SONG_LENGTH
                bcc +
                lda ($ad),y         ; minutes
+               jsr writeAddress
                iny
                lda #$00
                bcc +
                lda ($ad),y         ; seconds
+               jsr writeAddress
                iny                 ; after INC Y, Y is always even
                bne +
                inc $ab
                inc $ae
+               dex
                bne -
                rts

; isSslValid: checks if the first song length at LOCATION_SSL is a BCD value other than 00:00
; output: C = 1 when valid, C = 0 when no SSL is found or the value is invalid
isSslValid      lda LOCATION_SSL
                cmp #$a0
                bcs notValid        ; no BCD value
                and #$0f
                cmp #$0a
                bcs notValid        ; no BCD value

                lda LOCATION_SSL
                ora LOCATION_SSL + 1
                cmp #$01            ; C = 0 when value is $0000, then no SSL file is found
                rts
notValid        clc
                rts

displayCurSongLength
                jsr isSslValid
                bcc dontWriteSongLength     ; if there is no ssl available then don't display default time for normal player

                lda SCREEN_LOCATION
                adc #$03 - 1        ; C = 1
                sta $ff
                lda #$bb
                sta $fe

                lda SONG_TO_PLAY
                asl
                tax

                ldy #$00
                lda LOCATION_SSL,x  ; minutes
                jsr writeBcd
                lda #':' - '0'
                jsr writeDigit
                lda LOCATION_SSL + 1,x  ; seconds
writeBcd        pha
                lsr
                lsr
                lsr
                lsr
                jsr writeDigit
                pla
                and #$0f
writeDigit      ora #'0'
                jsr screenWrite
                iny
dontWriteSongLength
                rts
