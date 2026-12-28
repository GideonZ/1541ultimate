;-----------------------------------------------------------------------
; Ultimate SID Player V2.0d - Sidplayer for the Ultimate hardware
;
; Written by Wilfred Bos - April 2009
;                          August 2017 - January 2018
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; Info:
;  Editing the source code should be done in a text editor which supports UTF-8.
;
;  Call the player by activating the cartridge and performing a reset. Pass tune
;  selection in the SID header at offset $10 (default song)
;  The player needs a SID header which is located somewhere in memory. The SID
;  header should be located at address $XX00. The location of the header should
;  be passed at address $0164/$0165 after a DMA load of the song + header data.
;  The version ($04), data offset ($06), load address ($08), init address ($0A)
;  play address ($0C), songs ($0e) and startSong ($10) in the SID header should
;  be set in little endian format. The original SID header is in big endian
;  format.
;  The SID header should include the load address at offset $7c (if present).
;  Therefore just copy the original SID header till offset $7e in front of the
;  player. Set the load end address of the SID tune after the SID header at $7e
;  in little endian format.
;
;-----------------------------------------------------------------------

                * = $8000           ; base address of cartridge

                .byte <baseCrt.start        ; cold start vector
                .byte >baseCrt.start
                .byte <baseCrt.startNMI     ; nmi vector
                .byte >baseCrt.startNMI
                .byte 'C' + $80, 'B' + $80, 'M' + $80, '8', '0'   ; CBM80

                .text 0, 'Ultimate SID Player Cartridge V3.0 - Copyright (c) 2009-2026 Wilfred Bos / Gideon Zweijtzer', 0

baseCrt         .binclude 'basecrt.asm'

                ldx #readMemEnd - readMem - 1
                .cerror readMemEnd - readMem > $80, "readMem must not exceed 128 bytes"
-               lda readMem,x
                sta $0180,x
                dex
                bpl -

                ldy #$03
-               jsr readHeader
                cmp SIDMagic - 1,y ; detect if header is a real SID header
                bne baseCrt.reset  ; header is no real header so perform a reset
                dey
                bne -

                jsr prepareSidHeader

                ldy #$10            ; default song offset
                jsr readHeader
                sta SONG_TO_PLAY    ; set song to play

                jsr calculateExtraPlayerSize
                jsr calculateLocations

                lda SCREEN_LOCATION
                beq noScreen
                and #$f0
                cmp #$d0
                bne +
                ; don't allow screen updates when the screen is located at $Dxxx and therefore the extra player should not be activated
                lda #$00
                sta EXTRA_PLAYER_LOCATION
+
                jsr setupScreen
                jsr writeScreenLabels

                jsr songlengths.displayCurSongLength

noScreen        jsr copyPlayer
                jsr setPlayerVars

                lda EXTRA_PLAYER_LOCATION
                beq +

                jsr copyExtraPlayer
                jsr relocateExtraPlayer
                jsr setExtraPlayerVars

                lda #$05
                sta songlengths.DEFAULT_SONG_LENGTH

                jsr setupSldb
+               jmp runPlayer

;##################################################

calculateLocations
                ldy #$78            ; get free page base
                jsr readHeader
                beq calcLocBasedOnLoadArea
                cmp #$ff
                beq noAreaPossible
                ldy #$79            ; get free page size
                jsr readHeader
                beq calcLocBasedOnLoadArea
                cmp #$01
                bne calcLocBasedOnFreePages

calcLocBasedOnLoadArea
                jsr memalloc.calcPlayerLocations
                jmp memalloc.calcExtraPlayerLocation

noAreaPossible  lda #$00
                sta EXTRA_PLAYER_LOCATION
                jmp memalloc.calcSmallestPlayerLocation

calcLocBasedOnFreePages
                jsr memalloc.calcPlayerScreenLocForRelocArea
                jmp memalloc.calcExtraPlayerLocForRelocArea

writeScreenLabels
                lda SCREEN_LOCATION
                pha                 ; pulled again at the end of printSidInfo

                ; write header, title, author and released labels
                lda #<screenData1
                ldy #>screenData1
                jsr writeScreenData ; $fe/$ff now points to screenData2

                jsr canReleaseFieldSplit
                bne +
-               jsr nextScreenByte  ; skip the year label (it contains no $00 before its end marker)
                bne -
                beq ++              ; always
