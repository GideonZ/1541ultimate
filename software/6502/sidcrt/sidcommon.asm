;-----------------------------------------------------------------------
; FILE sidcommon.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Common routines and data used by the SID and MUS cartridges.
;-----------------------------------------------------------------------

; CONSTANTS
INCLUDE_RUNSTOP = 1

SID_MODE = $aa
DMA_MODE = $ab

OFFSET_SYSTEM_SCREEN_LOCATION = $ec       ; location at screen + $0300 -> $03ec
OFFSET_SONG_SCREEN_LOCATION = $ee         ; location at screen + $0300 -> $03ee

SYSTEM_SCREEN_LOCATION = $b4
SONG_SCREEN_LOCATION = $b5

; ZERO PAGE ADDRESSES
CURRENT_LINE = $a0
CANT_PAUSE = $a0

DD00_VALUE = $a3
D018_VALUE = $a4

EXTRA_PLAYER_SIZE = $b6                   ; size of the advanced player (including song lengths data)
EXTRA_PLAYER_LOCATION = $b7               ; hi-byte of the advanced player address
PLAYER_LOCATION = $b8                     ; hi-byte of the player address
CHARROM_LOCATION = $b9                    ; hi-byte of the character ROM address where value $10 is the default CHARROM

TEMP = $bc
SID_MODEL = $48
C64_CLOCK = $49
SIDFX_DETECTED = $4a

SID_HEADER_LO = $fa                       ; lo-byte of sid header address
SID_HEADER_HI = $fb                       ; hi-byte of sid header address
SONG_TO_PLAY = $fc                        ; song to play where value 0 is song 1 and $ff is song 256
SCREEN_LOCATION = $fd                     ; hi-byte of screen location

ZERO_PAGE_ADDRESSES_MAIN = [
    CURRENT_LINE,
    DD00_VALUE,
    D018_VALUE,
    $a5, $a6, $a7, $a8, $a9,

    EXTRA_PLAYER_SIZE,
    EXTRA_PLAYER_LOCATION,
    PLAYER_LOCATION,
    CHARROM_LOCATION,
    TEMP,
    SID_MODEL,
    C64_CLOCK,
    SIDFX_DETECTED,

    $f7, $f8,

    SID_HEADER_LO,
    SID_HEADER_HI,
    SONG_TO_PLAY,
    SCREEN_LOCATION,
    $fe
]

cleanupMemory   ldy #$7f            ; clean SID header
                lda #$00
-               sta (SID_HEADER_LO),y
                dey
                bpl -

                lda #$20
                sta $ff

                lda #<cleanUpRoutine
                ldx #>cleanUpRoutine
                ldy #cleanUpRoutineEnd - cleanUpRoutine
runAt0100       jsr copyTo0100
                jmp $0100

copyTo0100      sta $aa
                stx $ab
-               lda ($aa),y
                sta $0100,y
                dey
                bpl -
                rts

cleanUpRoutine
                .logical $0100
                ldx #$00
                ldy #$00
-               lda zpAddressesUsed,x
                beq +
                sta zeroPageWrite + 1
zeroPageWrite   sty $00
                inx
                bne -               ; always, the list is shorter than 256 entries
+               rts
                .here
cleanUpRoutineEnd

; The extra player occupies its code and variables up to the song length table, followed by
; the table itself with two bytes per song. setupSldb writes ((songs - 1) & $ff) + 1 entries,
; so the size in pages is (songLength + 2 + ((songs - 1) & $ff) * 2 + 255) >> 8.
EXTRA_PLAYER_ROUNDED_SIZE = extraPlayer.songLength + 2 + 255

calculateExtraPlayerSize
                ldy #$0e            ; get number of songs (lo-byte)
                jsr readHeader
                ldx #>EXTRA_PLAYER_ROUNDED_SIZE
                sec
                sbc #$01
                asl                 ; (songs - 1) * 2
                bcc +
                inx
                clc
+               adc #<EXTRA_PLAYER_ROUNDED_SIZE
                bcc +
                inx
+               stx EXTRA_PLAYER_SIZE
                rts

; input: AC - SID address, YR - offset of the volume address field in the extra player header
writeSidVolAddr pha
                asl
                asl
                asl
                asl
                ora #$18
                jsr setExtraPlayerValue
                pla
                lsr
                lsr
                lsr
                lsr
                ora #$d0
                jmp writeNextAddress

getScreenLocationLastHi
                lda SCREEN_LOCATION
                clc
                adc #$03
                rts

getVariableByte jsr setScreenLocPointer
                jmp readScreen

writeAtPlayerLocation
                clc
                adc PLAYER_LOCATION
writeNextAddress
                iny
                jmp writeAddress

