;-----------------------------------------------------------------------
; FILE player.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   This is the SID player which is built-in the Ultimate devices. The
;   player is also used by externals players, such as ACID64, to play SID
;   tunes via the socket interface.
;
; Use 64tass version 1.53.1515 or higher to assemble the code
;-----------------------------------------------------------------------

headerSize      .word headerEnd - headerSize
offSongNr       .word songNr + 1        ; offset of the song to be played
offBasSongNr    .word basicSongNr + 1   ; offset of the song to be played when it is a BASIC tune
offInit         .word initAddress + 1   ; offset of address of init routine
offPlay         .word playAddress + 1   ; offset of address of play routine

offInitBank     .word initBank + 1      ; offset of value of address $0001 to be set before init call
offInitAfter    .word initBankAfter     ; offset of instruction to be nopped out when play address is zero
offPlayBank     .word playBank + 1      ; offset of value of address $0001 to be set before play call

offD018         .word d018Val + 1       ; offset of value of address $D018 to be set
offDD00         .word dd00Val + 1       ; offset of value of address $DD00 to be set
offSpeed1       .word speedFlag + 1     ; offset of value for speedFlag for the current sub tune
offSpeed2       .word speedFlag2 + 1    ; offset of value for speedFlag for the current sub tune
offSpeed3       .word speedFlag3 + 1    ; offset of value for speedFlag for the current sub tune

offPlayNull1    .word playIsNull + 1    ; offset of value to indicate the play address is null
offPlayNull2    .word playIsNull2 + 1   ; offset of value to indicate the play address is null
offClock        .word clock + 1         ; offset of value for the clock setting: 0 = PAL, 1 = NTSC

offHiBrk        .word hiBrk + 1         ; hi byte of location player for BRK handling routine
offHiIrq        .word hiIrq + 1         ; hi byte of location player for IRQ handling routine

offRsid         .word rsidTune + 1      ; offset of flag indicating the SID type (PSID / RSID)
offBasic        .word basicTune + 1     ; offset of flag indicating if the tune is a BASIC tune

offLoEnd        .word loEndAddress + 1  ; offset of lo byte of end address of SID file (required for BASIC tunes)
offhiEnd        .word hiEndAddress + 1  ; offset of hi byte of end address of SID file (required for BASIC tunes)

offCiaFix       .word ciaFixSet + 2     ; offset of hi byte of address to set byte to fix CIA/IRQ setting

offReloc1       .word reloc1 + 2        ; offset of hi byte of jmp instruction which should be relocated

offCiaLU1       .word ciaLookup1 + 2    ; offset of hi byte of CIA lookup table
offCiaLU2       .word ciaLookup2 + 2    ; offset of hi byte of CIA lookup table

offBasicEnd     .word basicEnd + 1      ; offset of hi byte of player location when BASIC ends
offHiPlayer     .word hiPlayer + 2      ; offset of hi byte of player

offCiaFix1      .word ciaSpeedFix1 + 2  ; offset of hi byte of code to fix CIA speed
offCiaFix2      .word ciaSpeedFix2 + 2  ; offset of hi byte of code to fix CIA speed

offPrgFile      .word prgFile + 1       ; offset of flag indicating if the tune is a PRG file

offExtraPlay1   .word extraPlayer + 0   ; offset of JSR instruction for calling extra player (NOP out when there is no extra player)
offExtraPlay2   .word extraPlayer2 + 0  ; offset of JSR instruction for calling extra player (NOP out when there is no extra player)
offExtraPlay3   .word extraPlayer3 + 0  ; offset of JSR instruction for calling extra player (NOP out when there is no extra player)
offAdvInit      .word advInitCall + 0   ; offset of JSR instruction for calling advanced initialization routines like system detection, SIDFX detection, etc. (ignored by default)
offHiAdvInit    .word hiAdvInit + 2     ; offset of hi byte of advanced initialization routines

offPlayLoop     .word playerLoop + 0    ; offset of player loop which can be disabled to write $60

offFastForw     .word fastForward + 1   ; offset of flag indicating the player should fast forward the tune (0 = normal, other value is fast forward)
offPause        .word pauseKey + 1      ; offset of flag indicating the player should pause the tune (0 = play, other value is pause)

offNumLines     .word numOfLines + 1    ; offset of value of the number of line where the colors should be set for

offPalNtsc      .word palNtsc + 1       ; offset of value to indicate if it is a PAL or NTSC machine (0 and 4 is PAL, 1 and 2 is NTSC)
headerEnd
                .logical $0000