+               jsr writeNextScreenData ; write year label
+               jsr writeNextScreenData ; write empty line, system label and SID label

                jsr getSecondSidAddress ; is second SID address defined?
                beq noMoreSids

                lda #1
                jsr writeSidChipCount
                lda #2
                jsr writeSidLabel

                jsr getThirdSidAddress ; is third SID address defined?
                beq noMoreSids

                lda #3
                jsr writeSidLabel
noMoreSids
                ; $fe/$ff points to screenData6
                jsr writeNextScreenData ; write SONG label

                lda #(40 * 24) >> 8
                clc
                adc SCREEN_LOCATION
                sta $f8
                lda #(40 * 24) & $ff
                sta $f7

                jsr writeNextScreenData ; write time bar (screenData7)

                pla
                pha
                sta $ff             ; $ff is now the screen hi-byte, $fe is set by printData

                lda #$fe            ; $fe/$ff are now used to write to screen
                sta screenWriteAddress + 1

                ldy #$16            ; offset title in SID header
                lda #8 + 40 * 3
                jsr printData32     ; write title data to screen

                ldy #$36            ; offset author in SID header
                lda #8 + 40 * 4
                jsr printData32     ; write author data to screen

                jsr canReleaseFieldSplit
                bne splitReleasedField

                ldy #$56            ; offset released in SID header
                lda #8 + 40 * 5
                jsr printData32     ; write released data to screen

                lda #$07            ; system info is printed at line 7
                bne printSystemInfo ; always

; output: YR - offset of the space after the year in the released field or 0 when the field
;         cannot be split, the Z flag is set when the field cannot be split
canReleaseFieldSplit
                ldy #$56            ; offset released in SID header
                jsr readHeader
                cmp #$31            ; starts released field with 1?
                beq +
                cmp #$32            ; starts released field with 2?
                bne cannotSplit
+
                ldy #$5a            ; search for space
                jsr readHeader
                cmp #$20
                beq +
                ldy #$5d
                jsr readHeader
                cmp #$20
                beq +
cannotSplit     ldy #00
+               tya
                rts

splitReleasedField
                tya
                sec
                sbc #$56
                pha                 ; length of the year string (4 or 7)

                iny                 ; start index in header of publisher
                eor #$1f            ; size of publisher is 32 - (length of year + 1)
                tax

                lda #8 + 40 * 5
                jsr printData       ; write publisher info to screen

                pla
                tax                 ; length of the year string
                ldy #$56            ; start index of year
                lda #8 + 40 * 6
                jsr printData       ; write year info to screen

                lda #$08            ; system info is printed at line 8
printSystemInfo sta CURRENT_LINE
                jsr setCurrentLinePosition
                lda $fe
                clc
                adc #16             ; system info starts at column 16
                ldx $ff
                ldy #OFFSET_SYSTEM_SCREEN_LOCATION
                jsr setVariableWord
                jmp printSidInfo

                .include 'sidcommon.asm'

player          .binclude 'player/player.asm'
extraPlayer     .binclude 'player/advanced/advancedplayer.asm'
extraPlayerEnd
relocator       .binclude 'relocator.asm'
memalloc        .binclude 'memalloc.asm'
detection       .binclude 'detectionwrapper.asm'
sidFx           .binclude 'sidfx.asm'
songlengths     .binclude 'songlengths.asm'

                .enc 'screen'
screenData1     .text '*** THE ULTIMATE C-64 SID PLAYER 3.0 ***'
                .byte $ff, $40, 40  ; line
                .byte $ff, $20, 40  ; empty line

                .text 'TITLE :'
                .byte $ff, $20, 33

                .text 'AUTHOR:'
                .byte $ff, $20, 33

                .text 'REL.BY:'
                .byte $ff, $20, 33
                .byte $00 ;end

; the blocks below are written in sequence with writeNextScreenData, so keep this order
screenData2     .text 'YEAR  :'
                .byte $ff, $20, 33
                .byte $00 ;end

screenData3     .byte $ff, $20, 40  ; empty line

                .text 'SYSTEM: $D400 :'
                .byte $ff, $20, 25

screenData5     .text 'NEEDS : $D400 :'
                .byte $ff, $20, 25
                .byte $00 ;end

screenData6     .byte $ff, $20, 40  ; empty line

                .text 'SONG  :'
                .byte $ff, $20, 33
                .byte $00 ;end

screenData7     .byte $ff, $62, 40  ; time bar
                .byte $00 ;end

zpAddressesUsed .null ZERO_PAGE_ADDRESSES_MAIN, relocator.ZERO_PAGE_ADDRESSES_RELOC, memalloc.ZERO_PAGE_ADDRESSES_MEMALLOC
