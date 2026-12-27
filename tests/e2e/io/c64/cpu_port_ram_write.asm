; Stimulus for cpu_port_ram_write_test.py: writes $00 and $01 while every byte
; the VIC-II can fetch in the first half of a cycle is the same marker.
;
; With the screen blanked and the sprites off, the VIC-II fetches three things:
; the idle byte at $3FFF, the DRAM refresh addresses $3F00-$3FFF, and the sprite
; pointers at $07F8-$07FF. All three hold the marker, so the byte on the bus does
; not depend on the raster position of the write.
;
; The host sets marker, then a new round number in request. The program answers
; by copying that number to done, after the two writes.

request = $c000                 ; round number, written by the host
marker  = $c001                 ; the byte the VIC-II is to fetch, from the host
done    = $c002                 ; round number the program has completed
ddr     = $c003                 ; what the CPU read from $00 after the writes
port    = $c004                 ; what the CPU read from $01 after the writes

DDR_VALUE  = $2f                ; the KERNAL's own values, so banking and the
PORT_VALUE = $37                ; cassette lines stay as they are

*=$0801
        .word basic_end, 10
        .null $9e, format("%d", start)
basic_end:
        .word 0

start:
        sei
        lda #0
        sta request
        sta done
        sta $d015               ; sprites off
        lda $dd00
        ora #$03
        sta $dd00               ; VIC-II bank 0
        lda #$15
        sta $d018               ; screen at $0400
        lda #$0b
        sta $d011               ; screen blanked, from the next frame on
        ldx #2
frame:
        bit $d011
        bpl frame
-       bit $d011
        bmi -
        dex
        bne frame

wait:
        lda request
        cmp done
        beq wait
        tay

        lda marker
        ldx #0
-       sta $3f00,x
        inx
        bne -
        ldx #7
-       sta $07f8,x
        dex
        bpl -

        lda #DDR_VALUE
        sta $00
        lda #PORT_VALUE
        sta $01

        lda $00
        sta ddr
        lda $01
        sta port
        sty done
        jmp wait
