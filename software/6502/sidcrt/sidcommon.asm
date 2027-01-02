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
INCLUDE_UCI = 1

SID_MODE = $aa
DMA_MODE = $ab

OFFSET_MODEL_SCREEN_LOCATION = $ea        ; location at screen + $0300 -> $03ea
OFFSET_SYSTEM_SCREEN_LOCATION = $ec       ; location at screen + $0300 -> $03ec
OFFSET_SONG_SCREEN_LOCATION = $ee         ; location at screen + $0300 -> $03ee

; Information from the firmware about the SID chips that play the tune
SID_INFO_VERSION = $b200                  ; 1 when the information is present
SID_INFO_COUNT = $b201                    ; number of SIDs of the tune
SID_INFO_PAUSE = $b202                    ; how the firmware mutes the tune in the mixer during a pause:
                                          ; PAUSE_MIXER, with PAUSE_FM_CHIP when that includes the FM
                                          ; OPL sound of the tune
SID_INFO_ADDRESSES = $b210                ; address of each SID, e.g. $42 for $D420
SID_INFO_CHIPS = $b220                    ; index of the chip that plays each SID
SID_INFO_RECORDS = $b230                  ; a 16 byte record per chip: the name in upper case ASCII,
                                          ; terminated by $00. An empty name: detect the SID model.
SID_NAME_LENGTH = 13

; The SIDs of the tune in RAM, collected by collectSids
MAX_SIDS = extraPlayer.MAX_SIDS
SIDS_ADDRESS = $0140                      ; address of each SID
SIDS_CHIP = $0150                         ; per SID: index of the record of the chip that plays it,
                                          ; or $80 + label index of the detected SID model
SID_COUNT = SIDS_ADDRESS + MAX_SIDS       ; number of SIDs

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

; Set the base addresses of SID 2 and up in the extra player, which resets and mutes all
; SIDs with them. The SIDs that the tune doesn't have are at $d400.
setSidBases     ldy #extraPlayer.sidBases - extraPlayer
                jsr setExtraPlayerValue ; $aa/$ab now point to the base address of SID 2, YR = 0
                ldx #$01
-               lda SIDS_ADDRESS,x
                asl
                asl
                asl
                asl
                jsr writeAddress    ; lo-byte
                iny
                lda SIDS_ADDRESS,x
                lsr
                lsr
                lsr
                lsr
                ora #$d0
                jsr writeAddress    ; hi-byte
                iny
                iny                 ; the next STA instruction
                inx
                cpx #MAX_SIDS
                bne -
                rts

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
                ; the firmware sets the load address at $08, also when the file has it in
                ; front of the C64 data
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

; Reset all SIDs of the tune: silence them, set and clear the test bit, then clear all
; registers. Afterwards the volume is turned on, for tunes that don't set it.
resetSids       ldy #$13
resetSidStep    sty $a7             ; highest register to write
                ldx #MAX_SIDS - 1   ; the SIDs that the tune doesn't have are at $d400
resetSid        jsr setSidPointer
                ldy $a7
                tya
                and #$04
                asl                 ; A = $08 when Y = $14..$17, otherwise $00
-               sta ($a5),y
                dey
                bpl -
                dex
                bpl resetSid
-               bit $d011           ; wait for next frame
                bpl -
-               bit $d011
                bmi -
                ldy $a7
                iny
                cpy #$1c
                bne resetSidStep

                ldx #MAX_SIDS - 1
-               jsr setSidPointer
                lda #$0f            ; volume on
                ldy #$18
                sta ($a5),y
                dex
                bpl -
                rts

; output: $a5/$a6 - base address of SID XR
setSidPointer   lda SIDS_ADDRESS,x
                asl
                asl
                asl
                asl
                sta $a5
                lda SIDS_ADDRESS,x
                lsr
                lsr
                lsr
                lsr
                ora #$d0
                sta $a6
                rts

runPlayer       lda EXTRA_PLAYER_LOCATION
                bne +               ; the extra player resets the SIDs itself
                jsr resetSids