hiAdvInit       jsr advInit
extraPlayer3    bit @w $0003            ; call to extra player init routine (if installed in memory)

playerMain
hiPlayer        jsr player
playerLoop      clc
                bcc *

player          sei
                ldx #$00
                stx $d020
                stx $d021
                stx $aa             ; $aa/$ab pointed to the player when it was started, clear it
                stx $ab

                ldy #$50
-               lda #$01            ; first line is white
                sta $d800 - 1,y
                txa                 ; line with sprite for timebar is black
                sta $db70 - 1,y
                lda #$0f            ; 2nd, 3rd, 2nd last and last line are light grey; since YR counts
                sta $d828 - 1,y     ; down, this overwrites the white written to the 2nd line and the
                sta $db98 - 1,y     ; black written to the 2nd last line
                dey
                bne -

                lda #$48            ; $ae/$af is cleared (PSID) or set to the end address (RSID) later
                sta $ae
                lda #$db
                sta $af

numOfLines      ldx #20             ; write screen colors for 21 lines
-               ldy #$27
                lda #$0f
-               sta ($ae),y
                cpy #$06
                bne +
                lda #$07            ; labels are yellow
+               dey
                bpl -

                lda $ae
                sbc #$27
                sta $ae
                bcs +
                dec $af
+               dex
                bne --

                lda #$1b
                sta $d011

d018Val         lda #$00
                sta $d018
dd00Val         lda #$00
                sta $dd00
                lda #$c8
                sta $d016

                lda #$ea
                sta $0328           ; disable runstop/restore

                lda #$f7
                sta $d1
                lda #$03
                sta $d2             ; set screen line address to offset $03F7 to avoid blinking cursor on screen for some tunes

rsidTune        lda #$00
                beq psidTune
                cli                 ; for RSID clear interrupt before init is called. Needed for tunes like /MUSICIANS/P/PVCF/Centric_end_sequence.sid

loEndAddress    lda #$00
hiEndAddress    ldx #$00
                ldy #$06
-               sta @w $2d - 2,y    ; set $2d/$2e, $2f/$30 and $31/$32 to the end address
                stx $2e - 2,y
                dey
                dey
                bne -
                sta $ae
                stx $af

basicTune       lda #$00
                beq +
                ; it's a BASIC tune

basicSongNr     lda #$00
                ldy #$02
-               sta $030c,y         ; set song to play in accumulator, x-register and y-register of BASIC
                dey
                bpl -

                lda $0803
                sta $39
                lda $0804
                sta $3a

prgFile         lda #$00
                bne +

                lda #<playerLoop
                sta $0300
basicEnd        lda #$00
                sta $0301
+
reloc1          jmp playerStart     ; skip psid init since it is an RSID tune

psidTune
                ; clear zero page
                ldx #$fe
                ; AC is already zero
-               sta $01,x
                dex
                bne -

                lda #<irqbrk
                sta $0316
hiBrk           lda #>irqbrk
                sta $0317

; speedflag  machine clock  sid clock  timer
;         1            PAL        PAL  PAL60
;         1            PAL       NTSC  PAL60
;         0            PAL        PAL  PAL50
;         0            PAL       NTSC  PAL60
;         1           NTSC        PAL  NTSC60
;         1           NTSC       NTSC  NTSC60
;         0           NTSC        PAL  NTSC50
;         0           NTSC       NTSC  NTSC60
; to summarize:
; Speed flag is set, then always default timer to 60Hz PAL / NTSC
; only play on 50Hz PAL / NTSC when SID clock is PAL and speedflag is not set

palNtsc         lda #$00            ; PAL or NTSC machine (0 or 4 for PAL, 1 or 2 for NTSC), index of the 60Hz timer value
speedFlag       ldx #$00            ; speed flag set on PAL machine. 0 = not set, 1 = set
                bne speed60Hz
                ; speed flag not set
clock           ldy #$00            ; clock flag PAL on PAL machine. 0 = PAL, 1 = NTSC
                bne speed60Hz
                eor #$07            ; play on 50Hz, index of the 50Hz timer value
speed60Hz       tax
ciaLookup1      lda @w ciaValuesLo,x
                sta $dc04
ciaSpeedFix1    sta @w loSpeed + 1
ciaLookup2      lda @w ciaValuesHi,x
                sta $dc05
ciaSpeedFix2    sta @w hiSpeed + 1

playIsNull      lda #$00
                beq installIrq

speedFlag2      ldx #$00
                bne enableCia
                stx $dc0e
                stx $d012
                inx
                stx $d01a
                lda #$7f
                sta $dc0d
                lda $dc0d
                dex
                beq endIrqInit

