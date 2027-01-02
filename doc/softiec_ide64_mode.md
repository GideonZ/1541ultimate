# Soft-IEC "IDE64 mode": IDEDOS 1581 speeder protocol

Measured in VICE 3.10 (x64sc, true-drive 1581 with the stock CBM ROM `318045-02`, stock
C64 KERNAL) with IDEDOS 0.91 beta 2026-10-11, both the DolphinDOS and the JiffyDOS builds.
Every timing below is from the drive code in IDEDOS bank 1 and the C64 code in the cartridge,
checked against `trace store` logs of both CPUs; the decoded byte streams were compared with
the file and the memory saved (600 of 600 bytes equal, both directions).

Cycle numbers are C64 cycles (PAL 1.015 us, NTSC 0.978 us). "Pull" means drive the line low;
a released line reads high.

## Why

IDEDOS has its own disk speeder for 1541 and 1581 drives, in every build and independent of
the KERNAL. With a stock KERNAL it moves ~94 C64 cycles/byte (10.5 KB/s) against ~1855
(0.5 KB/s) for the standard serial protocol, which is what the soft-IEC drive gets today.
JiffyDOS gives the same ~94 cycles/byte, so the mode only helps machines without JiffyDOS.

## How IDEDOS picks the speeder

LOAD (bank 1 `$8BE0`) and SAVE (`$8DAD`) call the same routine; the file manager (bank 2
`$8732`) identifies drives the same way.

1. `M-R $FFFC, 2` on channel 15, then TALK/`$6F` and three reads. A 1581 answers
   `$24 $AF $0D` (EOI on the `$0D`). IDEDOS takes `$A0 $EA` as a 1541 and `$24 $AF` as a
   1581; anything else means no speeder. The loader also requires EOI by the third byte; the
   manager requires the third byte to be `$0D`.
2. The setting byte `$18CB` bit 5 must be set (the default).
3. OPEN of a direct access buffer: LISTEN, `$F0|sa`, `"#"`, UNLISTEN. `sa` is the highest
   secondary address 14..1 the C64 has no file open on (14 in practice).
4. LISTEN, `$60|sa`, then the drive code (LOAD 218 bytes, SAVE 149 bytes) as data into that
   buffer. No UNLISTEN: the next ATN ends it.
5. LISTEN, `$6F`, then this command, then UNLISTEN; the drive runs it at UNLISTEN:

        "M-E" $05 $02                          run from $0205, inside the command itself
        $A9 sa $20 $29 $90 $20 $11 $9F         LDA #sa; JSR $9029; JSR $9F11 (1581 ROM)
        $69 $03 $48 $98 $48 $60 $00            ADC #3; PHA; TYA; PHA; RTS (into the buffer)
        16-byte table                          at $0214: the nibble table of the code
        $01                                    one parameter byte ($1078)

   LOAD table: `0F 07 0D 05 0B 03 09 01 0E 06 0C 04 0A 02 08 00`
   SAVE table: `80 20 A0 40 C0 60 E0 10 90 30 B0 50 D0 70 F0 00`

   The command is the same for every IDEDOS speeder start; the table tells LOAD from SAVE.
   The `#` channel is never closed by IDEDOS.

The file manager also sends, after the M-R above, `M-E $05 $02 $2C $FC $FF $10 $03 $4C $75
$D5 $4C $CE $94` (BIT $FFFC; BPL +3; JMP $D575 [1541]; JMP $94CE [1581]), which makes the DOS
put its "73,..." version message in the error channel, then reads that message and shows the
drive name from it. A drive that answers the M-R as a 1581 must answer this M-E like "UI"
does (status 73 with its DOS name), not with 98.

## LOAD

