; Make a 1541 write a track that holds one sync mark and no sector, and hand the
; drive's answer afterwards to the host.
;
; The drive code below goes into the drive's buffer at $0500 with M-W and is
; started with M-E. It writes the track the head is on: more than one
; revolution of $FF, then five $5A. That is what a program measuring the speed
; of the drive writes as its reference track.
;
; The drive code runs with interrupts off and does not answer the bus while it
; works, so the C64 waits before it reads the error channel.
;
; The host supplies DEVICE.

SETLFS = $ffba
SETNAM = $ffbd
OPEN   = $ffc0
CLOSE  = $ffc3
CHKIN  = $ffc6
CLRCHN = $ffcc
CHRIN  = $ffcf
READST = $ffb7
JIFFIES = $a2

RESULT_STATUS = $c000
RESULT_READY  = $c001
RESULT_IO     = $c002
RESULT_DATA   = $c100

STATUS_RUNNING  = $00
STATUS_DONE     = $01
STATUS_IO_ERROR = $02
READY_MARK = $a5

DRIVE_BUFFER = $0500            ; page aligned: the offset is the low byte
CHUNK = 32                      ; data bytes one M-W carries; the 1541 takes 34
WAIT_JIFFIES = 240              ; four seconds; the drive code takes under two

VIA2_PORT_B  = $1c00            ; bit 2 motor, bit 3 LED
VIA2_PORT_A  = $1c01            ; the byte under the head
VIA2_DDR_A   = $1c03
VIA2_PCR     = $1c0c
HEAD_WRITES  = $ce
HEAD_READS   = $ee

* = $0801
    .word basic_end, 2026
    .null $9e, format("%d", start)
basic_end:
    .word 0

start:
    lda #STATUS_RUNNING
    sta RESULT_STATUS
    lda #READY_MARK
    sta RESULT_READY
    lda #0
    sta RESULT_IO
    sta offset

upload:
    lda #routine_end-routine
    sec
    sbc offset
    beq execute
    cmp #CHUNK+1
    bcc +
    lda #CHUNK
+   sta count
    sta write_command+5
    lda offset
    sta write_command+3
    ldx #0
    ldy offset
-   lda routine,y
    sta write_command+6,x
    iny
    inx
    cpx count
    bne -
    sty offset
    txa
    clc
    adc #6
    ldx #<write_command
    ldy #>write_command
    jsr send_command
    bcs io_error
    jmp upload

execute:
    lda #execute_command_end-execute_command
    ldx #<execute_command
    ldy #>execute_command
    jsr send_command
    bcs io_error

    lda JIFFIES
    clc
    adc #WAIT_JIFFIES
-   cmp JIFFIES
    bne -

    lda #0
    jsr SETNAM
    lda #15
    ldx #DEVICE
    ldy #15
    jsr SETLFS
    jsr OPEN
    bcs io_error
    ldx #15
    jsr CHKIN
    bcs io_error
    ldy #0
-   jsr CHRIN
    sta RESULT_DATA,y
    iny
    cmp #13
    beq +
    cpy #64
    bne -
+
    lda #STATUS_DONE
finish:
    sta RESULT_STATUS
    jsr CLRCHN
    lda #15
    jsr CLOSE
    rts

io_error:
    jsr READST
    sta RESULT_IO
    lda #STATUS_IO_ERROR
    bne finish

; Send the command of A bytes at X/Y as the name of the command channel, and
; close the channel again. Carry set when the open failed.
send_command:
    jsr SETNAM
    lda #15
    ldx #DEVICE
    ldy #15
    jsr SETLFS
    jsr OPEN
    bcs +
    lda #15
    jsr CLOSE
    clc
+   rts

offset: .byte 0
count:  .byte 0

; Upper case, as the DOS knows its commands only in PETSCII.
write_command:
    .text "M-W"
    .word DRIVE_BUFFER
    .byte 0
    .fill CHUNK

execute_command:
    .text "M-E"
    .word DRIVE_BUFFER
execute_command_end:

routine:
    .logical DRIVE_BUFFER
    sei
    lda VIA2_PORT_B
    ora #$0c
    sta VIA2_PORT_B
    ; Let the motor come up to speed: four times 65536 passes of five cycles.
    lda #4
    sta spin_up
    ldx #0
    ldy #0
-   dey
    bne -
    dex
    bne -
    dec spin_up
    bne -

    lda #HEAD_WRITES
    sta VIA2_PCR
    lda #$ff
    sta VIA2_DDR_A
    sta VIA2_PORT_A
    ; 8192 bytes of $FF, more than the longest track holds.
    ldy #32
    ldx #0
-   bvc -
    clv
    dex
    bne -
    dey
    bne -
    ; Five $5A, and the head leaves write mode as the sixth begins.
    lda #$5a
    sta VIA2_PORT_A
    ldx #6
-   bvc -
    clv
    dex
    bne -
    lda #HEAD_READS
    sta VIA2_PCR
    lda #0
    sta VIA2_DDR_A
    cli
    rts
spin_up: .byte 0
    .here
routine_end:
