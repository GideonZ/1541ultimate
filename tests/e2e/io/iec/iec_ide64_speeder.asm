; The C64 side of IDEDOS's 1581 speeder, for a Software IEC drive in IDE64 Mode, without an
; IDE64: LOAD and SAVE as doc/softiec_ide64_mode.md describes them. The serial part goes
; through the KERNAL. The timed loops take the same cycles between the same accesses to
; $dd00 as IDEDOS 0.91 (bank 1: start $8ca0, LOAD $b009-$b0b1, SAVE $a212-$a2a3), so the
; drive gets the bus timing of a real IDE64. Those loops wait without a time limit, as
; IDEDOS does; a watchdog on CIA 2's timers ends a transfer that hangs, by NMI because the
; loops run with interrupts off.
;
; Mailbox, all set before GO:
;   $c000 GO (1), cleared when done     $c001 READY ($a5 once running)
;   $c002 1 = LOAD, 2 = SAVE            $c003 device
;   $c004 pause after the start, in steps of about 1300 cycles (IDEDOS prints a line there)
;   $c005 watchdog, in steps of 65536 cycles
;   $c006 not 0: start the speeder whatever the drive answers to M-R
;   $c007 LOAD: stop after so many pages, as the STOP key does (0 = whole file)
;   $c008 length of the name            $c009/$c00a address of the data, also of a LOAD
;   $c00b/$c00c SAVE: length of the data
;   $c00d length of the drive code      $c00e length of the M-E command
;   $c100 name   $c200 drive code   $c300 M-E command
; Results:
;   $c010 0 = done, 1 = the drive does not answer as a 1581, 2 = stopped, 3 = a byte was not
;         acknowledged, 4 = nothing to load, $ff = the watchdog ended it
;   $c011 stage reached: 1 OPEN, 2 M-R, 3 drive code and M-E, 4 waiting for the drive to
;         start (CLK low), 5 the transfer, 6 CLOSE
;   $c012 KERNAL status   $c013/$c014 address after the last byte loaded
;   $c015-$c017 answer to M-R           $c018/$c019 where the watchdog struck, $c01a $dd00
mailbox    = $c000
go         = mailbox
ready      = mailbox+1
operation  = mailbox+2
device     = mailbox+3
pause      = mailbox+4
limit      = mailbox+5
force      = mailbox+6
stop_pages = mailbox+7
name_len   = mailbox+8
address    = mailbox+9
length     = mailbox+$0b
code_len   = mailbox+$0d
me_len     = mailbox+$0e
result     = mailbox+$10
stage      = mailbox+$11
status     = mailbox+$12
end_addr   = mailbox+$13
mr_answer  = mailbox+$15
nmi_pc     = mailbox+$18
nmi_lines  = mailbox+$1a
scratch    = mailbox+$1f
name       = $c100
drive_code = $c200
me_command = $c300

; KERNAL
kernal_st  = $90
second     = $ff93
tksa       = $ff96
acptr      = $ffa5
ciout      = $ffa8
untlk      = $ffab
unlsn      = $ffae
listen     = $ffb1
talk       = $ffb4

; zero page, the addresses IDEDOS uses
last_index = $74        ; SAVE: $ff
raster     = $83        ; SAVE: $d011 - 1, to see a badline coming
pointer    = $84
pages      = $87
pull       = $8b        ; LOAD: $dd00 with DATA pulled, times two
badline    = $8c        ; LOAD: $d011 and the carry, to see a badline coming
idle       = $8d        ; LOAD: $dd00 with all lines released
stop_key   = $91

* = $0801
    .word basic_end, 10
    .byte $9e
    .text "2061"
    .byte 0
basic_end
    .word 0

    lda $dd00
    and #$07
    sta idle_bits
    lda #0
    sta go
    lda #<watchdog
    sta $0318
    lda #>watchdog
    sta $0319
    tsx
    stx saved_sp
    lda #$a5
    sta ready
main
    lda go
    beq main
    ldx #15
    lda #0
    sta kernal_st
clear
    sta result,x
    dex
    bpl clear
    jsr start_watchdog
    jsr transfer
finished
    jsr stop_watchdog
    lda kernal_st
    sta status
    lda #0
    sta go
    jmp main

; ---- watchdog: CIA 2 timer B counts timer A's underflows and gives an NMI ----
start_watchdog
    jsr stop_watchdog
    lda #$ff
    sta $dd04
    sta $dd05
    lda limit
    sta $dd06
    lda #0
    sta $dd07
    lda #$82
    sta $dd0d
    lda #%01011001          ; timer B: one shot, counts timer A, load and start
    sta $dd0f
    lda #%00010001          ; timer A: runs on, load and start
    sta $dd0e
    rts

stop_watchdog
    lda #$7f
    sta $dd0d
    lda #0
    sta $dd0e
    sta $dd0f
    lda $dd0d
    rts

; The NMI: note where it struck and what the lines were, let go of the bus and return to
; the main loop.
watchdog
    lda $dd00
    sta nmi_lines
    lda idle_bits
    sta $dd00
    lda #$3f
    sta $dd02
    tsx
    lda $0102,x
    sta nmi_pc
    lda $0103,x
    sta nmi_pc+1
    ldx saved_sp
    txs
    lda #0
    sta $94                 ; no byte waits in the KERNAL
    lda #$ff
    sta result
    cli
    jmp finished