+               lda PLAYER_LOCATION     ; save it, cleanupMemory clears it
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

; Start a line of the SID info: write the label at column 0 and move $fe/$ff to column 8.
; input: AC - index of the label in labelOffsets
startInfoLine   pha
                jsr setCurrentLinePosition
                pla
                jsr writeLabel
                lda #8

; input: AC - value to add to the screen position at $fe/$ff
addToScreenPos  clc
                adc $fe
                sta $fe
                bcc +
                inc $ff
+               rts

; Write a label followed by a space and move $fe/$ff behind it.
; input: AC - index of the label in labelOffsets
writeLabelSpace jsr writeLabel
                iny
                tya
                bne addToScreenPos  ; always

; Store the screen position at $fe/$ff in a variable for the extra player.
; input: YR - offset of the variable
setScreenPosVariable
                lda $fe
                ldx $ff
                jmp setVariableWord

; output: AC - SID model label index (0 = unknown, 1 = 6581, 2 = 8580)
; input: AC - detected SID model (0 = 8580, 1 = 6581, 2 = unknown)
modelLabel      sta TEMP
                lda #$02
                sec
                sbc TEMP
                bcs +
                lda #$00            ; unknown model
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

; input: AC - value, YR - column, $fe/$ff - start of the screen line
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
writeScreenChar jsr screenWrite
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

; Print the SYSTEM, NEEDS and USES lines of the SID info, followed by the SONG line.
; input: CURRENT_LINE - line of the SYSTEM info
printSidInfo    jsr detection.detectSystem
                sta C64_CLOCK
                sty SID_MODEL
                stx SIDFX_DETECTED

                ; SYSTEM: the clock of the C64
                lda #LBL_SYSTEM
                jsr startInfoLine
                ldy #OFFSET_SYSTEM_SCREEN_LOCATION
                jsr setScreenPosVariable
                jsr getScreenLocationLastHi         ; the extra player writes the name and SID model of SID 1
                tax                                 ; behind the visible screen, unless printUses moves it to
                                                    ; the detected SID 1
                lda #$e8
                ldy #OFFSET_MODEL_SCREEN_LOCATION
                jsr setVariableWord
                lda C64_CLOCK
                and #$03
                cmp #$01            ; carry is set when NTSC
                lda #LBL_CLOCK + 1  ; PAL or NTSC label
                adc #$00
                jsr writeLabel
                inc CURRENT_LINE

                jsr printNeeds
                inc CURRENT_LINE    ; empty line above the USES table
                jsr detectSids
                jsr printUses

                ; SONG: the song number
                inc CURRENT_LINE
                lda #LBL_SONG
                jsr startInfoLine
                ldy #OFFSET_SONG_SCREEN_LOCATION
                jsr setScreenPosVariable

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

; NEEDS: the clock and the SID models that the tune needs, separated by a vertical line. The
; model is shown once when all SIDs need the same model, otherwise the model of each SID is
; shown (an unknown model as ????). FM follows, after another vertical line, when the tune also
; needs the FM OPL chip.
printNeeds      lda #LBL_NEEDS
                jsr startInfoLine
                ldy #$04
                jsr readHeader      ; version
                lsr
                beq +               ; version 1 has no flags: unknown clock and model
                ldy #$77
                jsr readHeader
+               sta TEMP            ; flags
                lsr
                lsr
                and #$03
                ora #LBL_CLOCK      ; clock label: unknown, PAL, NTSC or PAL / NTSC
                jsr writeLabelSpace
                lda #LBL_SEPARATOR  ; separates the clock from the SID models
                jsr writeLabelSpace

                lda TEMP
                lsr
                lsr
                lsr
                lsr
                and #$03            ; model label of SID 1: unknown, 6581, 8580 or 6581 / 8580
                sta $a5
                sta $a6             ; an unknown model of SID 2 or 3 is the model of SID 1
                sta $a7
                ldx #$01            ; number of SIDs
                jsr getSecondSidAddress
                beq modelsRead
                inx
                lda TEMP
                rol
                rol
                rol
                and #$03            ; bits 7-6 of the flags, the model of SID 2
                beq +
                sta $a6