; Copy a variable word to the location that a field of the extra player points to.
; input: YR - offset of the variable word, XR - offset of the field in the extra player header
setExtraPlayerWordFromVar
                stx $a6
                jsr getVariableByte ; lo-byte
                tax
                iny
                jsr readScreen      ; hi-byte
                pha
                txa
                ldy $a6
                jsr setExtraPlayerValue
                pla
                jmp writeNextAddress

setScreenLocPointer
                lda #$00
                sta $b0
                jsr getScreenLocationLastHi
                sta $b1
                rts

setVariableByte pha
                jsr setScreenLocPointer
                pla
                jmp writeScreen

setVariableWord jsr setVariableByte
                txa
                iny
                jmp writeScreen

isPlayZero      jsr getPlayLo
                bne +
                jsr getPlayHi
+               rts

; Write a value to the location that a header field of the (extra) player points to.
; The location is relative to relocator.BASE_PAGE.
; input: AC - value, YR - offset of the field in the player / extra player header
; output: AC preserved (flags reflect AC), XR clobbered, YR = 0 and $aa/$ab point to the
;         location so that writeNextAddress can write the following bytes
setExtraPlayerValue
                ldx extraPlayer + 1,y   ; hi-byte of the location offset
                pha
                lda extraPlayer,y       ; lo-byte of the location offset
                jmp setValueAtAX

setPlayerValue  ldx player + 1,y        ; hi-byte of the location offset
                pha
                lda player,y            ; lo-byte of the location offset
setValueAtAX    sta $aa
                txa
                clc
                adc relocator.BASE_PAGE
                sta $ab
                pla
                ldy #$00
                jmp writeAddress

isRsid          ldy #$00
                jsr readHeader
                cmp #'R'            ; check if RSID file
                bne +
                iny
+               tya
                cmp #$01
                rts

isBasic         ldy #$77
                jsr readHeader
                and #$02            ; is BASIC tune?
                lsr
                cmp #$01
                rts

setSpeedFlags   ldy #player.offSpeed1 - player
                jsr setPlayerValue
                ldy #player.offSpeed2 - player
                jsr setPlayerValue
                ldy #player.offSpeed3 - player
                jmp setPlayerValue

copyPlayer      lda #>player
                sta $ab
                lda #<player
                sta $aa

                ldx #$02      ; size player in blocks of $0100
                ldy PLAYER_LOCATION
                lda player.headerSize
copyPlayerLoop  clc
                adc $aa
                sta $aa
                bcc +
                inc $ab
+
                sty $ad

                ldy #$00
                sty $ac
-               lda ($aa),y
                sta ($ac),y
                iny
                bne -
                inc $ab
                inc $ad
                dex
                bne -
                rts

copyExtraPlayer lda #>extraPlayer
                sta $ab
                lda #<extraPlayer
                sta $aa

                ldx #EXTRA_PLAYER_ROUNDED_SIZE / 256    ; code and variables in blocks of $0100, fits in EXTRA_PLAYER_SIZE
                ldy EXTRA_PLAYER_LOCATION
                lda extraPlayer.headerSize
                jmp copyPlayerLoop

prepareSidHeader
                ; Get real load address
                ldy #$08            ; get load address
                jsr readHeader
                bne +
                iny
                jsr readHeader
                bne +               ; is load address zero?

                ; if load address is zero then overwrite with other load address
                ldy #$06            ; get header length
                jsr readHeader
                tax
                tay
                jsr readHeader      ; get load address low at offset $7c
                ldy #$08            ; set load address low
                sta (SID_HEADER_LO),y
                inx
                txa
                tay
                jsr readHeader      ; get load address high at offset $7d
                ldy #$09            ; set load address high
                sta (SID_HEADER_LO),y
+
                jsr getInitLo
                bne +
                jsr getInitHi
                bne +               ; is init address zero?

                ; init address is zero therefore overwrite it with load address
                ldy #$08            ; get load address low
                jsr readHeader
                ldy #$0a            ; set init address low
                sta (SID_HEADER_LO),y
                dey                 ; get load address high
                jsr readHeader
                ldy #$0b            ; set init address high
                sta (SID_HEADER_LO),y
+
                ; check if init is same as play, then ignore play address
                jsr getPlayLo
                sta $aa
                jsr getInitLo
                cmp $aa             ; compare with init low
                bne +
                jsr getPlayHi
                sta $aa
                jsr getInitHi
                cmp $aa             ; compare with init high
                bne +

                ; clear play address
                ldy #$0c
                lda #$00
                sta (SID_HEADER_LO),y
                iny
                sta (SID_HEADER_LO),y
+               rts

runPlayer       lda PLAYER_LOCATION     ; save it, cleanupMemory clears it
                pha

                jsr cleanupMemory

                lda #<runRoutine
                ldx #>runRoutine
                ldy #runRoutineEnd - runRoutine
                jsr copyTo0100

                pla
                sta $ab
                lda #$00
                sta $aa             ; $aa/$ab points to the player
                jmp $0100

