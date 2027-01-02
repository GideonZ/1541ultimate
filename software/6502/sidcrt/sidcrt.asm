;-----------------------------------------------------------------------
; Ultimate SID Player V3.0 - Sidplayer for the Ultimate hardware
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
;  The load address at $08 must be set, also when the SID file has it in front
;  of the C64 data. Title, author and released follow each other from $16
;  without terminators, followed by zeros up to $76. The offset of author is
;  at $7c and of released at $7d. Set the load end address of the SID tune
;  at $7e in little endian format.
;
;-----------------------------------------------------------------------

HEADER_AUTHOR = $7c                     ; offset of the author field in the SID header
HEADER_RELEASED = $7d                   ; offset of the released field in the SID header
RELEASED_END = $76                      ; the released field ends at the flags, or at a zero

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
                jsr collectSids     ; also needed without screen, for resetting and muting all SIDs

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
                beq +
                jsr writeNextScreenData ; write year label (screenData2)
+
                lda #(40 * 24) >> 8
                clc
                adc SCREEN_LOCATION
                sta $f8
                lda #(40 * 24) & $ff
                sta $f7

                lda #<screenData7
                ldy #>screenData7
                jsr writeScreenData ; write time bar

                pla
                pha
                sta $ff             ; $ff is now the screen hi-byte, $fe is set by printData

                lda #$fe            ; $fe/$ff are now used to write to screen
                sta screenWriteAddress + 1

                ; The firmware puts title, author and released one after another from $16,
                ; without terminators and followed by zeros up to $76, with the offsets of
                ; author and released at HEADER_AUTHOR and HEADER_RELEASED.
printMetadata   ldy #HEADER_AUTHOR
                jsr readHeader
                tax                 ; the title ends where the author starts
                ldy #$16            ; offset title in SID header
                lda #8 + 40 * 3
                jsr printField      ; write title data to screen

                ldy #HEADER_RELEASED
                jsr readHeader
                tax                 ; the author ends where released starts
                ldy #HEADER_AUTHOR
                jsr readHeader
                tay
                lda #8 + 40 * 4
                jsr printField      ; write author data to screen

                jsr canReleaseFieldSplit
                bne splitReleasedField

                ldy #HEADER_RELEASED
                jsr readHeader
                tay
                ldx #RELEASED_END
                lda #8 + 40 * 5
                jsr printField      ; write released data to screen

                lda #$07            ; system info is printed at line 7
                bne printSystemInfo ; always

; output: YR - offset of the space after the year in the released field or 0 when the field
;         cannot be split, the Z flag is set when the field cannot be split
canReleaseFieldSplit
                ldy #HEADER_RELEASED
                jsr readHeader
                tay
                jsr readHeader
                cmp #$31            ; starts released field with 1?
                beq +
                cmp #$32            ; starts released field with 2?
                bne cannotSplit
+               iny
                iny
                iny
                iny                 ; a space after a year like 1987?
                jsr readHeader
                cmp #$20
                beq +
                iny
                iny
                iny                 ; a space after a year range like 1995-97?
                jsr readHeader
                cmp #$20
                bne cannotSplit
+               cpy #RELEASED_END   ; the space must be in the field
                bcc +
cannotSplit     ldy #00
+               tya
                rts

splitReleasedField
                tya
                pha                 ; the year ends at the space
                iny                 ; start index in header of publisher
                ldx #RELEASED_END
                lda #8 + 40 * 5
                jsr printField      ; write publisher info to screen

                pla
                tax
                ldy #HEADER_RELEASED
                jsr readHeader
                tay                 ; start index of year
                lda #8 + 40 * 6
                jsr printField      ; write year info to screen

                lda #$08            ; system info is printed at line 8
printSystemInfo sta CURRENT_LINE
                jmp printSidInfo

; Prints a field of the SID header, at most the 32 characters of a line
; input: AC - lo-byte of the screen location ($ff holds the hi-byte), YR - offset of the field
;        in the SID header, XR - offset after the field
printField      stx TEMP
                pha
                tya
                eor #$ff
                sec
                adc TEMP            ; length of the field: XR - YR
                beq emptyField
                cmp #33
                bcc +
                lda #32
+               tax
                pla
                jmp printData

emptyField      pla
                rts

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

; screenData2 is written with writeNextScreenData after screenData1, so keep this order
screenData2     .text 'YEAR  :'
                .byte $ff, $20, 33
                .byte $00 ;end

screenData7     .byte $ff, $62, 40  ; time bar
                .byte $00 ;end

zpAddressesUsed .null ZERO_PAGE_ADDRESSES_MAIN, relocator.ZERO_PAGE_ADDRESSES_RELOC, memalloc.ZERO_PAGE_ADDRESSES_MEMALLOC

; the firmware puts the song lengths behind the code. $A000-$BFFF is the BASIC ROM of the C64
                .cerror * > songlengths.LOCATION_SSL, "cartridge code must not reach the song lengths"
