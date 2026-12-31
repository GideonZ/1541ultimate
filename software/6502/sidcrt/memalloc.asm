;-----------------------------------------------------------------------
; FILE memalloc.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Calculates the locations in memory for the player, screen and charrom
;   and for advanced player.
;
;   All locations, sizes and offsets are in pages (hi-byte of the address).
;   A location of $00 means that there is no room for it.
;-----------------------------------------------------------------------

; CONSTANTS
SIZE_CHARROM = $04
SIZE_SCREEN = $04
SIZE_PLAYER = $02
SIZE_PLAYER_SCREEN = SIZE_PLAYER + SIZE_SCREEN
SIZE_ALL = SIZE_PLAYER + SIZE_SCREEN + SIZE_CHARROM

CHARROM_DEFAULT = $10                   ; CHARROM_LOCATION value for the character ROM as seen by the VIC, so no copy is needed

; offsets in the SID header (see sidcrt.asm)
HEADER_FREE_PAGE_BASE = $78             ; start page of the free memory area (PSID startPage)
HEADER_FREE_PAGE_SIZE = $79             ; number of pages of the free memory area (PSID pageLength)
HEADER_LOAD_ADDRESS_HI = $09            ; hi-byte of the load address
HEADER_LOAD_END_LO = $7e                ; lo-byte of the load end address
HEADER_LOAD_END_HI = $7f                ; hi-byte of the load end address

; memory pages
FIRST_FREE_PAGE = $04                   ; $0000-$03ff is used by the system
DEFAULT_SCREEN_PAGE = $04               ; $0400, default screen memory
BASIC_START_PAGE = $08                  ; $0800, start of BASIC programs
BASIC_ROM_PAGE = $a0                    ; $a000-$bfff, BASIC ROM
HIGH_RAM_PAGE = $c0                     ; $c000-$cfff, RAM between BASIC ROM and I/O
IO_PAGE = $d0                           ; $d000-$dfff, I/O
PLAYER_BELOW_IO_PAGE = IO_PAGE - SIZE_PLAYER    ; $ce00, player in the last pages below I/O
CHARROM_UNDER_IO_PAGE = $d8             ; $d800, character set in the RAM under I/O
SCREEN_UNDER_IO_PAGE = $dc              ; $dc00, screen in the RAM under I/O
CHARROM_TOP_PAGE = $f8                  ; $f800, character set at the top of memory
SCREEN_TOP_PAGE = $fc                   ; $fc00, screen at the top of memory

; VIC banks (16K each), in VIC bank 0 and 2 the VIC sees the character ROM at bank + $1000-$1fff
VIC_BANK0 = $00
VIC_BANK1 = $40
VIC_BANK2 = $80
VIC_BANK3 = $c0
VIC_BANK_SIZE = $40

; offsets within a VIC bank
OFFSET_BELOW_CHARROM = $0c              ; bank + $0c00, the 1K just below the character ROM
OFFSET_ABOVE_CHARROM = $20              ; bank + $2000, directly above the character ROM
OFFSET_LAST_SCREEN = VIC_BANK_SIZE - SIZE_SCREEN    ; bank + $3c00, the last screen location in the VIC bank

; masks for page values, the areas are aligned to $0200 so bit 0 is zero
ALIGN_1K_MASK = $02                     ; bits that are zero when aligned to 1K (screen)
ALIGN_2K_MASK = $06                     ; bits that are zero when aligned to 2K (character set)
BLOCK_4K_MASK = $f0                     ; rounds down to a 4K boundary

; ZERO PAGE ADDRESSES
LOAD_ADDRESS = $ba        ; hi-byte of load address of SID
LOAD_END_ADDRESS = $bb    ; hi-byte of load end address of SID (rounded up)

TEMP = $bc

BANK = $bd
LOOP_INDEX = $be
LOOP_END_INDEX = $bf

PAGE_START = $aa
PAGE_SIZE = $ab
PAGE_END = $ac