installIrq      ldy #<irqciaFFFE
                lda #<irqcia0314
hiIrq           ldx #>irqcia0314
installIrqVec   sta $0314
                stx $0315
                sty $fffe
                stx $ffff

                ldx #$01
enableCia       stx $dc0e           ; start Timer A, continuous
                lda #$81            ; enable CIA A, Timer A
                sta $dc0d
endIrqInit

ciaFixSet       stx @w ciaFix + 1

playerStart
                ; reset SID: silence it, set and clear the test bit, then clear all registers
                ldy #$13
resetSidLoop    tya
                tax                 ; X = highest register to write
                and #$04
                asl                 ; A = $08 when Y = $14..$17, otherwise $00
-               sta $d400,x
                dex
                bpl -
-               bit $d011           ; wait for next frame
                bpl -
-               bit $d011
                bmi -
                iny
                cpy #$1c
                bne resetSidLoop

                lda #$0f
                sta $d418

initBank        lda #$00
                sta $01

songNr          lda #$00
                tax
                tay
initAddress     jsr $0000           ; call init routine of player

                ; Don't set bank when play address is zero
                lda #$37
initBankAfter   sta $01

                ; fix enable CIA/VBI when init routine changes this (needed for some tunes from Deenen/JT)
playIsNull2     lda #$00
                bne +
ciaFix          lda #$00
                sta $dc0e
                eor #$01
                sta $d01a
                lda $dc0d
                inc $d019
+               cli
brkRts          rts

.page
irqciaFFFE      pha
                txa
                pha
                tya
                pha

irqcia0314
.endp
pauseKey        lda #$00
                bne extraPlayer

                lda $01
                pha
playBank        lda #$00
                sta $01
playAddress     jsr $0000
                pla
                sta $01

fastForward     lda #$00
                beq +
                inc $d020
extraPlayer2    jsr $0000           ; call to extra player for e.g. clock and sub tune selection
                clc
                bcc irqcia0314
+               sta $d020

extraPlayer     jsr $0000           ; call to extra player for e.g. clock and sub tune selection

speedFlag3      lda #$00
                bne +

; some tunes like /DEMOS/G-L/In_the_South_African.sid and /DEMOS/G-L/In_This_Moment.sid are changing $dc04/05 for no reason
loSpeed         lda #$00            ; force palSpeed / ntscSpeed depending on $02a6 value and speed flag
                sta $dc04
hiSpeed         lda #$00
                sta $dc05
+
                inc $d019
                lda $dc0d
endIrq          pla                 ; restore YR, XR and AC
                tay
                pla
                tax
                pla
                rti

irqbrk          tsx                 ; interpret BRK as RTS: let the RTI of endIrq return to an RTS, which then
                lda #<brkRts        ; returns to the caller with AC, XR, YR and the processor status register
                sta $0105,x         ; restored. Replace the return address of the BRK (lo-byte)
                lda $0317           ; hi-byte of irqbrk, which is in the same page as brkRts
                sta $0106,x         ; replace the return address of the BRK (hi-byte)
                bne endIrq          ; always, the player is never located in the zero page
                .cerror >brkRts != >irqbrk, "brkRts must be in the same page as irqbrk"

; CIA timer values, indexed by the PAL / NTSC value for 60Hz and by the PAL / NTSC value XOR 7 for 50Hz
ciaValues       = ($3ffb,           ; 0: PAL 60Hz (312 * 63 * 50 / 60 - 1)
                   $42c6,           ; 1: NTSC 60Hz (NTSC speed (263 * 65 - 1))
                   $417f,           ; 2: OLD NTSC 60Hz (NTSC speed (262 * 64 - 1))
                   $4f37,           ; 3: PAL DREAN 50Hz (312 * 65 - 1)
                   $4203,           ; 4: PAL DREAN 60Hz (312 * 65 * 50 / 60 - 1)
                   $4e98,           ; 5: OLD NTSC 50Hz (PAL speed (262 * 64 * 60 / 50 - 1))
                   $5021,           ; 6: NTSC 50Hz (PAL speed (263 * 65 * 60 / 50 - 1))
                   $4cc7)           ; 7: PAL 50Hz (312 * 63 - 1)
ciaValuesLo     .byte <ciaValues
ciaValuesHi     .byte >ciaValues

advInit         sei
                lda #$35
                sta $01
advInitCall     bit @w $0000
                lda #$37
                sta $01
                rts

.here