; ---- the whole transfer, up to and including CLOSE ----
transfer
    inc stage               ; 1: OPEN, then the load address over standard serial
    lda operation
    cmp #2
    beq open_save
    lda #$f0
    jsr open_file
    lda device
    jsr talk
    lda #$60
    jsr tksa
    jsr acptr               ; the file's own load address is not used
    jsr acptr
    lda kernal_st
    beq end_talk
    jsr untlk
    lda #4
    jmp close_file
end_talk                    ; The next ATN ends the TALK, as with IDEDOS. It is taken here, with
    sei                     ; DATA still low, as IDEDOS does: JiffyDOS's LISTEN lets go of DATA
    lda $dd00               ; first, which asks a JiffyDOS drive for the next byte, and with a
    ora #$08                ; badline in between the drive sends it to nobody.
    sta $dd00
    jmp opened
open_save
    lda #$f1
    jsr open_file
    lda #$61
    jsr listen_to
    lda address
    jsr ciout
    lda address+1
    jsr ciout
opened

    inc stage               ; 2: which drive is it?
    lda #$6f
    jsr listen_to
    ldx #0
send_mr
    lda mr_command,x
    jsr ciout
    inx
    cpx #6
    bne send_mr
    jsr unlsn
    lda device
    jsr talk
    lda #$6f
    jsr tksa
    ldx #0
read_mr
    jsr acptr
    sta mr_answer,x
    inx
    cpx #3
    bne read_mr
    jsr untlk
    lda #0
    sta kernal_st           ; EOI came with the last byte
    lda force
    bne send_code
    lda mr_answer
    cmp #$24
    bne not_1581
    lda mr_answer+1
    cmp #$af
    beq send_code
not_1581
    lda #1
    jmp close_file

send_code
    inc stage               ; 3: the drive code into a "#" buffer, then M-E
    lda #$fe
    jsr listen_to
    lda #"#"
    jsr ciout
    jsr unlsn
    lda #$6e
    jsr listen_to
    ldx #0
send_drive_code
    lda drive_code,x
    jsr ciout
    inx
    cpx code_len
    bne send_drive_code
    lda #$6f                ; no UNLISTEN before it
    jsr listen_to
    ldx #0
send_me
    lda me_command,x
    jsr ciout
    inx
    cpx me_len
    bne send_me
    jsr unlsn

    inc stage               ; 4: the drive's start
    jsr wait_start
    ldy pause
    beq no_pause
    ldx #0
pausing
    dex
    bne pausing
    dey
    bne pausing
no_pause
    inc stage               ; 5
    lda operation
    cmp #2
    beq do_save
    jsr fast_load
    jmp close_file
do_save
    jsr fast_save
    jsr close_file_unlisten

; A = result; closes the file and lets the KERNAL have the bus again
close_file
    sta result
    inc stage               ; 6, or the one after the stage that failed
    lda kernal_st
    pha
    lda operation
    cmp #2
    beq close_save
    lda #$e0
    .byte $2c
close_save
    lda #$e1
    jsr listen_to
    jsr unlsn
    pla
    sta kernal_st
    rts

close_file_unlisten
    pha
    lda kernal_st
    pha
    jsr unlsn
    pla
    sta kernal_st
    pla
    rts

; LISTEN and a secondary byte (A) to the device
listen_to
    pha
    lda device
    jsr listen
    pla
    jmp second

; LISTEN, the secondary byte in A, the name, UNLISTEN
open_file
    jsr listen_to
    ldx #0
send_name
    lda name,x
    jsr ciout
    inx
    cpx name_len
    bne send_name
    jmp unlsn

; ---- the start ($8ca0): wait for CLK low, answer with a pulse on DATA ----
wait_start
    sei
start_loop
    lda $dd00
    asl a
    bmi start_loop
    ora #$41                ; ROR makes it $dd00 with DATA pulled
    ror a
    sta $dd00
    ror scratch
    nop                     ; IDEDOS's ROR is on the zero page, and a JSR/RTS follows:
    jsr return              ; DATA stays low for 30 cycles
    nop
    nop
    and #$df
    sta $dd00
    cli
return
    rts

; ---- STOP key ($ae7a): Z set when it is down ----
check_stop
    lda stop_key
    eor #$7f
    rts

    .align $100
; ---- LOAD ($b009-$b0b1); A = result, ST as IDEDOS leaves it ----
fast_load
    sei
    lda address
    sta pointer
    lda address+1
    sta pointer+1
    ldy #0
    sty pages
    .page
    bit $dd00               ; V = CLK: high when the first block is already waiting
block_wait                  ; also entered with V clear at the end of a block
    jsr check_stop
    sec
    beq load_stopped
    php
    lda $d011
    and #$17
    cmp #$10
    bcs screen_on
    lda #$e1                ; screen off: no line is a badline