ZERO_PAGE_ADDRESSES_MEMALLOC = [
    LOAD_ADDRESS,
    LOAD_END_ADDRESS,
    TEMP,
    BANK,
    LOOP_INDEX,
    LOOP_END_INDEX,
    PAGE_START,
    PAGE_SIZE,
    PAGE_END
]

; Note: readHeader preserves YR and C and sets N/Z from AC, some routines below rely on that.

; =========== PLAYER, SCREEN AND CHARROM LOCATION CALCULATION ==================

readLoadAddresses
                ldy #HEADER_LOAD_END_LO
                jsr readHeader
                cmp #$01                        ; C = 1 when the load end address is not page aligned
                iny                             ; HEADER_LOAD_END_HI
                jsr readHeader
                adc #$00                        ; round up to the next page
                bne +
                lda #$ff                        ; page $00 here means the tune reaches $FFxx: the end wrapped at $10000
+               sta LOAD_END_ADDRESS

                ldy #HEADER_LOAD_ADDRESS_HI
                jsr readHeader
                sta LOAD_ADDRESS
                rts

; getFallbackPlayerPage
;   output: AC - player page when $0800-$09ff, $0400-$05ff or $ce00-$cfff is free, otherwise $00
getFallbackPlayerPage
                lda LOAD_ADDRESS
                cmp #BASIC_START_PAGE + SIZE_PLAYER     ; tune starts at or after $0a00?
                lda #BASIC_START_PAGE           ; player at $0800, keeps $0400-$07ff free for the screen
                bcs +
                lda LOAD_ADDRESS
                cmp #DEFAULT_SCREEN_PAGE + SIZE_PLAYER  ; tune starts at or after $0600?
                lda #DEFAULT_SCREEN_PAGE
                bcs +
                lda LOAD_END_ADDRESS
                cmp #PLAYER_BELOW_IO_PAGE + 1   ; tune ends at or before $ce00?
                lda #PLAYER_BELOW_IO_PAGE
                bcc +
                lda #$00                        ; neither player area is free
+
playerLocFound  rts

; calcPlayerScreenLocForRelocArea
;   determine the locations based on the free page area in the SID header
calcPlayerScreenLocForRelocArea
                jsr getFreePageBase
                sta PAGE_START
                jsr getFreePageSize
                sta PAGE_SIZE
                cmp #SIZE_PLAYER + 1
                bcc calcSmallestPlayerLocation  ; too small

                clc
                adc PAGE_START
                sta PAGE_END

                lda PAGE_START
                lsr                             ; C = 1 when the area starts at an odd page
                bcc +
                inc PAGE_START                  ; align to block of $0200
                dec PAGE_SIZE
+
                lda #$00
                sta PLAYER_LOCATION

                lda #VIC_BANK0 + FIRST_FREE_PAGE
                jsr checkAreaDefaultCharSet
                lda PLAYER_LOCATION
                bne playerLocFound

                lda #VIC_BANK2
                jsr checkAreaDefaultCharSet
                lda PLAYER_LOCATION
                bne playerLocFound

                lda #VIC_BANK1
                jsr checkAreaWithCharSet
                lda PLAYER_LOCATION
                bne playerLocFound

                lda #VIC_BANK3
                jsr checkAreaWithCharSet
                lda PLAYER_LOCATION
                bne playerLocFound
                ; no location found, fall through

; calcSmallestPlayerLocation
;   fallback when there is no room for the player and screen together in the free page area,
;   the player gets priority over the screen. The screen is placed outside the load range then:
;   at $0400 or at the top of memory when the advanced player can still be installed, otherwise
;   in the RAM under I/O, which is used by fewer tunes than other memory (e.g. $e000-$ffff is
;   used for depacking).
calcSmallestPlayerLocation
                jsr readLoadAddresses

                ldx #$00                        ; XR = 0: prefer the RAM under I/O for the screen
                jsr getFreePageSize
                cmp #SIZE_PLAYER                ; does the player fit in the free page area?
                bcc smallestPlayer
                sbc EXTRA_PLAYER_SIZE           ; C = 1
                bcc +
                cmp #SIZE_PLAYER
                bcc +
                dex                             ; XR = $ff: the advanced player fits next to the player