IEC sequence (stock KERNAL; IDEDOS's own serial routines for the middle part):

    LISTEN 8, $F0, "name", UNLISTEN          OPEN 0,"name" (KERNAL)
    TALK 8, $60, read 2 bytes                the load address, standard serial
    (no UNTALK: the next ATN ends the talk)
    LISTEN 8, $6F, "M-R" $FC $FF $02, UNLISTEN
    TALK 8, $6F, read $24 $AF $0D(EOI), UNTALK
    LISTEN 8, $FE, "#", UNLISTEN
    LISTEN 8, $6E, 218 bytes of drive code
    LISTEN 8, $6F, M-E command (LOAD table), UNLISTEN
    -- speeder: the rest of the file on channel 0 --
    LISTEN 8, $E0, UNLISTEN                  CLOSE 0 (KERNAL)

The speeder sends the file open on secondary 0 from its current read position, i.e. from the
third byte of the file (the two load address bytes were read over the standard protocol).
Blocks follow the DOS sectors: 252 bytes for the first, 254 for the next, the rest for the
last. The C64 stores the stream contiguously; block boundaries are only a handshake pause.

Start (once):
1. Drive pulls CLK (`JSR $ACFA`) and waits for DATA low.
2. C64 (bank 1 `$8CA1`) waits, without a timeout, for CLK low, pulls DATA, releases it about
   30 cycles later.
3. Drive prepares the block, then does the block start below.

Block start (before every block):
1. Drive pulls DATA, then releases CLK (3 cycles later), holds DATA ~65 cycles, releases DATA.
   The C64 samples CLK and DATA with one `BIT $DD00`: CLK high with DATA low means "a block
   follows", CLK high with DATA high means "end of file". So DATA must be low before CLK rises.

Byte (C64 `$B074`-`$B0B1`, interrupts off, sprites off, badlines avoided):

    T0      C64 pulls DATA (STX $DD00): "send a byte"
    T0+4    C64 reads CLK: low = block end (see below), high = go on
    T0+12   C64 releases DATA
    T0+16   C64 reads bits 0 (CLK) and 1 (DATA)
    T0+26   C64 reads bits 2 (CLK) and 3 (DATA)
    T0+37   C64 reads bits 4 (CLK) and 5 (DATA)
    T0+47   C64 reads bits 6 (CLK) and 7 (DATA)
    ~T0+82  next T0

A released line is a 1 bit. The real drive sets the pairs at T0+9.6, +19.4, +30.2, +41.0 and
releases both lines at ~T0+71. This is the bit layout and nearly the timing of the
microcode's `_jiffy_tx_byte` (pairs at +10, +20, +31, +41, end +52), whose windows all fit:
margins 3.4..6.7 cycles on PAL and NTSC. The drive must answer each T0 within ~5 us, so the
byte has to be in hand before the C64 asks.

Block end: after the last byte of a block, the drive pulls CLK (~T0+52) instead of releasing
it. At its next T0 the C64 sees CLK low at T0+4, keeps DATA low for ~95 cycles (it runs a
check at `$AE7A` meanwhile), releases DATA and then waits, without a timeout, for CLK high.
The drive waits for DATA low (and aborts on ATN), then reads the next block and does the
block start. A drive that is faster than the real one must also wait for the C64 to release
DATA again before the block start, or the C64 takes its other path and hangs waiting for DATA
high while it holds DATA itself.

End of file (after the last block's end): the drive, on DATA low, waits ~100 cycles, then
toggles CLK three times ~104 cycles apart with DATA released: release, pull, release. The
C64 sees CLK and DATA high (end of file), then waits up to ~1100 cycles for CLK low and sets
ST=$40; without it ST=$50. The drive then returns to its DOS.

Abort: the C64 stops asking (end of memory, STOP) and sends ATN; the drive gives up on ATN.

## SAVE

    LISTEN 8, $F1, "name", UNLISTEN          OPEN 1,"name" (KERNAL)
    LISTEN 8, $61, 2 bytes                   the load address, standard serial
    (no UNLISTEN: the next ATN ends it)
    LISTEN 8, $6F, "M-R" $FC $FF $02, UNLISTEN
    TALK 8, $6F, read $24 $AF $0D(EOI), UNTALK
    LISTEN 8, $FE, "#", UNLISTEN
    LISTEN 8, $6E, 149 bytes of drive code
    LISTEN 8, $6F, M-E command (SAVE table), UNLISTEN
    -- speeder: the rest of the data to the file on channel 1 --
    UNLISTEN, LISTEN 8, $E1, UNLISTEN        the end, then CLOSE 1 (KERNAL)

Start: as for LOAD (drive pulls CLK and waits for DATA low; the C64 waits for CLK low, pulls
DATA ~30 cycles).

Byte (C64 bank 1 `$A23A`-`$A27D`; drive `$0927`-`$096F`):

    drive   releases CLK and DATA: ready for a byte
    C64     waits for CLK high (BIT $DD00 / BVC), avoiding badlines
    T0      C64 pulls DATA
    T0+11   C64 sets CLK = bit 4, DATA = bit 5      (pulled = 1)
    T0+21   C64 sets CLK = bit 6, DATA = bit 7
    T0+35   C64 sets CLK = bit 3, DATA = bit 1
    T0+47   C64 sets CLK = bit 2, DATA = bit 0
    T0+58   C64 releases both
    T0+62   C64 reads CLK: it must be low (the drive's acknowledge), else it stops with ST=$80

The real drive samples at T0+13..17, +23..27, +36..40, +48..52 (its detection jitters by 3.5
cycles) and pulls CLK at ~T0+52. It releases CLK again (ready) when the byte is stored,
~T0+71. The bit layout is the one of the microcode's `JIFFY_RX`. Common windows for PAL and
NTSC, in us after T0: [11.2,20.5) [21.3,34.2) [35.5,46.0) [47.7,56.7): sample at about
15.8, 27.7, 40.7 and 52.2 us, pull CLK by ~54 us. Flow control is the drive's CLK release.

End: the C64 sends ATN (UNLISTEN) after the last byte. On the real drive ATN pulls DATA
through the ATN acknowledge logic, so its wait for DATA low ends and it sees ATN and closes up.

## What the soft-IEC drive does in IDE64 mode (setting, off by default)

- `M-R $FFFC` (and `$FFFD`) answers the 1581 reset vector `$24 $AF`, followed by `$0D` with
  EOI. Every other M-R stays as it is.
- The manager's identification M-E (`BIT $FFFC ...`) is answered like `UI`: status 73 with the
  drive's own DOS name.
- The speeder M-E (bootstrap above + LOAD or SAVE table) is accepted (status 00) and, after
  the UNLISTEN that follows it, the IEC processor runs the LOAD or SAVE protocol above on
  channel 0 or 1. The uploaded drive code is only stored in the `#` buffer, never run.
  The channel is the operand of the code's `LDX #$60+sa; STX $53` (`A2 6x 86 53`), looked
  for only in the bytes written since the `#` open; without it, 0 for LOAD and 1 for SAVE.
- The microcode (`iec_code.iec`, `FAST_LOAD` and `FAST_SAVE`): LOAD pulls CLK, waits for
  the C64's DATA pulse and continues in the JiffyDOS LOAD loop. SAVE samples the pairs with
  `_rx_pairs`, the sampler of `JIFFY_RX`, pulls CLK at about T0+54 us and holds it 16 us,
  past the C64's check at T0+62 cycles (`$A278`); the C64 then waits for CLK high with no
  time limit, so holding it longer only costs time.
- Any other M-E still answers 98.
- File types: `GAME.D64` lists as `"GAME"` `D64`, as `ideservd` shows it, and a name can carry
  such a type. IDEDOS's file manager (`man.asm`) sends the type it read from the listing: a copy
  opens `NAME,D64`, a delete sends `S:NAME=D64` and a rename `R:NEW,D64=OLD,D64`, also for a
  `PRG`. It leaves the types out only for a drive whose `UI` message names a 1541, 1570, 1571 or
  1581. Names over 16 characters are shortened as `ideservd` does it. See SI-116a in `softiec_compatibility_spec.md`.
  Directories are listed before files (SI-116b).

With the mode off nothing changes: M-R answers zeros, so IDEDOS never starts its speeder.

Open: IDEDOS versions with other drive code. The M-E bootstrap and the tables identify the
protocol, not the uploaded code; a future IDEDOS that keeps the M-E but changes the transfer
would hang. A checksum of the `#` buffer could be checked as well and the speeder refused
(98) when it does not match -- but IDEDOS waits for CLK low without a timeout after the M-E,
so refusing hangs it just the same.
