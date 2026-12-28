;-----------------------------------------------------------------------
; FILE relocator.asm
;
; Written by Wilfred Bos
;
; Copyright (c) 2009 - 2026 Wilfred Bos / Gideon Zweijtzer
;
; DESCRIPTION
;   Relocates code to specified address.
;-----------------------------------------------------------------------

; ZERO PAGE ADDRESSES
START_LO = $aa
START_HI = $ab
END_LO = $ac
END_HI = $ad
BASE_PAGE = $ae

ZERO_PAGE_ADDRESSES_RELOC = [
    START_LO,
    START_HI,
    END_LO,
    END_HI,
    BASE_PAGE
]

; 6502 opcodes that need special handling when determining the instruction size
OPCODE_JSR = $20                    ; JSR abs, 3 bytes, while BRK, RTI and RTS with the same size bits are 1 byte
OPCODE_BIT_ABS = $2c                ; BIT abs, 3 bytes, used as substitute for JSR
OPCODE_NOP_ZP = $04                 ; NOP zp, 2 bytes, used as substitute for the immediate opcodes below

; the instruction size only depends on bit 7, bbb (bits 4-2) and bit 0 of the opcode
SIZE_BITS_MASK = %10011101
BBB_MASK = %00011100

; size bits of the immediate opcodes $80, $82, $a0, $a2, $c0, $c2, $e0, $e2 (NOP, NOP, LDY, LDX, CPY, NOP, CPX, NOP)
IMMEDIATE_SIZE_BITS = $80 & SIZE_BITS_MASK

ABSOLUTE_HI_OFFSET = 2              ; offset of the hi-byte of the address in a 3 byte instruction
NO_RELOC_PAGE = $d0                 ; addresses from this page and up point to I/O or ROM and are not relocated

; relocateCode
;   input:
;   - START_LO/START_HI begin address of the code, the code must be assembled for page $00
;   - END_LO/END_HI end address of the code (exclusive)
;   - START_HI is used as the page to relocate the code to
relocateCode    lda START_HI
                sta BASE_PAGE

-               ldy #$00
                jsr readAddress     ; AC = opcode
                cmp #OPCODE_JSR
                bne +
                lda #OPCODE_BIT_ABS
+               and #SIZE_BITS_MASK
                cmp #IMMEDIATE_SIZE_BITS
                bne +
                lda #OPCODE_NOP_ZP
+               lsr                 ; carry = bit 0
                and #BBB_MASK >> 1
                adc #$00            ; index = bbb * 2 + bit 0
                tax
                ldy opcodeSizes,x   ; YR = instruction size - 1
                cpy #ABSOLUTE_HI_OFFSET
                bne +               ; only instructions with an absolute address need to be relocated
                jsr relocAddress

+               tya                 ; advance START to the next instruction
                sec
                adc START_LO
                sta START_LO
                bcc +
                inc START_HI

+               cmp END_LO          ; AC = START_LO
                lda START_HI
                sbc END_HI
                bcc -               ; repeat while START < END
skipReloc       rts

; relocByte
;   input:
;   - AC/YR hi/lo-byte of the offset, relative to BASE_PAGE, of the hi-byte to relocate
;   output: XR preserved
relocByte       clc
                adc BASE_PAGE
                sta START_HI
                sty START_LO
                ldy #$00

; relocAddress
;   add BASE_PAGE to the hi-byte at (START_LO),y, unless it points to I/O or ROM
;   output: XR, YR preserved
relocAddress    jsr readAddress
                cmp #NO_RELOC_PAGE
                bcs skipReloc
                adc BASE_PAGE       ; carry is clear
                jmp writeAddress

; opcodeSizes
;   instruction size - 1, indexed by bbb * 2 + bit 0 of the opcode
;   - bit 1 does not matter, except for the JAM opcodes $12, $32, ... $f2 (seen as 2 bytes)
;   - bits 6-5 do not matter, except for JSR which is handled separately
;   - bit 7 only matters for bbb = 000 with bit 0 cleared, which is handled separately (immediate opcodes)
;   - each row holds the size for an even opcode (bit 0 clear) followed by the size for an
;     odd opcode (bit 0 set), the comments list the addressing modes in the same order
opcodeSizes     .byte 0, 1          ; bbb = 000: BRK/RTI/RTS,     (zp,x)
                .byte 1, 1          ; bbb = 001: zp,              zp
                .byte 0, 1          ; bbb = 010: implied/accu,    #imm
                .byte 2, 2          ; bbb = 011: abs,             abs
                .byte 1, 1          ; bbb = 100: branch,          (zp),y
                .byte 1, 1          ; bbb = 101: zp,x/zp,y,       zp,x/zp,y
                .byte 0, 2          ; bbb = 110: implied,         abs,y
                .byte 2, 2          ; bbb = 111: abs,x/abs,y,     abs,x/abs,y
