; net_read_latency.asm - how long one READ_SOCKET on an empty socket takes the interface to
; answer, one READ at a time, for net_target_test.py.
;
; net_read_timing.asm times blocks of 20 READs, which shows a wait but hides the spread. A
; program that reads once per video frame cares about the slowest READ, not the average. This
; one issues NSAMP single READs, GAPFR video frames apart, and keeps for each the PHI2 cycles
; (CIA2 timers) from the PUSH being written until the interface leaves Command Busy, which is
; when the reply is ready to be taken. Taking the reply is not timed.
;
; Each stamp costs a constant number of cycles that lands in the interval after it; the
; program measures that constant (KMIN, two stamps back to back) for the host to subtract.
; It also measures the frame (FRAME, cycles) and a 1279 cycle loop (CPUCHK), so that the host
; can tell the machine ran at 1 MHz and which video standard it timed against.
;
; Protocol with the host
;   1. host runs this with runners:run_prg; the program calibrates and sets READY to $A5
;   2. host opens the socket (REST route, no CPU needed), writes its handle to HANDLE,
;      NSAMP and GAPFR, then a non-zero value to GO
;   3. the program runs, leaves its records at SAMPLES and sets DONE to $A5
; The host must not touch the C64 while it runs: every readmem is a DMA that stalls the 6510
; and would land in a sample.
;
; Interrupts stay off and the KERNAL is never called. A reply byte is popped exactly once.

CTRL    = $DF1C                 ; write: control, read: status
CMDREG  = $DF1D                 ; write: command byte queue
RESP    = $DF1E                 ; read: response data queue
STATR   = $DF1F                 ; read: status data queue

CTRL_PUSH = $01
CTRL_ACC  = $02
CTRL_CLR  = $08

ST_STATE  = $30
ST_BUSY   = $10
ST_STAT   = $40
ST_DATA   = $80

WAIT_WRAPS = $04                ; about five seconds at one poll per 18 cycles at 1 MHz

; ---------------------------------------------------------------- the block --
GO       = $C000                ; host sets non-zero to start
READY    = $C001                ; $A5 once calibrated and waiting
DONE     = $C002                ; $A5 once the samples are complete
HANDLE   = $C003                ; the open, empty socket
FLAGS    = $C005                ; bit 0: a READ never answered, bit 1: the interface would not go Idle
FRAME    = $C008                ; cycles per video frame, measured (2)
KMIN     = $C00A                ; stamp cost, cycles (2)
CPUCHK   = $C00C                ; CIA cycles taken by a 1279 cycle loop: about 1350 at 1 MHz (2)
NSAMP    = $C00E                ; host: samples (2)
GAPFR    = $C010                ; host: video frames between samples
NDONE    = $C024                ; samples recorded (2)
STATB    = $C0C0                ; the first two status characters of the last READ
ST       = $C0A0                ; stamps: 0 and 4 for the calibration, 8 and 12 for a READ
SAMPLES  = $2000                ; 4 bytes each: cycles push..ready (3, low byte first), status digit pair (1)
RECLEN   = 4

; -------------------------------------------------------------- zero page ----
ztmo    = $E0                   ; 24 bit wait counter (3)
ztmp    = $E3
tm0     = $20                   ; the timer, as read
tm1     = $21
tm2     = $22
tm3     = $23
zd      = $28                   ; 32 bit delta (4)
zi      = $F7
zrec    = $F9                   ; sample pointer (2)
zn      = $FB                   ; samples left (2)

        * = $0801

; BASIC line "10 SYS 2061", so the host can start this with runners:run_prg.
        .word basic_end, 10
        .byte $9e
        .text "2061"
        .byte 0
basic_end
        .word 0

start
        sei
        lda #$00
        sta GO
        sta DONE
        sta READY
        sta FLAGS
        sta NDONE
        sta NDONE+1
        jsr timer_init
        jsr release
        jsr measure_cpu
        jsr measure_k
        jsr measure_frame
        lda #$A5
        sta READY
main_wait
        lda GO
        beq main_wait
        lda #$00
        sta GO

        lda NSAMP
        sta zn
        lda NSAMP+1
        sta zn+1
        lda #<SAMPLES
        sta zrec
        lda #>SAMPLES
        sta zrec+1
sample_loop
        jsr read_once
        jsr record
        inc NDONE
        bne nd_ok
        inc NDONE+1
nd_ok
        lda GAPFR
        jsr waitframes
        lda zn
        bne zn_ok
        dec zn+1
zn_ok
        dec zn
        lda zn
        ora zn+1
        bne sample_loop
        lda #$A5
        sta DONE
spin
        jmp spin

; --------------------------------------------------------------- read_once ---
; READ_SOCKET ($03 $10 handle len-lo len-hi) of up to 64 bytes, followed through to its accept.
; ST+8 is the timer just after PUSH, ST+12 the timer when the interface left Command Busy.
read_once
        lda #$03
        sta CMDREG
        lda #$10
        sta CMDREG
        lda HANDLE
        sta CMDREG
        lda #$40
        sta CMDREG
        lda #$00
        sta CMDREG
        lda #CTRL_PUSH
        sta CTRL
        lda #8
        jsr stamp
        lda #$00
        sta ztmo
        sta ztmo+1
        sta ztmo+2
ro_poll
        lda CTRL
        and #ST_STATE
        cmp #ST_BUSY
        bne ro_ready
        inc ztmo
        bne ro_poll
        inc ztmo+1
        bne ro_poll
        inc ztmo+2
        lda ztmo+2
        cmp #WAIT_WRAPS
        bne ro_poll
        lda FLAGS
        ora #$01
        sta FLAGS
