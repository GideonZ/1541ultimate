; Init and play for sid_player_keys_test.py. init records the song it was called with
; (0 for song 1) and how often it was called, play counts its calls. The SID player calls
; init again for every song that the keys select.

*=$1000
init:
        sta song
        inc inits
        lda #0
        sta calls
        sta calls+1
        rts

*=$1040
play:
        inc calls
        bne +
        inc calls+1
+       rts

*=$1080
calls:
        .word 0
song:
        .byte $ff
inits:
        .byte 0
