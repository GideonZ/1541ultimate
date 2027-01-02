; Cartridge probe for action_replay_cartridge_test.py.
;
; Bank 0 of the generated cartridge copies this to $0800 and runs it from RAM,
; because a write to $DE00 can replace the ROM. $0800 is RAM in Ultimax mode too. It stores what it reads at
; RESULTS and up, sets DONE, and ends in the KERNAL's reset routine with the
; cartridge disabled. The KERNAL's RAM test leaves $C800 alone, so the results
; are still there when BASIC is up.
;
; BANKS is the number of 8K ROM banks. RAM_BANKS is the number of 8K RAM banks;
; above 1, AllowBank in $DE01 is set first (Retro Replay).

        .cpu "6502"

ROML_ROW  = RESULTS + $00       ; $9FF0 of each bank
ROMH_ROW  = RESULTS + $08       ; $BFF0 of each bank in 16K mode
IO2_ROW   = RESULTS + $10       ; $DFF0 of each bank
SUM_LO    = RESULTS + $18       ; 16-bit sum of the 8K of each bank
SUM_HI    = RESULTS + $20
RAM_ROW   = RESULTS + $28       ; $9FF1 of each cartridge RAM bank
IO2_RAM   = RESULTS + $30       ; $DFF1 of each cartridge RAM bank
PROBES    = RESULTS + $38
DONE      = RESULTS + $3f

pointer   = $fb
sum       = $fd

        * = $0800

        ldx #BANKS-1
next_bank
        lda bank_select,x
        sta $de00
        lda $9ff0
        sta ROML_ROW,x
        lda $dff0
        sta IO2_ROW,x
        lda bank_select,x
        ora #$01                ; GAME low as well: 16K mode
        sta $de00
        lda $bff0
        sta ROMH_ROW,x
        lda bank_select,x
        sta $de00

        lda #$00
        sta pointer
        sta sum
        sta sum+1
        lda #$80
        sta pointer+1
        ldy #$00
add_byte
        lda (pointer),y
        clc
        adc sum
        sta sum
        bcc no_carry
        inc sum+1
no_carry
        iny
        bne add_byte
        inc pointer+1
        lda pointer+1
        cmp #$a0
        bne add_byte
        lda sum
        sta SUM_LO,x
        lda sum+1
        sta SUM_HI,x
        dex
        bpl next_bank

        .if RAM_BANKS > 1
        lda #$02                ; AllowBank
        sta $de01
        .endif
        ldx #RAM_BANKS-1
write_ram
        lda bank_select,x
        ora #$23                ; cartridge RAM at $8000 in Ultimax mode; VICE's Retro
        sta $de00               ; Replay takes no write at $8000 in 8K mode
        txa
        ora #RAM_MARK
        sta $9ff1
        dex
        bpl write_ram
        lda #$00                ; ROM at $8000: this write reaches the C64's RAM only
        sta $de00
        lda #C64_RAM_MARK
        sta $9ff1
        ldx #RAM_BANKS-1
read_ram
        lda bank_select,x
        ora #$20                ; the same RAM in 8K mode
        sta $de00
        lda $9ff1
        sta RAM_ROW,x
        lda $dff1
        sta IO2_RAM,x
        dex
        bpl read_ram

        lda #$02                ; EXROM and GAME high, register still enabled
        sta $de00
        lda $9ff1
        sta PROBES
        lda #$00
        sta $de00
        lda $9ff0
        sta PROBES+1
        lda #$06                ; bit 2 disables the cartridge until a reset
        sta $de00
        lda $9ff1
        sta PROBES+2
        lda #$00
        sta $de00
        lda $9ff1
        sta PROBES+3

        lda #$01
        sta DONE
        jmp $fce2

; $DE00 bits 7, 4 and 3 are the bank number.
bank_select
        .byte $00, $08, $10, $18, $80, $88, $90, $98
