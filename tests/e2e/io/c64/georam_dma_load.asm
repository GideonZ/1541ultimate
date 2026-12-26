; Stimulus for georam_dma_load_test.py: ask a GeoRAM for two of its pages.
;
; A GeoRAM shows one page of 256 bytes at $DE00 and takes the page number at
; $DFFE and the 16K block at $DFFF. The program writes one byte to page 0 and
; another to page 1 and reads both back. Without a GeoRAM nothing keeps a byte
; at $DE00.
;
; It waits half a second first. After a DMA load the firmware puts the GeoRAM
; back once it has seen the loader switch itself off, which is some time after
; the program has started (#400).

GEORAM_WINDOW = $de00
GEORAM_PAGE   = $dffe
GEORAM_BLOCK  = $dfff

done        = $c000             ; DONE_MARK once the two bytes below are valid
page_0_read = $c001
page_1_read = $c002

DONE_MARK   = $a5
PAGE_0_BYTE = $5a
PAGE_1_BYTE = $c3

JIFFIES      = $a2
WAIT_JIFFIES = 30

*=$0801
        .word basic_end, 10
        .null $9e, format("%d", start)
basic_end:
        .word 0

start:
        lda JIFFIES
        clc
        adc #WAIT_JIFFIES
-       cmp JIFFIES
        bne -
        lda #0
        sta GEORAM_BLOCK
        sta GEORAM_PAGE
        lda #PAGE_0_BYTE
        sta GEORAM_WINDOW
        lda #1
        sta GEORAM_PAGE
        lda #PAGE_1_BYTE
        sta GEORAM_WINDOW
        lda #0
        sta GEORAM_PAGE
        lda GEORAM_WINDOW
        sta page_0_read
        lda #1
        sta GEORAM_PAGE
        lda GEORAM_WINDOW
        sta page_1_read
        lda #DONE_MARK
        sta done
        rts
