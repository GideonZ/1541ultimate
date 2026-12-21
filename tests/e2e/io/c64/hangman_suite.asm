; Hangman Suite: the five tests of FPGA-Fixx0r V1.0, one per program.
;
; FPGA-Fixx0r V1.0 (https://csdb.dk/release/?id=266664) puts a guard in front of
; a program, and the program then starts only on a machine that passes five
; tests. This file does what that guard does, one test per program, in the form
; VICE's testbench uses: the border turns green or red, and $00 for a pass or
; $FF for a failure is written to $D7FF.
;
; The tests were read from the release. The tool unpacks itself to $0801-$5124
; and holds the guard at $4802, assembled for $0801. The guard's routines, with
; their addresses there: set-up $097E, one test $09D5, the raster interrupt
; $0D00, the expected byte of a cycle $0FCF, the SID test $1070.
;
; Assemble with -D TEST=n:
;
;   1  RAM at $0000. A write to $0000 goes to the 6510's own register, and the
;      6510 does not drive the data bus, so the RAM cell stores what the bus
;      still holds: the byte the VIC-II fetched in the first half of the cycle.
;   2  The same for $0001.
;   3  The same byte, seen by a read of $DE00 with nothing on the expansion port.
;   4  The same byte, seen in the upper four bits of a read of colour RAM.
;   5  How long the SID's data bus keeps a byte: a write-only register reads
;      back the byte last written, for a while.
;
; Tests 1 to 4 do their access in every cycle of a raster line, in three
; settings: a line above the text, a line inside it, and the line above again
; with extended colour mode on. What the VIC-II fetches in each cycle follows
; from its access schedule (C. Bauer, "The MOS 6567/6569 video controller") and
; from what this program puts into the memory it fetches from, n being the
; number of cycles per line:
;
;   cycles n-5, n-3, ...   the sprite pointers 0 to 7 at $07F8, on into the next line
;   cycles 11 to 15        DRAM refresh: $3F00 + counter, which is $FF in line 0
;                          and goes down by one per access
;   cycles 16 to 55        graphics: $3FFF above the text, $39FF there with
;                          extended colour mode, the character generator inside it
;   all others             idle accesses to $3FFF
;
; Tests 3 and 4 read charge, not a driven bus. Up to 16 wrong bytes are
; accepted, in test 4 only if each of them lost one bit that should be set.
;
; With 65 cycles per line a second schedule is accepted, the pointer of sprite 0
; one cycle earlier.

        .cpu "6502"

LINE_ABOVE = 40                 ; above the text: the VIC-II is in idle state
LINE_TEXT  = 55                 ; text row 0, character row 4; no bad line from 52 on
CHAR_ROW   = LINE_TEXT - 51

SCREEN   = $0400
POINTERS = SCREEN + $03f8
SPRITES  = $2400                ; eight blocks, pointers $90 to $97
CHARSET  = $3000
ECM_IDLE = $39ff
REFRESH  = $3f00
IDLE     = $3fff
MEASURED = $4000                ; per setting: one byte per cycle, at index 1 to n
SETTING_SIZE = 72

TOLERATED = 16                  ; wrong bytes tests 3 and 4 accept
SID_PASSES = 4                  ; loop passes the SID has to keep the byte for

PAD     = $f8                   ; what the padding instructions touch
ptr     = $f9
mptr    = $fb                   ; the measured bytes of the current setting

CHROUT  = $ffd2
CLRSCR  = $e544

        * = $0801
        .word basic_end, 2026
        .byte $9e
        .text format("%d", start)
        .byte 0
basic_end
        .word 0

start   sei
        cld
        lda #$7f
        sta $dc0d
        sta $dd0d
        lda $dc0d
        lda $dd0d
        lda #$35                ; RAM for BASIC and KERNAL, I/O visible
        sta $01
        lda $00
        sta ddr
        lda #<nmi
        sta $fffa
        lda #>nmi
        sta $fffb
        lda #0
        sta $d01a
        sta $d015
        sta $d020
        sta $d021
        sta timing
        sta wrong
        lda #$1b
        sta $d011
        lda #$08
        sta $d016
        jsr line_length

        .if TEST < 5
        lda ncyc
        cmp #63
        bcc unknown
        cmp #66
        bcs unknown
        jsr adapt
        jsr fill_memory
        jsr cycle_test
        jmp report
unknown lda #2                  ; no schedule for this line length
        sta timing
        .else
        jsr blank
        jsr sid_test
        .endif

; A = 0 for a pass.
report  sta verdict
        lda #0
        sta $d01a
        sta $d015
        lda #$37
        sta $01
        lda #$15
        sta $d018
        lda #$1b
        sta $d011
        jsr CLRSCR
        ldx #<t_name
        ldy #>t_name
        jsr print
        ldx #<t_cycles
        ldy #>t_cycles
        jsr print
        lda ncyc
        jsr hex
        .if TEST < 5
        ldx #<t_wrong
        ldy #>t_wrong
        jsr print
        lda wrong
        jsr hex
        lda timing
        bne +
        jsr list_wrong
+
        .else
        ldx #<t_passes
        ldy #>t_passes
        jsr print
        ldx #0
-       stx index
        lda #' '
        jsr CHROUT
        ldx index
        lda fade+1,x
        jsr hex
        ldx index
        lda fade,x
        jsr hex
        ldx index
        inx
        inx
        cpx #6
        bne -
        .endif
        ldx #<t_timing
        ldy #>t_timing
        lda timing
        bne +
        ldx #<t_pass
        ldy #>t_pass
        lda verdict
        beq +
        ldx #<t_fail
        ldy #>t_fail
+       jsr print

        ldy #5                  ; green
        lda verdict
        ora timing
        beq +
        ldy #2                  ; red
+       sty $d020
        ldx #3                  ; let the screen be drawn before the report
-       lda #250
        jsr wait_line
        lda #80
        jsr wait_line
        dex
        bne -
        lda verdict
        ora timing
        beq +
        lda #$ff
+       sta $d7ff
-       jmp -

nmi     rti

; Prints the text at Y:X, which ends with a zero byte.
print   stx ptr
        sty ptr+1
        ldy #0
-       lda (ptr),y
        beq +
        sty index
        jsr CHROUT
        ldy index
        iny
        bne -
+       rts

hex     pha
        lsr
        lsr
        lsr
        lsr
        jsr +
        pla
        and #$0f
+       cmp #10
        bcc +
        adc #6
+       adc #$30
        jmp CHROUT

; Waits until the raster line is A (lines 0 to 255).
wait_line
        sta wl+1
-       lda $d011
        bmi -
wl      lda #0
        cmp $d012
        bne -
        rts

; Display off, and into a frame that has no bad lines.
blank   lda #$0b
        sta $d011
        lda #250
        jsr wait_line
        lda #10
        jmp wait_line

unblank lda #$1b
        sta $d011
        rts

; The cycles per raster line, to ncyc: a CIA timer counts 128 lines without bad lines.
line_length
        jsr blank
        lda #$ff
        sta $dc04
        sta $dc05
        lda #16
        jsr wait_line
        lda #$11
        sta $dc0e
        lda #144
        jsr wait_line
        lda #$00
        sta $dc0e
        lda $dc04               ; cycles = $FFFF - timer, rounded to a multiple of 128
        eor #$ff
        clc
        adc #$40
        sta tmp
        lda $dc05
        eor #$ff
        adc #0
        asl tmp
        rol
        sta ncyc
        jmp unblank

        .if TEST < 5
; ---------------------------------------------------------------------------
; Fits the raster interrupt and the timing check to the line length.
adapt   lda ncyc
        sta check_at+2
        clc
        adc #1
        sta check_at+3
        sta nend
        lda ncyc
        sec
        sbc #63
        asl
        tax
        lda padding,x
        sta pad1
        sta pad2
        lda padding+1,x
        sta pad1+1
        sta pad2+1
        rts

; What the VIC-II is to fetch.
fill_memory
        ldx #0                  ; refresh, and the idle byte at $3FFF
-       txa
        eor #$55
        sta REFRESH,x
        inx
        bne -
        lda #$c6
        sta ECM_IDLE

        lda #<CHARSET           ; row r of character c is c * 3 + r * 32 + $10
        sta ptr
        lda #>CHARSET
        sta ptr+1
        ldx #0
fm_char ldy #0
fm_row  stx tmp
        txa
        asl
        clc
        adc tmp
        sta tmp2
        tya
        asl
        asl
        asl
        asl
        asl
        clc
        adc tmp2
        clc
        adc #$10
        sta (ptr),y
        iny
        cpy #8
        bne fm_row
        lda ptr
        clc
        adc #8
        sta ptr
        bcc +
        inc ptr+1
+       inx
        cpx #40
        bne fm_char

        ldx #0
-       lda #$20
        sta SCREEN,x
        sta SCREEN+$100,x
        sta SCREEN+$200,x
        sta SCREEN+$300,x
        lda #1
        sta $d800,x
        sta $d900,x
        sta $da00,x
        sta $db00,x
        inx
        bne -
        ldx #39                 ; text row 0 shows the characters 0 to 39
-       txa
        sta SCREEN,x
        dex
        bpl -
        ldx #7
-       txa
        ora #$90
        sta POINTERS,x
        dex
        bpl -

        lda #0                  ; each sprite is one pixel, top left
        tax
-       sta SPRITES,x
        sta SPRITES+$100,x
        inx
        bne -
        lda #$80
        ldx #0
-       sta SPRITES,x
        pha
        txa
        clc
        adc #$40
        tax
        pla
        cpx #0
        bne -
-       sta SPRITES+$100,x
        pha
        txa
        clc
        adc #$40
        tax
        pla
        cpx #0
        bne -

        ldx #0                  ; sprite k lies on bit k of the byte shown at x = 24 to 31
        ldy #0
-       stx tmp
        lda #31
        sec
        sbc tmp
        sta $d000,y
        iny
        iny
        inx
        cpx #8
        bne -
        lda #0
        sta $d010
        sta $d017
        sta $d01b
        sta $d01c
        sta $d01d
        lda #$1c                ; video matrix $0400, character generator $3000
        sta $d018
        rts

; ---------------------------------------------------------------------------
; Runs the instruction at op with A = 0, X = regx, Y = 0 so that its fourth
; cycle, the one with the bus access, is cycle `delay` of raster line `line`.
; 0 is the last cycle of the line before, n + 1 the first of the line after.
; What A holds afterwards goes to got. timeout is set if no interrupt came.
run_at  lda delay
        lsr
        sta tmp
        lda #0
        rol
        sta odd
        lda #<op
        sec
        sbc tmp
        sta sled+1
        lda #<irq1
        sta $fffe
        lda #>irq1
        sta $ffff
        lda line
        sec
        sbc #3
        sta $d012
        lda d011
        sta $d011
        lda #0
        sta done
        sta timeout
        lda #$ff
        sta $d019
        lda #1
        sta $d01a
        ldx #0
        ldy #0
        cli
-       lda done
        bne +
        nop
        inx
        bne -
        iny
        cpy #48                 ; about eight frames
        bne -
        sei
        lda #0
        sta $d01a
        lda #$ff
        sta $d019
        lda #1
        sta timeout
+       sei
        rts

; Makes the instruction a read of the raster line, for the timing check.
read_raster
        lda #$ad
        sta op
        lda #$12
        sta op+1
        lda #$d0
        sta op+2
        rts

; The raster interrupt, in two stages. The second interrupts a row of NOPs, so
; it starts with one cycle of jitter at most, which comparing $D012 removes.
        .align 256
irq1    sta ra+1                ; line - 3
        stx rx+1
        sty ry+1
        lda #<irq2
        sta $fffe
        inc $d012
        lda #$ff
        sta $d019
        tsx
        cli
        .fill 16, $ea
irq2    txs                     ; line - 2
        ldx #8
-       dex
        bne -
pad1    bit PAD                 ; 3, 4 or 5 cycles for 63, 64 or 65 cycles per line
        lda $d012
        cmp $d012               ; last cycle of line - 2, or first of line - 1
        beq +
+       ldy #5
-       dey
        bne -
        nop
        nop
pad2    bit PAD
        ldy regy
        ldx regx
        lda odd
        lsr
        bcs +                   ; one cycle more for an odd delay
+       lda rega
sled    jmp op
        .fill 33, $ea           ; one for every two cycles of delay
op      .byte $ad, $12, $d0
        sta got
        lda #0
        sta $d01a
        lda #$ff
        sta $d019
        lda #1
        sta done
ra      lda #0
rx      ldx #0
ry      ldy #0
        rti
        .cerror >irq1 != >irq2, "the two interrupt stages have to share a page"
        .cerror >(op - 33) != >op, "the row of NOPs has to end in its page"

        .if TEST < 3
; The byte in RAM at $0000 (row 50) or $0001 (row 51), in A. With the character
; generator at $0000 the VIC-II shows it as the first or second row of
; character 0, and the eight sprites report its bits as collisions.
shown   lda sprite_row
        ldy #14
-       sta $d001,y
        dey
        dey
        bpl -
        lda #$1b
        sta $d011
        lda #$ff
        sta $d015
        lda #$10
        sta $d018
        lda #250
        jsr wait_line
        lda $d01f               ; clears the collisions
        lda #80
        jsr wait_line
        lda $d01f
        pha
        lda #0
        sta $d015
        lda #$1c
        sta $d018
        pla
        rts

        .endif

; ---------------------------------------------------------------------------
; Selects setting X: the line, $D011, the refresh counter at the line's first
; refresh access, and where its measured bytes are.
select  stx setting
        lda lines,x
        sta line
        lda modes,x
        sta d011
        lda #$ff
        ldy line
-       sec
        sbc #5
        dey
        bne -
        sta counter
        lda offsets,x
        sta mptr
        lda #>MEASURED
        sta mptr+1
        rts

; Measures the current test in all three settings and judges it. A = 0 for a pass.
cycle_test
        lda ncyc
        sec
        sbc #5
        sta p0
        lda #0
        sta rega
        sta regy
        lda ddr                 ; test 1 writes what $00 holds anyway
        .if TEST == 2
        lda #$35                ; and test 2 what $01 holds, so the memory map stays
        .endif
        sta regx
        ldx #0
-       stx index
        jsr measure
        ldx index
        inx
        cpx #3
        bne -
        jsr judge
        beq +
        ldx ncyc
        cpx #65
        bne +
        dec p0                  ; the other schedule for 65 cycles
        jsr judge
        beq +
        inc p0
        jsr judge
+       rts

; Setting X: checks the cycle position, then does one access per cycle of the line.
measure jsr select
        jsr read_raster
        lda #0
        sta step
-       ldx step
        lda check_at,x
        sta delay
        jsr run_at
        lda timeout
        bne +
        ldx step
        lda line
        clc
        adc check_line,x
        cmp got
        beq ++
+       lda #2
        sta timing
+       inc step
        lda step
        cmp #4
        bne -

        lda #OPCODE
        sta op
        lda #<TARGET
        sta op+1
        lda #>TARGET
        sta op+2
        lda #1
        sta cycle
-       lda cycle
        sta delay
        jsr run_at
        lda timeout
        beq +
        lda #2
        sta timing
+
        .if TEST < 3
        jsr shown
        .else
        lda got
        .endif
        and #MASK
        ldy cycle
        sta (mptr),y
        inc cycle
        lda cycle
        cmp nend
        bne -
        rts

; Compares what was measured with the schedule. A = 0 for a pass; wrong is the
; number of wrong bytes.
judge   lda #0
        sta wrong
        sta hard
        ldx #0
j_set   jsr select
        lda #1
        sta cycle
j_cyc   ldx cycle
        jsr expected
        and #MASK
        ldy cycle
        cmp (mptr),y
        beq j_next
        sta tmp2
        inc wrong
        eor (mptr),y
        sta tmp                 ; the bits that differ
        and tmp2
        beq j_hard              ; none of them should be set
        lda tmp
        sec
        sbc #1
        and tmp
        beq j_next              ; exactly one, and it should be set: it faded
j_hard  lda #1
        sta hard
j_next  inc cycle
        lda cycle
        cmp nend
        bne j_cyc
        ldx setting
        inx
        cpx #3
        bne j_set
        lda wrong
        beq +
        .if TEST >= 3
        cmp #TOLERATED+1
        bcs j_fail
        .if TEST == 4
        lda hard
        bne j_fail
        .endif
        lda #0
        rts
        .endif
j_fail  lda #1
+       rts

; The byte the VIC-II fetches in the first half of cycle X of the line, in A.
expected
        cpx #11
        bcc e_pointer
        cpx #16
        bcc e_refresh
        cpx #56
        bcc e_graphics
e_pointer
        txa                     ; pointer k in cycle p0 + 2k, around the end of the line
        sec
        sbc p0
        bcs +
        adc ncyc
+       lsr
        bcs e_idle
        cmp #8
        bcs e_idle
        tay
        lda POINTERS,y
        rts
e_refresh
        txa
        sec
        sbc #11
        sta tmp
        lda counter
        sec
        sbc tmp
        tay
        lda REFRESH,y
        rts
e_graphics
        lda setting
        beq e_idle
        cmp #2
        beq e_ecm
        txa                     ; character = column = cycle - 16
        sec
        sbc #16
        sta ptr
        lda #0
        sta ptr+1
        asl ptr
        rol ptr+1
        asl ptr
        rol ptr+1
        asl ptr
        rol ptr+1
        lda ptr
        ora #CHAR_ROW
        sta ptr
        lda ptr+1
        clc
        adc #>CHARSET
        sta ptr+1
        ldy #0
        lda (ptr),y
        rts
e_idle  lda IDLE
        rts
e_ecm   lda ECM_IDLE
        rts

; Prints the first wrong bytes: setting, cycle, the byte expected, the byte found.
LISTED = 12
list_wrong
        lda wrong
        beq lw_end
        ldx #<t_list
        ldy #>t_list
        jsr print
        lda #LISTED
        sta step
        ldx #0
lw_set  jsr select
        lda #1
        sta cycle
lw_cyc  ldx cycle
        jsr expected
        and #MASK
        ldy cycle
        cmp (mptr),y
        beq lw_next
        sta tmp2
        lda #13
        jsr CHROUT
        lda setting
        clc
        adc #'A'
        jsr CHROUT
        lda #' '
        jsr CHROUT
        lda cycle
        jsr hex
        lda #' '
        jsr CHROUT
        lda tmp2
        jsr hex
        lda #' '
        jsr CHROUT
        ldy cycle
        lda (mptr),y
        jsr hex
        dec step
        beq lw_end
lw_next inc cycle
        lda cycle
        cmp nend
        bne lw_cyc
        ldx setting
        inx
        cpx #3
        bne lw_set
lw_end  rts

lines   .byte LINE_ABOVE, LINE_TEXT, LINE_ABOVE
modes   .byte $1b, $1b, $5b     ; $D011 during the access
offsets .byte 0, SETTING_SIZE, 2 * SETTING_SIZE
check_at
        .byte 0, 1, 63, 64      ; the last two become n and n + 1
check_line
        .byte $ff, 0, 0, 1      ; the line read there, relative to `line`
padding .byte $24, PAD          ; bit PAD, 3 cycles
        .byte $ea, $ea          ; two NOPs, 4 cycles
        .byte $e6, PAD          ; inc PAD, 5 cycles

        .if TEST == 1
OPCODE = $8e                    ; stx
TARGET = $0000
MASK = $ff
sprite_row .byte 50             ; row r is drawn in line r + 1
        .elsif TEST == 2
OPCODE = $8e
TARGET = $0001
MASK = $ff
sprite_row .byte 51
        .elsif TEST == 3
OPCODE = $ad                    ; lda
TARGET = $de00
MASK = $ff
        .else
OPCODE = $ad
TARGET = $d800
MASK = $f0
        .endif

t_wrong .text 13, "WRONG BYTES $", 0
t_list  .text 13, "SETTING CYCLE WANTED FOUND", 0

        .else
; ---------------------------------------------------------------------------
; Writes a byte to a write-only register of the SID and counts the passes of a
; 13-cycle loop until it no longer reads back, three times. A = 0 for a pass:
; the byte stays for SID_PASSES passes or more each time.
;
; The limit is the release's, and it is this test's weak point: how long the
; byte stays depends on the chip and varies widely. Measured with this program:
; a real C64 never lost it ($FFFF), an 8580 in a socket of the C64 Ultimate
; kept it for about 540 passes, the C64 Ultimate's own SID for 19 to 21, and a
; 6581 in a socket of the C64 Ultimate for 1, which fails. That 6581 has not
; been measured in a real C64, so whether the chip or the socket lost the byte
; is open, and so is whether every sound 6581 reaches the limit.
sid_test
        lda #0
        sta index
st_run  lda #$a5
        sta $d400
        ldx #0
        ldy #0
-       lda $d400
        cmp #$a5
        bne +
        inx
        bne -
        iny
        bne -
        dex                     ; it never went: $FFFF
        dey
+       txa
        ldx index
        sta fade,x
        tya
        sta fade+1,x
        inx
        inx
        stx index
        cpx #6
        bne st_run
        lda #0
        sta $d400
        ldx #0
-       lda fade+1,x
        bne +
        lda fade,x
        cmp #SID_PASSES
        bcc st_fail
+       inx
        inx
        cpx #6
        bne -
        lda #0
        rts
st_fail lda #1
        rts

fade    .fill 6, 0
t_passes .text 13, "LOOP PASSES $", 0
        .endif

; ---------------------------------------------------------------------------
t_name  .text "HANGMAN SUITE: "
        .if TEST == 1
        .text "RAM AT $0000"
        .elsif TEST == 2
        .text "RAM AT $0001"
        .elsif TEST == 3
        .text "OPEN BUS AT $DE00"
        .elsif TEST == 4
        .text "COLOUR RAM"
        .else
        .text "SID BUS"
        .endif
        .byte 0
t_cycles .text 13, "CYCLES PER LINE $", 0
t_pass  .text 13, 13, "PASSED", 0
t_fail  .text 13, 13, "FAILED", 0
t_timing .text 13, 13, "FAILED: CYCLE POSITION NOT CONFIRMED", 0

verdict .byte 0
timing  .byte 0                 ; 2: the timing check failed, nothing was judged
wrong   .byte 0
hard    .byte 0                 ; a wrong byte is more than one faded bit
ncyc    .byte 0                 ; cycles per line
nend    .byte 0                 ; ncyc + 1
p0      .byte 0                 ; the cycle of sprite 0's pointer access
ddr     .byte 0
rega    .byte 0
regx    .byte 0
regy    .byte 0
setting .byte 0
line    .byte 0
d011    .byte 0
counter .byte 0                 ; the refresh counter at the line's first refresh access
delay   .byte 0
odd     .byte 0
done    .byte 0
timeout .byte 0
got     .byte 0
cycle   .byte 0
step    .byte 0
index   .byte 0
tmp     .byte 0
tmp2    .byte 0

        .cerror * > SPRITES, "the program reaches the sprite data"