+
                jsr getFreePageBase             ; set player location to start of free page area
                bne storePlayer                 ; always, the free page base is not zero here

; entry point for tunes without free pages, where the memory outside the load range is free
smallestFallback
                ldx #$ff                        ; prefer the top of memory, so the advanced player can be used
smallestPlayer
                jsr getFallbackPlayerPage
storePlayer
                sta PLAYER_LOCATION

                ; find a screen location that the tune and the player don't use
                txa
                bne tryDefaultScreen            ; the advanced player can be used: prefer $0400 and the top

                ; screen in the RAM under I/O, the advanced player can't be used then
                lda LOAD_END_ADDRESS
                cmp #IO_PAGE + 1                ; tune ends at or before $d000?
                bcc screenUnderIo
                lda LOAD_ADDRESS
                cmp #CHARROM_UNDER_IO_PAGE + SIZE_CHARROM + SIZE_SCREEN     ; tune starts at or after $e000?
                bcs screenUnderIo

tryDefaultScreen
                ; screen at $0400 with the default character ROM
                lda LOAD_ADDRESS
                cmp #DEFAULT_SCREEN_PAGE + SIZE_SCREEN  ; tune starts at or after $0800?
                bcc +
                lda PLAYER_LOCATION
                sbc #DEFAULT_SCREEN_PAGE - SIZE_PLAYER + 1      ; C = 1, A = player - $03
                cmp #SIZE_SCREEN + SIZE_PLAYER - 1      ; player at $0300-$0700 overlaps $0400-$07ff
                bcc +
                ldx #DEFAULT_SCREEN_PAGE
                ldy #CHARROM_DEFAULT
                bne setScreenLocations          ; always
+
                ; screen at the top of memory
                ldx #SCREEN_TOP_PAGE
                ldy #CHARROM_TOP_PAGE
                lda LOAD_END_ADDRESS
                cmp #CHARROM_TOP_PAGE + 1       ; tune ends at or before $f800?
                bcc setScreenLocations

                ldx #$00                        ; no screen
                ldy #CHARROM_DEFAULT
                lda LOAD_ADDRESS
                cmp #CHARROM_UNDER_IO_PAGE + SIZE_CHARROM + SIZE_SCREEN     ; tune starts at or after $e000?
                bcc setScreenLocations
screenUnderIo   ldx #SCREEN_UNDER_IO_PAGE
                ldy #CHARROM_UNDER_IO_PAGE
                bne setScreenLocations          ; always

; A: player page, X: screen page, Y: charrom page
setLocations    sta PLAYER_LOCATION
setScreenLocations
                stx SCREEN_LOCATION
                sty CHARROM_LOCATION
                rts

; calcPlayerLocations
;   determine the locations based on the load area of the tune
calcPlayerLocations
                jsr readLoadAddresses

                jsr isRsid
                bne noBasic
                jsr isBasic
                bne noBasic

                ; BASIC tune: the variables and strings of the program use the memory up to $a000,
                ; mark it as used so that calcExtraPlayerLocation doesn't install the advanced player there
                ldx LOAD_END_ADDRESS
                cpx #BASIC_ROM_PAGE + 1
                bcs +
                ldx #BASIC_ROM_PAGE
                stx LOAD_END_ADDRESS
+
                ; always remap the screen, since BASIC programs may write to the default screen
                lda #PLAYER_BELOW_IO_PAGE
                cpx #PLAYER_BELOW_IO_PAGE + 1   ; tune ends at or before $ce00?
                bcc highScreen
lowPlayerHighScreen
                lda #DEFAULT_SCREEN_PAGE        ; player at $0400, the screen is moved to the top of memory