+               jsr getThirdSidAddress
                beq modelsRead
                inx
                ldy #$76
                jsr readHeader
                and #$03            ; bits 9-8 of the flags, the model of SID 3
                beq modelsRead
                sta $a7
modelsRead      lda $a5
                cmp $a6
                bne showModels
                cmp $a7
                bne showModels
                ldx #$01            ; all SIDs need the same model
                tay
                bne showModels
                lda #LBL_SID        ; unknown model
                jsr writeLabelSpace
                lda #LBL_UNKNOWN
                jsr writeLabelSpace
                jmp needsDone

showModels      stx TEMP            ; number of models to show
                lda #$00
                sta $a8
-               ldx $a8
                lda $a5,x
                jsr writeLabelSpace
                inc $a8
                lda $a8
                cmp TEMP
                bne -
needsDone       jsr isFmTune
                beq +
                lda #LBL_SEPARATOR  ; separates the FM OPL chip from the SID models
                jsr writeLabelSpace
                lda #LBL_FM
                jsr writeLabel
+               inc CURRENT_LINE
                rts

; Collect the address of each SID and the chip that plays it in SIDS_ADDRESS and SIDS_CHIP,
; from the information of the firmware, or from the SID header without it.
collectSids     ldx #MAX_SIDS - 1
                lda #$40            ; $d400, for the SIDs that the tune doesn't have
-               sta SIDS_ADDRESS,x
                dex
                bpl -
                lda SID_INFO_VERSION
                cmp #$01
                bne sidsFromHeader
                ldx SID_INFO_COUNT
                beq sidsFromHeader
                cpx #MAX_SIDS + 1
                bcs sidsFromHeader
                stx SID_COUNT
-               lda SID_INFO_ADDRESSES - 1,x
                sta SIDS_ADDRESS - 1,x
                lda SID_INFO_CHIPS - 1,x
                sta SIDS_CHIP - 1,x
                dex
                bne -
                rts

sidsFromHeader  lda #$40            ; SID 1 is at $D400
                sta SIDS_ADDRESS
                ldx #$01
                jsr getSecondSidAddress
                beq +
                sta SIDS_ADDRESS,x
                inx
                jsr getThirdSidAddress
                beq +
                sta SIDS_ADDRESS,x
                inx
+               stx SID_COUNT
                lda #$ff            ; unknown chip
-               sta SIDS_CHIP - 1,x
                dex
                bne -
                rts

; Detect the SID model of the SIDs that play on an unknown chip.
detectSids      ldx #$00
-               stx $a5
                lda SIDS_CHIP,x
                bmi detectSid       ; unknown chip
                asl
                asl
                asl
                asl
                tay
                lda SID_INFO_RECORDS,y
                bne nextDetect      ; the name of the chip is known
detectSid       lda SID_MODEL       ; the SID model at $D400 is already detected
                ldy SIDS_ADDRESS,x
                cpy #$40
                beq +
                tya
                jsr detection.detectSidModelAt
+               jsr modelLabel
                ora #$80
                ldx $a5
                sta SIDS_CHIP,x
nextDetect      ldx $a5
                inx
                cpx SID_COUNT
                bne -
                rts

; USES: a table of the chips that play the tune, with the SID model and the addresses of
; the SIDs that each chip plays. A detected chip is named MOS when its SID model is 6581 or
; 8580, otherwise SID (an unknown model is shown as ????). The table ends before the
; data of the time bar sprite, which is in the screen memory from row 22.
USES_MODEL_COLUMN = 16
USES_ADDRESS_COLUMN = 22
USES_LAST_LINE = 19     ; followed by an empty line and the SONG line
printUses       lda #LBL_USES
                jsr startInfoLine
                lda #LBL_USES_HEADER
                jsr writeLabel      ; YR = length of the header
                inc CURRENT_LINE
                jsr setCurrentLinePosition  ; preserves YR
                lda #8
                jsr addToScreenPos
