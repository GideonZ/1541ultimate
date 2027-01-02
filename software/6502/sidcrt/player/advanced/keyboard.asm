;-----------------------------------------------------------------------
; FILE keyboard.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Routines for handling key presses for changing song, fast forward
;   and for returning to Ultimate menu.
;
;   The following keys are supported:
;     <- for fast forward
;     1-0 for selecting sub tune 1 to 10
;     + and - for increasing/decreasing the song selection
;     cursor right and cursor left (shift + cursor right) work like + and -
;     home for restarting the tune
;     runstop for going back to Ultimate menu
;     space for pausing/resuming playback
;     S for toggling the screen on/off
;
; Use 64tass version 1.53.1515 or higher to assemble the code
;-----------------------------------------------------------------------

                ; The cursor key is checked before the row scan, since a shift key stops the scan
                ; before it gets to row 1. Its state is kept in currentKey + 0, the row scan
                ; doesn't use that entry.
handleKeyboard  lda #$fe            ; row 1
                sta $dc00
                lda $dc01
                and #$04            ; AC = 0: cursor right key pressed
                cmp currentKey
                sta currentKey
                beq scanRows        ; key not changed
                ora pauseTune
                bne scanRows        ; key released or the tune is paused
                lda #$bd            ; row 2 and 7, for the left and right shift key
                sta $dc00
                lda $dc01
                and #$90
                eor #$90
                cmp #$01            ; C = 0: cursor right, C = 1: cursor left
                jmp changeSong

scanRows        ldx #7
                ldy #$7f            ; row 8
-               sty $dc00
                lda $dc01
                cmp #$ff
                bne keyPressed
                sta currentKey,x
                tya
                ror                 ; C = 1, select the previous row
                tay
                dex
                bne -               ; row 1 (x = 0) is not scanned, its cursor key is checked above

.if INCLUDE_UCI==1
                lda runStopPressed  ; check if runstop key is pressed and released
                beq +
                stx runStopPressed  ; XR = 0
                jmp gotoUltimateMenu
+
.fi
fastForward     stx @w $0000        ; XR = 0: no key pressed, stop fast forward. XR = 7: <- key pressed
skipKeyCheck    rts

keyPressed      cmp currentKey,x
                beq skipKeyCheck    ; key not released
                sta currentKey,x

                cpx #$07
                bcc checkS          ; row 2 - 7

                ; row 8: runstop, <-, space, 1 and 2
.if INCLUDE_UCI==1
                cmp #$7f            ; check if runstop key is pressed
                bne +
                stx runStopPressed  ; XR = 7
+
.fi
                ldy cantPause
                bne checkFastFwd

                cmp #$ef            ; check if space key is pressed
                bne checkFastFwd

                ; pauseMode bit 7: the firmware mutes the tune in the mixer (UCI), otherwise
                ; the volume of the SIDs is turned off. Bit 6: mute the FM OPL chip.
                lda pauseTune       ; 0: pause, $1f: resume
.if INCLUDE_UCI==1
                bit pauseMode
                bmi +
.fi
                ldx #$18            ; toggle volume off
                jsr storeSids
+               eor #$1f
                sta pauseTune
pause           sta @w $0000
.if INCLUDE_UCI==1
                bit pauseMode
                bpl +
                ldy #UCI_CMD_PAUSE_TUNE
                jsr uciCommand      ; AC = pauseTune: not zero pauses, zero resumes
+
.fi
                ; The FM OPL chip has no volume register and its registers can't be read:
                ; set the total level of all operators to the most attenuation. On resume
                ; they stay silent until the tune sets them again.
                bit pauseMode
                bvc skipKeyCheck
                lda pauseTune
                beq skipKeyCheck    ; resume
                ldx #$55            ; the total level registers, $40-$55
-               stx $df40
                lda #$3f
                sta $df50
                jsr skipKeyCheck    ; the chip needs 23 us after a data write
                dex
                cpx #$3f
                bne -
                rts

checkFastFwd    cmp #$fd            ; check if <- key is pressed
                beq fastForward     ; XR = 7
                ldx #$00            ; keys 1 and 2 are handled as row 0, so they select tune 1 and 2

checkS          and #$7f            ; ignore the key in bit 7
                cpx #$01
                bne checkKeys
                cmp #$5f            ; check for S and shift-S key
                bne checkKeys
                lda $d011           ; toggle screen on/off
                eor #$10
                sta $d011
keyDone         rts

                ; keys 1 - 0 are in bit 0 and bit 3 of row 0 (1, 2) and row 2 - 5,
                ; + and - are in bit 0 and bit 3 of row 6, home is in bit 3 of row 7
checkKeys       ldy pauseTune
                bne keyDone
                cmp #$77            ; check for key in bit 3
                beq +               ; C = 1
                cmp #$7e            ; check for key in bit 0
                bne keyDone
                clc
+               txa
                rol                 ; AC = row * 2 + bit 3 key, C = 0
                cmp #10
                bcs plusMinus       ; row 6 and 7

                tay                 ; YR = tune
                sbc maxSong         ; C = 0 when tune <= maxSong
                bcc setCurrentSong
                rts

plusMinus       cmp #12             ; AC = 10: +, 11: -, 12: pound, 13: home
                beq keyDone         ; the pound key is not handled
                bcs restartSong     ; home key
                lsr                 ; C = 0: + key, C = 1: - key
changeSong      ldy currentSong
                bcc plusKey
                bne +               ; - key
                ldy maxSong         ; select last song when at first song
                iny
+               dey
                bcs setCurrentSong  ; C = 1

plusKey         cpy maxSong
                bcc +
                ldy #$ff            ; select first song when at last song
+               iny
setCurrentSong  sty currentSong
restartSong     jmp selectSubTune

.if INCLUDE_UCI==1
gotoUltimateMenu
                lda $dffd ; Identification register
                cmp #$c9
                bne noUCI

                ; Check if the UCI is busy
                lda $dffc ; Status register
                and #$30  ; State bits
                bne busyUCI ; Temporarily unavailable

                ldy #$05  ; Command Freeze, AC = 0: parameter, ignored

; Send command YR with parameter AC to the Control Target of the UCI, without reply
uciCommand      ldx #$84  ; Control Target (Target #4 without reply)
                stx $dffd ; Command pipe
                sty $dffd ; Command pipe
                sta $dffd ; Command pipe
                ldx #$01  ; New Command!
                stx $dffc ; Control register

                ; Now wait patiently
-               lda $dffc
                and #$30  ; Status bits
                bne -
                rts

noUCI           inc $d020
                rts
busyUCI         inc $d021
                rts
.fi
                .section data
currentKey      .byte 0, 0, 0, 0, 0, 0, 0, 0
.if INCLUDE_UCI==1
runStopPressed  .byte 0
.fi
                .send data