screen_on
    adc #$1e
    sta badline
    lda $dd00
    and #$07
    sta idle
    ora #$20
    asl a
    sta pull
    plp
    bvs block_or_end
    lsr a
    sta $dd00               ; DATA low for 9 cycles: seen the end of the block
    nop
    lda idle
    sta $dd00
wait_clk_high
    bit $dd00
    bvc wait_clk_high
    bpl block_follows       ; DATA low with CLK high: another block
end_of_file
    lda #$40
    ldx #$64
wait_clk_low
    bit $dd00
    bvc load_done
    dex
    bne wait_clk_low
    lda #$50                ; the drive did not finish properly
load_done
    sta kernal_st
    lda #0
    beq load_exit
load_stopped
    lda #2
load_exit
    pha
    tya
    clc
    adc pointer
    sta end_addr
    lda pointer+1
    adc #0
    sta end_addr+1
    cli
    pla
    rts
block_end                   ; CLK was low when the C64 asked for a byte
    sta scratch
    bvc block_wait
block_or_end
block_follows
    bit $dd00
    bpl block_follows       ; the drive lets go of DATA: ready
    cli
    sei
    lda pull
    sec
    ror a
    tax                     ; $dd00 with DATA pulled, bit 7 set
next_page
    sta scratch
    sec
load_byte
    lda $d012               ; not while a badline is near ($b074)
    sbc badline
    bcc load_ask
    and #$07
    beq load_byte
load_ask
    lda idle
    stx $dd00               ; T0: DATA low, "send a byte"
    bit $dd00               ; +4: CLK low is the end of the block
    bvc block_end
    nop
    sta $dd00               ; +12
    ora $dd00               ; +16 bits 0 and 1
    lsr a
    lsr a
    nop
    ora $dd00               ; +26 bits 2 and 3
    lsr a
    lsr a
    eor idle
    eor $dd00               ; +37 bits 4 and 5
    lsr a
    lsr a
    cpx #$80
    eor $dd00               ; +47 bits 6 and 7
    eor idle,b              ; 4 cycles, as IDEDOS has it
    bcs load_store          ; always
load_store
    sta (pointer),y
    iny
    bne load_byte
    sta scratch
    inc pointer+1
    inc pages
    lda pages
    cmp stop_pages
    bne next_page
    beq load_stopped
    .endp

    .align $100
; ---- SAVE ($a212-$a2a3); A = result ----
fast_save
    lda #0                  ; Y counts up to a page end: pointer = address - Y
    sec
    sbc length
    tay
    sty scratch
    lda address
    sec
    sbc scratch
    sta pointer
    lda address+1
    sbc #0
    sta pointer+1
    lda length+1            ; pages = number of page ends to pass
    cpy #1                  ; carry clear when the length is whole pages
    adc #0
    sta pages
    lda #$ff
    sta last_index
    .page
    lda $d015
    pha
    beq sprites_off
    lda #0
    sta $d015
    ldx #0
sprite_wait
    dex
    bne sprite_wait
sprites_off
    lda $dd00
    pha
    and #$07
    eor #$3f
    sta $dd02               ; the VIC bank stays while 0 is written to its bits
    ldx $d011
    dex
    stx raster
save_page
    cli
    jsr check_stop
    sei
    clc
save_byte
    jsr fetch
save_wait
    lda raster              ; wait for CLK high, not while a badline is near ($a23a)
    bit $dd00
    eor $d012
    and #$07
    beq save_wait
    bvc save_wait
    lda #$20
    sta $dd00               ; T0: DATA low, a byte starts
    bcc save_bits           ; always
save_bits
    txa
    and #$f0
    sta $dd00               ; +11 bits 4 and 5
    lsr a
    lsr a
    and #$f0
    sta $dd00               ; +21 bits 6 and 7
    txa
    and #$0f
    tax
    lda low_bits,x
    sta $dd00               ; +35 bits 3 and 1
    lsr a
    lsr a
    and #$f0
    nop
    sta $dd00               ; +47 bits 2 and 0
    lda #$00
    cpy last_index          ; carry set on the last byte of a page
    iny
    sta $dd00               ; +58
    bit $dd00               ; +62: CLK has to be low, the acknowledge
    bvs save_refused
    bcc save_byte
    inc pointer+1
    dec pages
    bne save_page
    clv
save_refused
    pla
    sta $dd00
    lda #$3f
    sta $dd02
    pla
    sta $d015
    cli
    bvs not_acknowledged
    lda #0
    rts
not_acknowledged
    lda #$80
    sta kernal_st
    lda #3
    rts
fetch                       ; 19 cycles, as the routine IDEDOS has at $73
    lda (pointer),y
    tax
    nop
    nop
    nop
    rts
low_bits                    ; the low nibble of a byte ($a139): bit 3 to CLK, 1 to DATA,
                            ; and two places higher 2 to CLK, 0 to DATA
    .byte $00,$80,$20,$a0,$40,$c0,$60,$e0,$10,$90,$30,$b0,$50,$d0,$70,$f0
    .endp

mr_command
    .text "M-R"
    .byte $fc,$ff,$02
idle_bits
    .byte 0
saved_sp
    .byte 0