copyChars       lda CHARROM_LOCATION
                sta $ff           ; charset destination address
                cmp #$10
                beq dontCopyChar

                lda #<CharROMCopy
                ldx #>CharROMCopy
                ldy #CharROMCopyEnd - CharROMCopy
                jsr copyTo0100

                lda #$d0
                sta $f8

                ldy #$00
                sty $fe
                sty $f7

copyChrLoop     jsr $0100
                iny
                bne copyChrLoop
                inc $ff
                inc $f8
                lda $f8
                cmp #$d4
                bne copyChrLoop
dontCopyChar    rts

getSecondSidAddress
                ldy #$7a
                jmp readHeader

getThirdSidAddress
                ldy #$7b
                jmp readHeader

printNumOfSongs lda SONG_TO_PLAY
                jsr extraPlayer.codeStart + extraPlayer.math.convertNumToDecDigit

                jsr writeSongNumber

                inc $fe
                lda #$2f
                ldy #$00
                jsr screenWrite
                inc $fe
                inc $fe

                ldy #$0e
                jsr readHeader
                sec
                sbc #$01

                jsr extraPlayer.codeStart + extraPlayer.math.convertNumToDecDigit

writeSongNumber stx $aa
                sty $ab

                ldy #$00
                jsr skipZeroDigit
                lda $aa
                jsr skipZeroDigit
                lda $ab
                jmp writeSongDigit

skipZeroDigit   cmp #'0'
                beq +
writeSongDigit  jsr screenWrite
                inc $fe
+               rts