highScreen      ldx #SCREEN_TOP_PAGE
                ldy #CHARROM_TOP_PAGE
                bne setLocations

noBasic         ldy #CHARROM_DEFAULT            ; prefer the default character ROM
                lda LOAD_END_ADDRESS
                cmp #VIC_BANK2 + 1              ; tune ends at or before $8000?
                bcs +
                lda #VIC_BANK2 + OFFSET_ABOVE_CHARROM - SIZE_PLAYER     ; player at $9e00
                ldx #VIC_BANK2 + OFFSET_BELOW_CHARROM                   ; screen at $8c00
                bne setLocations
+
                cmp #VIC_BANK2 + OFFSET_LAST_SCREEN + 1                 ; tune ends at or before $bc00?
                bcs +
                lda #HIGH_RAM_PAGE                                      ; player at $c000
                ldx #VIC_BANK2 + OFFSET_LAST_SCREEN                     ; screen at $bc00
                bne setLocations
+
                ldx LOAD_ADDRESS
                cpx #BASIC_START_PAGE + SIZE_PLAYER     ; tune starts at or after $0a00?
                bcc +
                lda #BASIC_START_PAGE           ; player at $0800
                ldx #DEFAULT_SCREEN_PAGE        ; screen at $0400
                bne setLocations
+
                cmp #CHARROM_TOP_PAGE + 1       ; rounded end <= $f800 leaves room for charset and screen
                bcs +
                cpx #DEFAULT_SCREEN_PAGE + SIZE_PLAYER  ; is $0400-$05ff free for the player?
                bcs lowPlayerHighScreen
+
                jmp smallestFallback            ; the tune starts below $0a00, find a player and a screen around it

; checkAreaDefaultCharSet
;   try to fit the player and screen in the free page area within VIC bank 0 or 2, so that
;   the default character ROM can be used. The screen can not be placed at bank + $1000-$1fff
;   where the VIC sees the character ROM.
;   input: AC - lowest page to use in the VIC bank
;          PAGE_START, PAGE_SIZE, PAGE_END - the free page area
checkAreaDefaultCharSet
                sta LOOP_INDEX
                and #BLOCK_4K_MASK
                sta BANK
                ; try to place the player and screen below the character ROM
                clc
                adc #OFFSET_BELOW_CHARROM       ; A = bank + $0c00
                cmp PAGE_START
                bcc aboveCharRom                ; the area starts above bank + $0c00
                lda PAGE_SIZE
                cmp #SIZE_PLAYER_SCREEN
                bcc aboveCharRom

                lda PAGE_START
                cmp LOOP_INDEX
                bcc +
                sta LOOP_INDEX                  ; start at PAGE_START when it is at or above LOOP_INDEX
                bcs setLocationsDefaultChar     ; always
+
                lda LOOP_INDEX
                adc #SIZE_PLAYER_SCREEN - 1     ; C = 0, check if LOOP_INDEX + SIZE_PLAYER_SCREEN <= PAGE_END
                cmp PAGE_END
                bcc setLocationsDefaultChar

aboveCharRom
                ; try to place the player and screen above the character ROM, where the player
                ; may start at bank + $1e00 (the CPU does not see the character ROM)
                lda BANK
                clc
                adc #OFFSET_ABOVE_CHARROM - SIZE_PLAYER     ; A = bank + $1e00
                sta LOOP_INDEX
                cmp PAGE_START
                bcc +                           ; the area starts above bank + $1e00

                ; the area starts at or below bank + $1e00, start at bank + $1e00 when the area ends at or after bank + $2400
                adc #SIZE_PLAYER_SCREEN - 1     ; C = 1, A = bank + $2400
                cmp PAGE_END
                beq setLocationsDefaultChar
                bcc setLocationsDefaultChar

                lda PAGE_START
                cmp LOOP_INDEX
                beq checkAboveSize              ; the area starts at bank + $1e00 (only when PAGE_END wrapped at $10000)
