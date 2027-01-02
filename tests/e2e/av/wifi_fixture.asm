; Test pictures for the Wi-Fi stream and screenshot suites. The host picks the
; picture by writing a mode byte at $C002 once $C000 holds $A5.
;
;   0  colour bars: text cells of reverse spaces, colour RAM = column AND 15,
;      border and background black. Static: no interrupt, no cursor.
;   1  flip: display off, so the whole picture is the border colour, which
;      alternates between red and green at raster line 10 of every frame, which
;      no picture shows: an NTSC one ends at line 6, a PAL one starts after
;      line 15. A picture that is not one colour is two frames in one.
;   2  noise: multicolour bitmap at $2000, matrix at $0c00 and colour RAM, all
;      written by the host before the mode is set.
;
; $C001 counts frames.

*=$0801
        .word basic_end
        .word 10
        .byte $9e
        .text format("%4d", start)
        .byte 0
basic_end:
        .word 0

mode    = $c002
screen  = $0400
colour  = $d800
ptr     = $fb

start:
        sei
        lda #$37
        sta $01
        lda #0
        sta $d020
        sta $d021
        sta $c001
        sta $c002
        sta flip
        lda #$7f
        sta $dc0d
        sta $dd0d
        lda $dc0d
        lda $dd0d
        lda #0
        sta $d01a
        lda #$1b
        sta $d011
        lda #$08
        sta $d016
        lda #$15
        sta $d018
        lda #<screen
        sta ptr
        lda #>screen
        sta ptr+1
        lda #$a0
        jsr fill_page_set
        lda #<colour
        sta ptr
        lda #>colour
        sta ptr+1
        lda #25
        sta rows
row:
        ldx #0
col:
        txa
        and #$0f
        ldy #0
        sta (ptr),y
        inc ptr
        bne +
        inc ptr+1
+
        inx
        cpx #40
        bne col
        dec rows
        bne row
        lda #$a5
        sta $c000

frame:
        lda $d012
        cmp #10
        bne frame
        lda $d011       ; line 266 has the same low byte
        bmi frame
        inc $c001
        lda mode
        beq bars
        cmp #1
        beq flipper
        lda #$3b
        sta $d011
        lda #$18
        sta $d016
        lda #$38
        sta $d018
        lda #0
        sta $d020
        sta $d021
        jmp passed
bars:
        lda #$1b
        sta $d011
        lda #$08
        sta $d016
        lda #$15
        sta $d018
        lda #0
        sta $d020
        sta $d021
        jmp passed
flipper:
        lda #$0b
        sta $d011
        lda #$08
        sta $d016
        lda #$15
        sta $d018
        lda flip
        eor #1
        sta flip
        tax
        lda flip_colours,x
        sta $d020
        sta $d021
passed:
        lda $d012
        cmp #10
        beq passed
        jmp frame

; Fills 1000 bytes from (ptr) with A.
fill_page_set:
        ldy #0
        ldx #3
fill_pages:
        sta (ptr),y
        iny
        bne fill_pages
        inc ptr+1
        dex
        bne fill_pages
fill_tail:
        sta (ptr),y
        iny
        cpy #232
        bne fill_tail
        rts

flip_colours:
        .byte 2, 5
flip:   .byte 0
rows:   .byte 0
