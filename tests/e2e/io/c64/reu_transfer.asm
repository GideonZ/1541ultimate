; Stimulus for reu_transfer_test.py: time the transfers of a REU and read its
; registers after each.
;
; Eight transfers of 16 bytes between a buffer and the start of the REU, as the
; table at the end lists them. For each, a timer of CIA 2 is started seven
; cycles before the read that follows the command, so $FF less those seven less
; what the timer holds is the number of cycles the transfer took from the CPU.
; The screen is off and interrupts are disabled meanwhile.
;
; For every transfer eight bytes go to the mailbox: the cycles, then status,
; command, C64 address low and high, REU address low, length low and high.
;
; Then the start: the REU takes the timer's low byte as the one byte of a
; transfer, and the CPU reads the same register four cycles after a write that
; stands in for the command. The two differ by three if the REU read in the
; cycle after the command.

REU_STATUS   = $df00
REU_COMMAND  = $df01
REU_C64_LOW  = $df02
REU_C64_HIGH = $df03
REU_REU_LOW  = $df04
REU_REU_MID  = $df05
REU_REU_HIGH = $df06
REU_LEN_LOW  = $df07
REU_LEN_HIGH = $df08
REU_IRQ_MASK = $df09
REU_CONTROL  = $df0a

TIMER_LOW    = $dd04
TIMER_HIGH   = $dd05
TIMER_CTRL   = $dd0e
SCREEN_CTRL  = $d011
SPRITES      = $d015

done         = $c000            ; DONE_MARK once the results below are valid
start_reu    = $c001            ; the timer as the REU read it
start_cpu    = $c002            ; the timer as the CPU read it
scratch      = $c00f            ; written in the place of the command
results      = $c010            ; RESULT_BYTES for each transfer
DONE_MARK    = $a5
RESULT_BYTES = 8

BUFFER       = $c100            ; what goes to the REU and is compared with it
OTHER        = $c200            ; what comes back from it
LENGTH       = 16
OVERHEAD     = 7                ; cycles from the timer's start to its read, without a transfer
NO_CHANGE    = $ff

TO_REU       = $90              ; execute at once, without waiting for $FF00
TO_C64       = $91
SWAP         = $92
VERIFY       = $93

pointer      = $fb
case         = $fd

*=$0801
        .word basic_end, 10
        .null $9e, format("%d", start)
basic_end:
        .word 0

start:
        sei
        lda SCREEN_CTRL
        pha
        and #$ef
        sta SCREEN_CTRL         ; no bad lines
        lda #0
        sta SPRITES
        sta REU_IRQ_MASK
        sta REU_CONTROL
        lda #<results
        sta pointer
        lda #>results
        sta pointer+1
        lda #0
        sta case

next_case:
        ; a frame with the screen off before each transfer
-       bit SCREEN_CTRL
        bpl -
-       bit SCREEN_CTRL
        bmi -

        ldx #LENGTH-1
-       txa
        clc
        adc #1
        sta BUFFER,x
        dex
        bpl -

        ldx case
        ldy first_change,x
        cpy #NO_CHANGE
        beq +
        lda BUFFER,y
        eor #$ff
        sta BUFFER,y
+       ldy second_change,x
        cpy #NO_CHANGE
        beq +
        lda BUFFER,y
        eor #$ff
        sta BUFFER,y
+
        lda #0
        sta REU_C64_LOW
        sta REU_REU_LOW
        sta REU_REU_MID
        sta REU_REU_HIGH
        sta REU_LEN_HIGH
        lda c64_page,x
        sta REU_C64_HIGH
        lda #LENGTH
        sta REU_LEN_LOW
        lda command,x
        sta the_command+1
        lda REU_STATUS          ; reading it clears it

        lda #$ff
        sta TIMER_LOW
        sta TIMER_HIGH
        lda #%00010001          ; load and start
        sta TIMER_CTRL
the_command:
        lda #$00
        sta REU_COMMAND
        lda TIMER_LOW
        eor #$ff
        sec
        sbc #OVERHEAD

        ldy #0
        sta (pointer),y
        iny
        lda REU_STATUS
        sta (pointer),y
        iny
        lda REU_COMMAND
        sta (pointer),y
        iny
        lda REU_C64_LOW
        sta (pointer),y
        iny
        lda REU_C64_HIGH
        sta (pointer),y
        iny
        lda REU_REU_LOW
        sta (pointer),y
        iny
        lda REU_LEN_LOW
        sta (pointer),y
        iny
        lda REU_LEN_HIGH
        sta (pointer),y

        lda #0
        sta TIMER_CTRL
        clc
        lda pointer
        adc #RESULT_BYTES
        sta pointer
        inc case
        lda case
        cmp #CASES
        beq +
        jmp next_case
+
        ; the start of a transfer
        lda #<TIMER_LOW
        sta REU_C64_LOW
        lda #>TIMER_LOW
        sta REU_C64_HIGH
        lda #0
        sta REU_REU_LOW
        sta REU_REU_MID
        sta REU_REU_HIGH
        sta REU_LEN_HIGH
        lda #1
        sta REU_LEN_LOW
        lda #$ff
        sta TIMER_LOW
        sta TIMER_HIGH
        lda #%00010001
        sta TIMER_CTRL
        lda #TO_REU
        sta REU_COMMAND
        lda #0
        sta TIMER_CTRL

        lda #<start_reu         ; and back from the REU
        sta REU_C64_LOW
        lda #>start_reu
        sta REU_C64_HIGH
        lda #0
        sta REU_REU_LOW
        sta REU_REU_MID
        sta REU_REU_HIGH
        sta REU_LEN_HIGH
        lda #1
        sta REU_LEN_LOW
        lda #TO_C64
        sta REU_COMMAND

        lda #$ff
        sta TIMER_LOW
        sta TIMER_HIGH
        lda #%00010001
        sta TIMER_CTRL
        lda #TO_REU
        sta scratch
        lda TIMER_LOW
        sta start_cpu
        lda #0
        sta TIMER_CTRL

        pla
        sta SCREEN_CTRL
        lda #DONE_MARK
        sta done
        cli
        rts

; The transfers. The REU holds 1..16 after the first. A change flips one byte of
; the buffer before the transfer, so that a verify finds it different.
command:
        .byte TO_REU, TO_C64, VERIFY, VERIFY, VERIFY, VERIFY, VERIFY, SWAP
c64_page:
        .byte >BUFFER, >OTHER, >BUFFER, >BUFFER, >BUFFER, >BUFFER, >BUFFER, >OTHER
first_change:
        .byte NO_CHANGE, NO_CHANGE, NO_CHANGE, LENGTH-1, 5, LENGTH-2, LENGTH-2, NO_CHANGE
second_change:
        .byte NO_CHANGE, NO_CHANGE, NO_CHANGE, NO_CHANGE, NO_CHANGE, NO_CHANGE, LENGTH-1, NO_CHANGE
CASES = c64_page - command