noFitAboveCharRom
                rts
+
                adc #OFFSET_LAST_SCREEN - (OFFSET_ABOVE_CHARROM - SIZE_PLAYER)  ; C = 0, A = bank + $3c00
                cmp PAGE_START
                bcc noFitAboveCharRom           ; the area starts above bank + $3c00
checkAboveSize  lda PAGE_SIZE
                cmp #SIZE_PLAYER_SCREEN
                bcc noFitAboveCharRom
                lda PAGE_START
                sta LOOP_INDEX

; setLocationsDefaultChar
;   place the player and the 1K aligned screen at LOOP_INDEX
setLocationsDefaultChar
                lda LOOP_INDEX
                tax                             ; XR = player
                tay                             ; YR = screen
                and #ALIGN_1K_MASK
                bne +
                .rept SIZE_SCREEN               ; screen first, then the player
                inx
                .next
                bne ++                          ; always
+
                .rept SIZE_PLAYER               ; player first, then the screen
                iny
                .next
+
                stx PLAYER_LOCATION
                sty SCREEN_LOCATION
                lda #CHARROM_DEFAULT
                sta CHARROM_LOCATION
                rts

; checkAreaWithCharSet
;   try to fit the player, screen and a copy of the character ROM in the free page area
;   within VIC bank 1 or 3
;   input: AC - start of the VIC bank
;          PAGE_START, PAGE_SIZE, PAGE_END - the free page area
checkAreaWithCharSet
                sta LOOP_INDEX
                lda PAGE_START
                cmp LOOP_INDEX
                bcs +                           ; the area starts in the VIC bank

                ; the area starts below the VIC bank, use the start of the VIC bank
                lda LOOP_INDEX
                adc #SIZE_ALL - 1               ; C = 0, check if LOOP_INDEX + SIZE_ALL <= PAGE_END
                cmp PAGE_END
                bcs noCharSetArea
                lda LOOP_INDEX
                bcc placeCharSetAreas           ; always
+
                sbc LOOP_INDEX                  ; C = 1, A = offset of PAGE_START in the VIC bank
                cmp #VIC_BANK_SIZE - SIZE_ALL + 1
                bcs noCharSetArea               ; everything must fit in the VIC bank
                lda PAGE_SIZE
                cmp #SIZE_ALL
                bcc noCharSetArea
                lda PAGE_START

placeCharSetAreas
                tay
                and #ALIGN_2K_MASK
                lsr                             ; C = 0
                tax
                tya
                adc charRomOffsets,x
                sta CHARROM_LOCATION
                tya
                adc screenOffsets,x
                sta SCREEN_LOCATION
                tya
                adc playerOffsets,x
                sta PLAYER_LOCATION
noCharSetArea   rts

; offsets from the start of the area, indexed by (start & ALIGN_2K_MASK) / 2, so that the
; screen is 1K aligned and the character set is 2K aligned
;                start & 6 = 0                          2                               4                               6
charRomOffsets  .byte 0,                                SIZE_PLAYER + SIZE_SCREEN,      SIZE_SCREEN,                    SIZE_PLAYER
screenOffsets   .byte SIZE_CHARROM,                     SIZE_PLAYER,                    0,                              SIZE_PLAYER + SIZE_CHARROM
playerOffsets   .byte SIZE_CHARROM + SIZE_SCREEN,       0,                              SIZE_SCREEN + SIZE_CHARROM,     0

getFreePageBase ldy #HEADER_FREE_PAGE_BASE
                jmp readHeader

getFreePageSize ldy #HEADER_FREE_PAGE_SIZE
                jmp readHeader

; =========== ADVANCED PLAYER LOCATION CALCULATION ==================
;
; The advanced player is called with $01 as set by the tune or the player (normally $37), so it
; must be located in RAM that is always visible: $0400-$9fff or $c000-$cfff.