ro_ready
        lda #12
        jsr stamp
ro_data
        lda CTRL                ; the data is not wanted, only taken off the queue
        and #ST_DATA
        beq ro_status
        lda RESP
        jmp ro_data
ro_status
        ldy #$00
ro_stat_loop
        lda CTRL
        and #ST_STAT
        beq ro_stat_done
        lda STATR               ; one pop per byte, never repeated
        cpy #$02
        bcs ro_stat_loop        ; popped, not stored
        sta STATB,y
        iny
        jmp ro_stat_loop
ro_stat_done
        lda #CTRL_ACC
        sta CTRL

; ----------------------------------------------------------------- release ---
; Hands back anything pending and clears a stale error, until the interface is Idle.
; Bounded, so a state that will not clear is recorded and not hung on.
release
        ldx #$20
rel_loop
        lda CTRL
        and #ST_STATE
        beq rel_done
        lda #CTRL_ACC
        sta CTRL
        lda #CTRL_CLR
        sta CTRL
        dex
        bne rel_loop
        lda FLAGS
        ora #$02
        sta FLAGS
rel_done
        rts

; ----------------------------------------------------------------- record ---
; The interval ST+8 .. ST+12 and the status digits "0x" as one byte ($02 for "02,NO DATA").
record
        ldx #8
        ldy #12
        jsr delta
        ldy #$00
        lda zd
        sta (zrec),y
        iny
        lda zd+1
        sta (zrec),y
        iny
        lda zd+2
        sta (zrec),y
        iny
        lda STATB
        asl
        asl
        asl
        asl
        sta ztmp
        lda STATB+1
        and #$0F
        ora ztmp
        sta (zrec),y
        clc
        lda zrec
        adc #RECLEN
        sta zrec
        bcc rec_ok
        inc zrec+1
rec_ok
        rts

; --------------------------------------------------------------- calibration ---
; 256 iterations of dex/bne are 1279 PHI2 cycles; the CIA sees about 1350 with the stamps.
; At 48 MHz it would see under 100, so this proves the machine runs at 1 MHz.
measure_cpu
        lda #0
        jsr stamp
        ldx #$00
mc_l
        dex
        bne mc_l
        lda #4
        jsr stamp
        ldx #0
        ldy #4
        jsr delta
        lda zd
        sta CPUCHK
        lda zd+1
        sta CPUCHK+1
        rts

measure_k
        lda #$FF
        sta KMIN
        sta KMIN+1
        ldx #64
        stx zi
mk_l
        lda #0
        jsr stamp
        lda #4
        jsr stamp
        ldx #0
        ldy #4
        jsr delta
        lda zd+1
        cmp KMIN+1
        bcc mk_less
        bne mk_next
        lda zd
        cmp KMIN
        bcs mk_next
mk_less
        lda zd
        sta KMIN
        lda zd+1
        sta KMIN+1
mk_next
        dec zi
        bne mk_l
        rts

; Eight frames from raster line 128 to raster line 128, averaged.
measure_frame
        jsr nextframe
        lda #0
        jsr stamp
        ldx #8
        stx zi
mf_l
        jsr nextframe
        dec zi
        bne mf_l
        lda #4
        jsr stamp
        ldx #0
        ldy #4
        jsr delta
        ldx #3
mf_s
        lsr zd+3
        ror zd+2
        ror zd+1
        ror zd
        dex
        bne mf_s
        lda zd
        sta FRAME
        lda zd+1
        sta FRAME+1
        rts

nextframe
nf_a
        lda $D012
        cmp #$80
        beq nf_a
nf_b
        lda $D012
        cmp #$80
        bne nf_b
        rts

waitframes                      ; A frames
        tax
        beq wf_done
wf_l
        jsr nextframe
        dex
        bne wf_l
wf_done
        rts

; ---------------------------------------------------------------- the timer ---
; CIA2 timer A counts PHI2 and timer B counts A's underflows: one 32 bit down counter.
timer_init
        lda #$7F
        sta $DD0D               ; no CIA2 interrupts
        lda #$FF
        sta $DD04
        sta $DD05
        sta $DD06
        sta $DD07
        lda #$10
        sta $DD0E               ; force load A, stopped
        lda #$50
        sta $DD0F               ; force load B, counts A underflows, stopped
        lda #$01
        sta $DD0E               ; start A
        lda #$41
        sta $DD0F               ; start B
        rts

; rdtime: the counter into tm0..tm3 (A lo, A hi, B lo, B hi), retried until stable.
rdtime
rt_again
        ldx $DD06
        ldy $DD07
        lda $DD05
        sta ztmp
        lda $DD04
        sta tm0
        lda $DD05
        cmp ztmp
        bne rt_again
        cpx $DD06
        bne rt_again
        cpy $DD07
        bne rt_again
        sta tm1
        stx tm2
        sty tm3
        rts

; stamp: the counter into ST+A..ST+A+3
stamp
        pha
        jsr rdtime
        pla
        tax
        lda tm0
        sta ST,x
        lda tm1
        sta ST+1,x
        lda tm2
        sta ST+2,x
        lda tm3
        sta ST+3,x
        rts

; delta: zd = stamp at X minus stamp at Y (the counter counts down, so X is the earlier).
delta
        sec
        lda ST,x
        sbc ST,y
        sta zd
        lda ST+1,x
        sbc ST+1,y
        sta zd+1
        lda ST+2,x
        sbc ST+2,y
        sta zd+2
        lda ST+3,x
        sbc ST+3,y
        sta zd+3
        rts