; speed flag of tune 32 is also used for tunes 33 - 256
; (old implementation is not supported since current SID collections don't have them anymore)
; input: AC - song number to calculate the speed flag for
; output: AC - speed flag (0 or 1)
calcSpeedFlag   cmp #32             ; check if less than 32
                bcc +
                lda #32 - 1         ; select song 32
+               tay
                and #$07            ; bit number within the speed flag byte
                tax
                tya

                lsr
                lsr
                lsr                 ; byte number 0-3, counted from the least significant byte
                eor #$03
                clc
                adc #$12            ; speed flags are stored big-endian at header offset $12-$15
                tay
                jsr readHeader
-               lsr                 ; shift the selected bit into carry
                dex
                bpl -
                lda #$00
                rol
                rts

; input is high address for which the correct bank should be calculated
getBankInit     ldy #$7f  ;get load end address high
                jmp getBank
getBankPlay     ldy #$0d  ;get play address

getBank         and #$f0
                cmp #$d0
                bne isBankKernal

                lda #$34
                rts

isBankKernal    cmp #$e0
                beq bankKernal
                bcc isBankBasic

bankKernal      lda #$35
                rts

isBankBasic     jsr readHeader
                cmp #$a0
                beq bankBasic
                bcs bankBasic
                cpy #$7f            ; a load end page of $00 is the end at $10000 stored in 16 bits
                bne bankDefault
                cmp #$00
                beq bankBasic

bankDefault     lda #$37
                rts

bankBasic       jsr isRsid
                beq bankDefault
                lda #$36
                rts

getInitLo       ldy #$0a            ; get init address lo-byte (note that SID header is converted to little endian here)
                jmp readHeader

getInitHi       ldy #$0b            ; get init address hi-byte (note that SID header is converted to little endian here)
                jmp readHeader

getPlayLo       ldy #$0c            ; get play address lo-byte (note that SID header is converted to little endian here)
                jmp readHeader

getPlayHi       ldy #$0d            ; get play address hi-byte (note that SID header is converted to little endian here)
                jmp readHeader

; input: AC - lo-byte of the screen location ($ff holds the hi-byte), YR - offset in the SID header,
;        XR - max length (printData32 uses 32)
printData32     ldx #32
printData       sta $fe
                lda SID_HEADER_LO
                sta $ac

                tya
                clc
                adc SID_HEADER_LO
                sta SID_HEADER_LO

                ldy #$00
fillData        jsr readHeader
                beq stopPrintData

                cmp #'_'
                beq underscoreChar
                cmp #$9f            ; Y with diaeresis (Windows-1252)
                beq accentY
                cmp #$c0
                bcc defaultChar
                cmp #$ff            ; y with diaeresis, the table entry for $1f is the sharp s at $df
                beq accentY

                sty $a5             ; save screen index
                and #$1f            ; fold $c0-$df and $e0-$ff onto one table
                tay
                lda accentScreen,y
                ldy $a5
writeToScreen   jsr screenWrite

                iny
                dex
                bne fillData
stopPrintData
                lda $ac
                sta SID_HEADER_LO
                rts

defaultChar     and #$7f            ; $80-$bf -> $00-$3f
                cmp #$40
                bcc writeToScreen
                and #$1f            ; $40-$7f -> $00-$1f
                bpl writeToScreen
underscoreChar  lda #$64
                bpl writeToScreen
accentY         lda #$19
                bpl writeToScreen

CharROMCopy     lda $01
                pha
                lda #$33
                sta $01
                lda ($f7),y
                pha
                lda #$34
                sta $01
                pla
                sta ($fe),y
                pla
                sta $01
                rts
CharROMCopyEnd

screenWriteBegin
                .logical $0100
screenWrite     pha
                lda $01
                sta screenBankTemp
                lda #$34
                sta $01
                pla
screenWriteAddress
                sta ($f7),y
                pha
                lda screenBankTemp
                sta $01
                pla
                rts
screenBankTemp
                .here
screenWriteEnd

readMem
                .logical $0180
readHeader      jsr saveBank
                lda (SID_HEADER_LO),y
                jmp restoreBank

readScreen      jsr saveBank
                lda ($b0),y
                jmp restoreBank

writeScreen     pha
                jsr saveBank
                pla
                sta ($b0),y
                jmp restoreBank

; readAddress / writeAddress: read / write a byte at (relocator.START_LO),y with I/O and ROM banked out
readAddress     jsr saveBank
                lda (relocator.START_LO),y
                jmp restoreBank

writeAddress    pha
                jsr saveBank
                pla
                sta (relocator.START_LO),y
                jmp restoreBank

saveBank        lda $01
                sta bankValue
                lda #$34
                sta $01
                rts

restoreBank     pha
                lda bankValue
                sta $01
                pla
                rts
bankValue
                .here
readMemEnd

runRoutine      lda #$40
                sta $dfff           ; turn off cartridge
                jmp ($00aa)
runRoutineEnd

turnOffCart     lda #$40
                sta $dfff           ; turn off cartridge
                rts

; Write screen data to the screen at $f7/$f8. The data is terminated by $00, the sequence
; $ff, char, count writes count times char (count 0 means 256).
; input: AC/YR - lo/hi-byte of the screen data
; output: $fe/$ff points behind the terminating $00, so that writeNextScreenData continues
;         with the data that follows
writeScreenData sta $fe
                sty $ff
writeNextScreenData
                ldx #$01            ; a normal character is written once
                jsr nextScreenByte
                beq endScreenWrite
                cmp #$ff
                bne +
                jsr nextScreenByte  ; character to repeat
                pha
                jsr nextScreenByte  ; repeat count
                tax
                pla
+               ldy #$00
-               jsr screenWrite     ; write to screen
                inc $f7
                bne +
                inc $f8
+               dex
                bne -
                beq writeNextScreenData ; always
endScreenWrite  rts

; output: AC - next byte of the screen data at $fe/$ff (flags reflect AC), $fe/$ff is incremented
nextScreenByte  ldy #$00
                lda ($fe),y
                inc $fe
                bne +
                inc $ff
+               tay
                rts

; output: $fe/$ff - screen address of the start of CURRENT_LINE (0-24), XR = 0
setCurrentLinePosition
                lda CURRENT_LINE
                asl
                asl
                adc CURRENT_LINE    ; line * 5, carry is clear
                sta $fe
                lda #$00
                ldx #$03
-               asl $fe             ; line * 40
                rol
                dex
                bne -
                adc SCREEN_LOCATION ; carry is clear
                sta $ff
                rts

; Write a SID label followed by the SID number.
; input: AC - SID number (1-3)
writeSidLabel   pha
                lda #<screenData5
                ldy #>screenData5
                jsr writeScreenData
                pla

; Write '#' and the SID number at column 4 and 5 of the line above $f7/$f8.
; input: AC - SID number (1-3)
writeSidChipCount
                ora #'0'
                pha
                dec $f8             ; $f7/$f8 - $0100 + $dc = $f7/$f8 - 36
                lda #'#'
                ldy #$100 - 36
                sta ($f7),y
                iny
                pla
                sta ($f7),y
                inc $f8
                rts

; input: AC - SID model from the header flags in bits 1-0 (ignored for the system info),
;        XR - 0 for the system info, 1-3 for SID 1-3, $fe/$ff - start of the screen line
printSingleSidInfo
                and #$03
                sta $a7             ; SID model from the header
                cpx #$02            ; print the SID address for the second and third SID
                bcc +

                txa
                adc #$7a - 2 - 1    ; carry is set: header offset $7a / $7b holds the address of SID 2 / 3
                tay
                jsr readHeader
                ldy #10             ; column of the SID address
                jsr printHex
+
                txa                 ; check if system info needs to be printed
                beq systemInfo

                ldy #$04            ; check version
                jsr readHeader
                cmp #$01
                bne +
                lda #$00            ; version 1 has no flags: unknown model and clock
                sta $a7
                beq ++              ; always
+               ldy #$77
                jsr readHeader
+               lsr
                lsr
                and #$03
                ora #LBL_CLOCK      ; clock label: unknown, PAL, NTSC or PAL / NTSC
                sta $a6
                lda $a7             ; model label: unknown, 6581, 8580 or 6581 / 8580
                bpl printLabels     ; always

systemInfo      lda C64_CLOCK
                and #$03
                cmp #$01            ; carry is set when NTSC
                lda #LBL_CLOCK + 1  ; PAL or NTSC label
                adc #$00
                sta $a6

                lda #$02            ; 8580 (0) -> 2, 6581 (1) -> 1, unknown (2) -> 0
                sec
                sbc SID_MODEL
                bcs printLabels
                lda #$00            ; unknown model

; input: AC - index of the model label, $a6 - index of the clock label
printLabels     pha
                jsr setCurrentLinePosition
                lda #16             ; column of the SID model
                jsr addToScreenPos
                pla
                jsr writeLabel

                iny                 ; skip a space
                tya
                jsr addToScreenPos
                lda $a6
                jsr writeLabel

                inc CURRENT_LINE
                jmp setCurrentLinePosition

; input: AC - value to add to the screen position at $fe/$ff
addToScreenPos  clc
                adc $fe
                sta $fe
                bcc +
                inc $ff
+               rts

; input: AC - index of the label in labelOffsets
; output: YR - length of the label
writeLabel      tax
                lda #<labels
                clc
                adc labelOffsets,x
                sta $aa
                lda #>labels
                adc #$00
                sta $ab

writeString     ldy #$00
-               lda ($aa),y
                beq +
                jsr $0100           ; write to screen
                iny
                bne -
+               rts

; input: AC - value, YR - column
printHex        pha
                lsr
                lsr
                lsr
                lsr
                jsr printHexNibble
                pla
                and #$0f
printHexNibble
                cmp #$0a
                bcc +
                clc
                adc #+'A' - '0' - 10 - $40
+               adc #'0'
                sta ($fe),y
                iny
                rts

setupScreen     jsr copyChars

                lda CHARROM_LOCATION
                lsr
                lsr
                and #$0e
                ora #$01
                sta D018_VALUE

                lda SCREEN_LOCATION
                asl
                asl
                and #$f0
                ora D018_VALUE
                sta D018_VALUE

                lda SCREEN_LOCATION
                rol
                rol
                rol
                eor #$ff
                and #$03
                ora #$94
                sta DD00_VALUE

                lda #<screenWriteBegin
                ldx #>screenWriteBegin
                ldy #screenWriteEnd - screenWriteBegin
                jsr copyTo0100

                ; clear screen ($03e8 bytes) from the end to the start
                ldy #$00
                sty $f7
                jsr getScreenLocationLastHi
                sta $f8
                ldy #$e8            ; clear $0300-$03e7 first, then 3 full pages
                ldx #$04
                lda #$20
-               dey
                jsr screenWrite
                cpy #$00
                bne -
                dec $f8
                dex
                bne -
                inc $f8             ; $f7/$f8 is now screen address
                rts

printSidInfo    jsr setCurrentLinePosition

                jsr detection.detectSystem
                sta C64_CLOCK
                sty SID_MODEL
                stx SIDFX_DETECTED

                ldx #$00            ; 0 indicates that system info is presented
                jsr printSingleSidInfo

                ldy #$77
                jsr readHeader
                lsr
                lsr
                lsr
                lsr
                sta TEMP
                ldx #$01            ; first SID
                jsr printSingleSidInfo

                jsr getSecondSidAddress ; is second SID address defined?
                beq noMoreSids2

                ldy #$77
                jsr readHeader
                rol
                rol
                rol
                and #$03            ; bits 7-6 of the flags, the model of the second SID
                bne +
                lda TEMP            ; unknown SID model for second SID so use the info of first SID
+               ldx #$02            ; second SID
                jsr printSingleSidInfo

                jsr getThirdSidAddress ; is third SID address defined?
                beq noMoreSids2

                ldy #$76
                jsr readHeader
                and #$03            ; bits 9-8 of the flags, the model of the third SID
                bne +
                lda TEMP            ; unknown SID model for third SID so use the info of first SID
+               ldx #$03            ; third SID
                jsr printSingleSidInfo
noMoreSids2
                ; print number of songs
                inc CURRENT_LINE
                jsr setCurrentLinePosition
                lda #8              ; column of the song number
                jsr addToScreenPos
                ldx $ff
                ldy #OFFSET_SONG_SCREEN_LOCATION
                jsr setVariableWord

                ; set sprite pointer
                jsr getScreenLocationLastHi
                asl
                asl
                ora #$02            ; since we want to have the sprite pointing at offset $0380 we can set bit 1  ($80 shr 6)

                ldy #$f8
                jsr writeScreen     ; screen address is already at SCREEN_LOCATION + $0300

                jsr printNumOfSongs
                pla
                rts

; Player header fields whose location must be known by the extra player, as pairs of
; offset of the field in the extra player header and offset of the field in the player header.
extraPlayerLinks
                .byte extraPlayer.songNumSet - extraPlayer, player.offSongNr - player
                .byte extraPlayer.playerLoopLoc - extraPlayer, player.offPlayLoop - player
                .byte extraPlayer.epCallLoc - extraPlayer, player.offExtraPlay1 - player
                .byte extraPlayer.fastFwd - extraPlayer, player.offFastForw - player
                .byte extraPlayer.pauseKey - extraPlayer, player.offPause - player
                .byte extraPlayer.hdrSpeedFlag1 - extraPlayer, player.offSpeed1 - player
                .byte extraPlayer.hdrSpeedFlag2 - extraPlayer, player.offSpeed2 - player
                .byte extraPlayer.hdrSpeedFlag3 - extraPlayer, player.offSpeed3 - player
extraPlayerLinksEnd

; Must be called directly after relocateExtraPlayer, which leaves relocator.BASE_PAGE
; set to EXTRA_PLAYER_LOCATION.
setExtraPlayerVars
                jsr getScreenLocationLastHi
                ldy #extraPlayer.clockLoc - extraPlayer
                jsr setExtraPlayerValue
                ldy #extraPlayer.songLenLoc1 - extraPlayer
                jsr setExtraPlayerValue
                ldy #extraPlayer.songLenLoc2 - extraPlayer
                jsr setExtraPlayerValue

                ldy #OFFSET_SONG_SCREEN_LOCATION
                ldx #extraPlayer.songNumLoc - extraPlayer
                jsr setExtraPlayerWordFromVar

                ldy #OFFSET_SYSTEM_SCREEN_LOCATION
                ldx #extraPlayer.sidModelLoc - extraPlayer
                jsr setExtraPlayerWordFromVar

                ldy #OFFSET_SYSTEM_SCREEN_LOCATION
                ldx #extraPlayer.c64ModelLoc - extraPlayer
                jsr setExtraPlayerWordFromVar

                lda #$80
                ldy #extraPlayer.spriteLoc - extraPlayer
                jsr setExtraPlayerValue
                jsr getScreenLocationLastHi
                jsr writeNextAddress

                ; store the locations of the player fields in the extra player
                ldx #extraPlayerLinksEnd - extraPlayerLinks - 2
-               txa
                pha
                ldy extraPlayerLinks + 1,x
                lda player + 1,y
                pha                 ; hi-byte of the location offset in the player
                lda player,y        ; lo-byte of the location offset in the player
                ldy extraPlayerLinks,x
                jsr setExtraPlayerValue
                pla
                jsr writeAtPlayerLocation
                pla
                tax
                dex
                dex
                bpl -

                lda CANT_PAUSE
                bne +
                jsr isRsid
+               ldy #extraPlayer.cantPauseLoc - extraPlayer     ; can't pause tune when it's an RSID tune or when play address is zero
                jsr setExtraPlayerValue

                jsr getSecondSidAddress
                beq +
                ldy #extraPlayer.sid2Vol - extraPlayer
                jsr writeSidVolAddr

+               jsr getThirdSidAddress
                beq +
                ldy #extraPlayer.sid3Vol - extraPlayer
                jsr writeSidVolAddr

+               ldy #$15            ; push speed flag bytes at header offset $15-$12, byte 4 ($12) ends on top
-               jsr readHeader
                pha
                dey
                cpy #$12 - 1
                bne -
                pla
                ldy #extraPlayer.hdrSpeedFlags - extraPlayer
                jsr setExtraPlayerValue
                ldx #$03
-               pla
                jsr writeNextAddress
                dex
                bne -

                lda #<player.playerMain
                ldy #extraPlayer.playerLoc - extraPlayer
                jsr setExtraPlayerValue
                lda PLAYER_LOCATION
                jsr writeNextAddress

                jsr getClockFlag
                ldy #extraPlayer.c64ModelFlag - extraPlayer
                jsr setExtraPlayerValue

                lda SIDFX_DETECTED
                ldy #extraPlayer.sidFxFound - extraPlayer
                jsr setExtraPlayerValue

                lda SID_MODEL
                ldy #extraPlayer.sidModelFound - extraPlayer
                jsr setExtraPlayerValue

                lda SONG_TO_PLAY
                ldy #extraPlayer.songNum - extraPlayer
                jmp setExtraPlayerValue

setupSldb       ldy #$0e            ; get number of songs
                jsr readHeader
                sec
                sbc #$01
                ldy #extraPlayer.maxSongLoc - extraPlayer
                jsr setExtraPlayerValue

                tax                 ; XR = number of songs

                lda extraPlayer.songLenData
                sta $aa
                lda extraPlayer.songLenData + 1
                clc
                adc relocator.BASE_PAGE
                sta $ab

                jmp songlengths.loadSongLengths

; output: AC - 1 when the SID header specifies NTSC, 0 for PAL, PAL / NTSC or an unknown clock
getClockFlag    ldy #$77
                jsr readHeader
                lsr
                lsr
                and #$03
                tax
                and #$01
                bne +               ; when PAL flag is set then always return 0 (therefore jump to lsr)
                txa
+               lsr                 ; value is 1 for NTSC, otherwise 0 for PAL / UNKNOWN clock. If PAL is set then value is always 0.
                rts

relocateExtraPlayer
                lda EXTRA_PLAYER_LOCATION
                sta relocator.START_HI
                lda #$00
                sta relocator.START_LO
                lda extraPlayer.codeSize
                sta relocator.END_LO
                lda extraPlayer.codeSize + 1
                clc
                adc relocator.START_HI
                sta relocator.END_HI
                jmp relocator.relocateCode

; Byte offsets of relocation words in the player header (patched last to first).
playerRelocFields
                .byte player.offReloc1 - player, player.offCiaLU1 - player, player.offCiaLU2 - player
                .byte player.offCiaFix - player, player.offCiaFix1 - player, player.offCiaFix2 - player
                .byte player.offHiIrq - player, player.offHiBrk - player, player.offHiAdvInit - player
playerRelocFieldsEnd

setPlayerVars   lda PLAYER_LOCATION
                sta relocator.BASE_PAGE

                lda SONG_TO_PLAY
                ldy #player.offSongNr - player
                jsr setPlayerValue
                ldy #player.offBasSongNr - player
                jsr setPlayerValue

                ; handle init address
                jsr getInitHi
                pha
                jsr getInitLo
                ldy #player.offInit - player
                jsr setPlayerValue
                pla
                jsr writeNextAddress

                ; handle play address
                jsr getPlayHi
                pha
                jsr getPlayLo
                ldy #player.offPlay - player
                jsr setPlayerValue
                pla
                jsr writeNextAddress

                ldx #playerRelocFieldsEnd - playerRelocFields - 1   ; relocByte preserves X
-               ldy playerRelocFields,x
                lda player + 1,y
                pha
                lda player,y
                tay
                pla
                jsr relocator.relocByte
                dex
                bpl -

                lda relocator.BASE_PAGE
                ldy #player.offBasicEnd - player
                jsr setPlayerValue
                ldy #player.offHiPlayer - player
                jsr setPlayerValue

                jsr isRsid
                ldy #player.offRsid - player
                jsr setPlayerValue
                beq +
                jsr setSpeedFlags   ; set all speed flags to 1
+
                jsr isBasic
                ldy #player.offBasic - player
                jsr setPlayerValue
                beq noBasic

                ; it's a BASIC tune so jump to $A7AE
                lda #$ae
                ldy #player.offInit - player
                jsr setPlayerValue
                lda #$a7
                jsr writeNextAddress

noBasic         ldy #$7e            ; read lo-byte of load end address
                jsr readHeader
                ldy #player.offLoEnd - player
                jsr setPlayerValue

                ldy #$7f            ; read hi-byte of load end address
                jsr readHeader
                ldy #player.offhiEnd - player
                jsr setPlayerValue

                jsr getInitHi
                jsr getBankInit
                ldy #player.offInitBank - player
                jsr setPlayerValue

                jsr getPlayHi
                jsr getBankPlay
                ldy #player.offPlayBank - player
                jsr setPlayerValue

                jsr isPlayZero
                bne playNotZero

                ; play address is zero
                lda #$01
                ldy #player.offPlayNull1 - player
                jsr setPlayerValue
                ldy #player.offPlayNull2 - player
                jsr setPlayerValue

                lda #$ea            ; NOP
                ldy #player.offInitAfter - player
                jsr setPlayerValue
                jsr writeNextAddress ; write another NOP
                bne continueInitPlayer  ; always, AC is non-zero

playNotZero     lda #$85            ; STA $01
                ldy #player.offInitAfter - player
                jsr setPlayerValue
                lda #$01
                jsr writeNextAddress

continueInitPlayer
                lda D018_VALUE
                ldy #player.offD018 - player
                jsr setPlayerValue

                lda DD00_VALUE
                ldy #player.offDD00 - player
                jsr setPlayerValue

                jsr getClockFlag
                ldy #player.offClock - player
                jsr setPlayerValue

                lda C64_CLOCK
                ldy #player.offPalNtsc - player
                jsr setPlayerValue

                lda #$00
                sta CANT_PAUSE

                ; speed flags
                lda SONG_TO_PLAY    ; read current song
                jsr calcSpeedFlag
                jsr setSpeedFlags
                bne noExtraPlayWithFF   ; do not use extra player when speed flag is 1

                lda EXTRA_PLAYER_LOCATION
                beq noExtraPlayer

enableExtraPlayerCalls
                jsr isPlayZero
                beq noExtraPlayWithFF

                ldy #player.offExtraPlay1 - player
                jsr writeExtraPlayerJsr

extraPlayForFF  ldy #player.offExtraPlay2 - player
                jsr writeExtraPlayerJsr

                lda #$4c            ; JMP
                ldy #player.offExtraPlay3 - player
                jsr setPlayerValue
                lda #<extraPlayer.initMain      ; lo-byte of extra player init routine
                .cerror <extraPlayer.initMain == 0, "the lo-byte of extraPlayer.initMain must not be zero"
                bne writeExtraPlayerHi          ; always

writeExtraPlayerJsr
                lda #$20            ; JSR
                jsr setPlayerValue
                lda #$00            ; lo-byte of extra player
writeExtraPlayerHi
                jsr writeNextAddress
                lda EXTRA_PLAYER_LOCATION
                jmp writeNextAddress

noExtraPlayWithFF
                jsr isPlayZero
                bne +

                lda #$01
                sta CANT_PAUSE      ; can't pause tune when play address is zero since it runs in its own IRQ

+               lda EXTRA_PLAYER_LOCATION
                beq noExtraPlayer

                jsr isBasic         ; when BASIC tune then always play song in an endless loop and don't allow subtune changes via keyboard
                beq playInLoop

                lda SCREEN_LOCATION ; read screen hi-byte
                and #$f0
                cmp #$d0            ; when screen is located at $Dxxx then don't allow extra player since screen cannot be updated
                beq playInLoop

                ; remove loop so that extra player is called for subtune selection via keyboard
                lda #$60
                ldy #player.offPlayLoop - player
                jsr setPlayerValue

playInLoop      ldy #player.offExtraPlay1 - player
                jsr writeNops
                bne extraPlayForFF  ; always, AC is non-zero

noExtraPlayer   ldy #player.offExtraPlay1 - player
                jsr writeNops
                ldy #player.offExtraPlay2 - player
writeNops       lda #$ea            ; NOP
                jsr setPlayerValue
                jsr writeNextAddress
                jmp writeNextAddress

                .enc 'screen'
; labels sharing their tails with other labels
labels
PALNTSCLbl      .text '/ PAL / NTSC', 0
NTSCLbl         = PALNTSCLbl + 6
UnknownLbl      .text '/ UNKNOWN', 0
SUnknownLbl     = UnknownLbl + 2
S65818580Lbl    .text '6581 / 8580', 0
S8580Lbl        = S65818580Lbl + 7
PALLbl          .text '/ PAL', 0
S6581Lbl        .text '6581', 0
                .cerror * - labels > 256, "labels must not exceed 256 bytes"

LBL_CLOCK = 4
labelOffsets    .byte SUnknownLbl - labels, S6581Lbl - labels, S8580Lbl - labels, S65818580Lbl - labels
                .byte UnknownLbl - labels, PALLbl - labels, NTSCLbl - labels, PALNTSCLbl - labels

                ; Replacement of accented characters (Windows-1252), indexed by the low five
                ; bits so upper and lower case share one entry:
                ;
                ;   $c0-$cf  ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏ   $e0-$ef  àáâãäåæçèéêëìíîï  ->  AAAAAAACEEEEIIII
                ;   $d0-$df  ÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞß   $f0-$fe  ðñòóôõö÷øùúûüýþ   ->  DNOOOOOXOUUUUYPB
                ;   $9f Ÿ and $ff ÿ -> Y (handled in printData)
accentScreen    .text 'AAAAAAACEEEEIIII'    ; $c0-$cf / $e0-$ef
                .text 'DNOOOOOXOUUUUYPB'    ; $d0-$df / $f0-$ff (except $ff)
                .enc 'none'

SIDMagic        .text 'SID'

                ;examples special characters:
                ; /HVSC/C64Music/MUSICIANS/W/Walt/Maelkeboetten.sid (Mæclkebøtten)
                ; /HVSC/C64Music/MUSICIANS/A/Ass_It/Lasst_Uns_Froh.sid (Laßt Uns Froh)
                ; /HVSC/C64Music/GAMES/A-F/Captain_Blood.sid (by François Lionet)
                ; /HVSC/C64Music/MUSICIANS/D/Da_Blondie/Brain_Damage.sid (by Attila Szõke)
                ; etc.