-               dey                 ; underline the labels of the header, $aa/$ab point to it
                lda ($aa),y
                cmp #$20            ; space
                beq +
                lda #$63            ; thin horizontal line at the top of the character
+               jsr screenWrite
                tya
                bne -
                inc CURRENT_LINE
                sta $a5             ; SID to show the chip of, AC = 0
usesLoop        ldx $a5
                lda SIDS_CHIP,x
                sta $a9             ; chip
-               dex                 ; skip a chip that is already shown for an earlier SID
                bmi +
                cmp SIDS_CHIP,x
                bne -
                jmp nextChip
+               lda CURRENT_LINE
                cmp #USES_LAST_LINE + 1
                bcc +
                rts                 ; no room for more chips
+               jsr setCurrentLinePosition
                lda #8              ; column of the chip name
                jsr addToScreenPos
                lda $a9
                bpl chipName
                lda $a5
                bne +
                ldy #OFFSET_MODEL_SCREEN_LOCATION   ; the extra player detects the SID model of SID 1
                jsr setScreenPosVariable            ; again, and writes the name and the model
+               lda $a9
                cmp #$81            ; a detected chip with a known model, 6581 or 8580, is a MOS
                lda #LBL_SID        ; chip, otherwise SID
                bcc +
                lda #LBL_MOS
+               jsr writeLabel
                lda #USES_MODEL_COLUMN - 8
                jsr addToScreenPos
                lda $a9
                and #$7f
                jsr writeLabel
                jmp printAddresses

                ; the name of the chip in the record, the SID model after the space is
                ; shown in the model column
chipName        asl
                asl
                asl
                asl
                tax
                ldy #$00
-               lda SID_INFO_RECORDS,x
                beq printAddresses
                cmp #$20            ; space
                bne +
                cpy #USES_MODEL_COLUMN - 8
                bcs +               ; the name is too long, write the space
                ldy #USES_MODEL_COLUMN - 8
                bne ++              ; always
+               and #$3f            ; upper case ASCII to screen code
                jsr writeScreenChar
+               inx
                txa
                and #$0f
                cmp #SID_NAME_LENGTH
                bne -

printAddresses  lda $a5
                sta $a7             ; SID to check
                lda #USES_ADDRESS_COLUMN
                sta $a6
addressLoop     ldx $a7
                lda SIDS_CHIP,x
                cmp $a9
                bne nextAddress
                lda $a6
                cmp #USES_ADDRESS_COLUMN + 3 * 6    ; three addresses per line
                bcc +
                inc CURRENT_LINE
                ldx CURRENT_LINE
                cpx #USES_LAST_LINE + 1
                bcs usesDone        ; no room for more addresses
                lda #USES_ADDRESS_COLUMN
                clc
+               tay
                adc #6
                sta $a6
                jsr setCurrentLinePosition  ; preserves YR
                lda #'$'
                jsr writeScreenChar
                lda #'D' - $40      ; screen code
                jsr writeScreenChar
                ldx $a7
                lda SIDS_ADDRESS,x
                jsr printHex
                lda #'0'
                jsr writeScreenChar
nextAddress     inc $a7
                lda $a7
                cmp SID_COUNT
                bne addressLoop
                inc CURRENT_LINE
nextChip        inc $a5
                lda $a5
                cmp SID_COUNT
                beq usesDone
                jmp usesLoop
usesDone        rts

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

                ldy #OFFSET_MODEL_SCREEN_LOCATION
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

                jsr getPauseMode
                ldy #extraPlayer.pauseModeLoc - extraPlayer
                jsr setExtraPlayerValue

                jsr setSidBases

                ldy #$15            ; push speed flag bytes at header offset $15-$12, byte 4 ($12) ends on top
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