; calcExtraPlayerLocation
;   requires LOAD_ADDRESS and LOAD_END_ADDRESS, which are set by calcPlayerLocations
calcExtraPlayerLocation
                ; first try the area before the load address
                lda #FIRST_FREE_PAGE
                sta LOOP_INDEX

                lda LOAD_ADDRESS
                sec
                sbc EXTRA_PLAYER_SIZE
                bcc noSpaceBeforeLoad
                cmp #FIRST_FREE_PAGE + 1        ; check if end index is higher than begin index
                bcc noSpaceBeforeLoad
                sta LOOP_END_INDEX

                jsr findExtraPlayerLoc
                bne epLocRts

noSpaceBeforeLoad
                ; then try the area between the load end address and I/O
                lda LOAD_END_ADDRESS
                sta LOOP_INDEX

                lda #IO_PAGE
                sec
                sbc EXTRA_PLAYER_SIZE
                sta LOOP_END_INDEX

                cmp LOOP_INDEX
                bcs findExtraPlayerLoc
                bcc noExtraPlayer               ; always

calcExtraPlayerLocForRelocArea
                jsr getFreePageBase
                sta LOOP_INDEX

                jsr getFreePageSize
                sec
                sbc EXTRA_PLAYER_SIZE
                bcc noExtraPlayer
                beq noExtraPlayer
                clc
                adc LOOP_INDEX
                sta LOOP_END_INDEX

; findExtraPlayerLoc
;   find the first location from LOOP_INDEX up to and including LOOP_END_INDEX
;   output: Z = 0 when the location is found
findExtraPlayerLoc
                jsr checkIfAllFit
                bne checkNext

                lda LOOP_INDEX
                clc
                adc EXTRA_PLAYER_SIZE
                bcs checkNext                   ; the advanced player would cross $ffff
                cmp #BASIC_ROM_PAGE + 1         ; is end of advanced player before BASIC ROM location?
                bcc epLocFound

                ; now check if the advanced player can be installed between $C000-$D000
                cmp #IO_PAGE + 1
                bcs checkNext
                lda LOOP_INDEX
                cmp #HIGH_RAM_PAGE
                bcc checkNext
epLocFound
                ; advanced player location found
                lda LOOP_INDEX
                sta EXTRA_PLAYER_LOCATION
epLocRts        rts

checkNext       inc LOOP_INDEX
                lda LOOP_INDEX
                cmp LOOP_END_INDEX
                bcc findExtraPlayerLoc
                beq findExtraPlayerLoc

noExtraPlayer   lda #$00                ; advanced player is not possible
                sta EXTRA_PLAYER_LOCATION
                rts

; checkIfAllFit
;   output: Z = 1 when the advanced player at LOOP_INDEX does not overlap the player, screen and charrom
checkIfAllFit   lda PLAYER_LOCATION
                ldx #SIZE_PLAYER
                jsr checkIfItFits
                bne fitRts

                lda SCREEN_LOCATION
                beq +               ; skip when there is no screen space
                ldx #SIZE_SCREEN
                jsr checkIfItFits
                bne fitRts
+
                lda CHARROM_LOCATION
                cmp #CHARROM_DEFAULT
                beq fitRts          ; Z = 1, the default character set needs no memory
                ldx #SIZE_CHARROM

; checkIfItFits
;   input: AC - start page of the area, XR - size of the area
;   output: Z = 1 when the advanced player at LOOP_INDEX does not overlap the area
checkIfItFits   stx TEMP
                tay
                sec
                sbc EXTRA_PLAYER_SIZE
                bcc +               ; the area starts below the size of the advanced player
                cmp LOOP_INDEX
                bcs fits            ; the advanced player ends before the area
+
                tya                 ; C = 0
                adc TEMP            ; end of the area
                cmp LOOP_INDEX
                beq fits            ; the advanced player starts after the area
                bcs fitRts          ; Z = 0, overlap
fits            lda #$00
fitRts          rts