; How the extra player mutes the tune during a pause.
; output: AC - PAUSE_MIXER when the firmware mutes it in the mixer, PAUSE_FM_CHIP when the
;         tune uses the FM OPL chip (SID file format V5 flags bit 11) and the mixer doesn't
;         mute its sound
getPauseMode    jsr isFmTune
                beq +               ; AC = 0
                lda #extraPlayer.PAUSE_FM_CHIP
+               ldy SID_INFO_VERSION
                dey
                bne +               ; no information from the firmware
                eor SID_INFO_PAUSE  ; the firmware sets PAUSE_FM_CHIP only for such a tune
+               rts

; Does the tune also play on the FM OPL chip at $DF00-$DFFF (SID file format V5 flags bit 11)?
; output: ZF - clear when it does, otherwise set with AC = 0
isFmTune        ldy #$04
                jsr readHeader      ; version, converted to little endian
                cmp #$05
                bne +
                ldy #$76
                jsr readHeader
                and #$08            ; flags bit 11, in the high byte of the flags
                rts
+               lda #$00
                rts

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

; The RESTORE key does nothing while the tune has the KERNAL banked out, when the CPU takes the NMI
; vector from the RAM at $FFFA: it points to an RTI in the RAM at $FFFC, which the CPU never takes
; the reset vector from (a reset banks the KERNAL in). A write goes to that RAM, whatever $01 is.
; With the KERNAL banked in, its own NMI routine returns. Not when the tune loads over $FFFA-$FFFC:
; a load range that ends after $FFFA, from $FFFB up to $10000 (stored as $0000). A tune that sets
; its own vector in init replaces it.
setNmiVector    ldy #$7f
                jsr readHeader      ; hi-byte of the end of the load range, which is exclusive
                beq +               ; $10000
                cmp #$ff
                bne setNmiRti
                dey
                jsr readHeader
                cmp #$fb
                bcs +
setNmiRti       lda #$40            ; RTI
                sta $fffc
                lda #$fc
                sta $fffa
                lda #$ff
                sta $fffb
+               rts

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

                jsr setNmiVector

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
PALNTSCLbl      .text 'PAL / NTSC', 0
NTSCLbl         = PALNTSCLbl + 6
S65818580Lbl    .text '6581 / 8580', 0
S8580Lbl        = S65818580Lbl + 7
ClockUnknownLbl .text 'CLOCK UNKNOWN', 0
UnknownLbl      = ClockUnknownLbl + 6
QuestionLbl     .text '????', 0
PALLbl          .text 'PAL', 0
S6581Lbl        .text '6581', 0
SIDLbl          .text 'SID', 0
MOSLbl          .text 'MOS', 0
FMLbl           .text 'FM', 0
SeparatorLbl    .byte $5d, 0        ; vertical line
UsesHeaderLbl   .text 'CHIP    MODEL ADDRESSES', 0
SystemLbl       .text 'SYSTEM:', 0
NeedsLbl        .text 'NEEDS :', 0
UsesLbl         .text 'USES  :', 0
SongLbl         .text 'SONG  :', 0
                .cerror * - labels > 256, "labels must not exceed 256 bytes"

LBL_CLOCK = 4
LBL_SYSTEM = 8
LBL_NEEDS = 9
LBL_USES = 10
LBL_SONG = 11
LBL_SID = 12
LBL_UNKNOWN = 13
LBL_SEPARATOR = 14
LBL_USES_HEADER = 15
LBL_MOS = 16
LBL_FM = 17
labelOffsets    .byte QuestionLbl - labels, S6581Lbl - labels, S8580Lbl - labels, S65818580Lbl - labels
                .byte ClockUnknownLbl - labels, PALLbl - labels, NTSCLbl - labels, PALNTSCLbl - labels
                .byte SystemLbl - labels, NeedsLbl - labels, UsesLbl - labels, SongLbl - labels
                .byte SIDLbl - labels, UnknownLbl - labels, SeparatorLbl - labels, UsesHeaderLbl - labels
                .byte MOSLbl - labels, FMLbl - labels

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
