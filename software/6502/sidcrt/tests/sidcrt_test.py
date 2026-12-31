#!/usr/bin/env python3
"""Unit tests of the SID player cartridge (software/6502/sidcrt), run on a 6502 emulator.

The cartridge is assembled from sidcrt.asm as the firmware build does, and its routines are
called by their labels on the instruction oracle of the monitor tests
(tests/e2e/monitor/mcm6502.py), with the memory as a flat 64K array. Nothing is copied out of
the sources, so the tests always run the code that goes into the firmware.

- memalloc.asm: the places that calculateLocations picks for the player, the screen, the copy
  of the character set and the advanced player, for thousands of SID headers, keep the layout
  rules: each is in RAM that the CPU (and for the screen, the VIC) can use, they don't overlap
  each other or the tune, and they are inside the free pages when the header gives them.
- relocator.asm: the advanced player is assembled for page $00 and relocated by walking its
  code opcode by opcode. It is compared with the same source assembled for the page itself:
  the relocator changes the bytes the assembler changes, apart from the operands that the
  header fields of the advanced player patch later and the immediates that the code adds to
  its own page at run time. Data or skip tricks in the code (a .byte $2c that hides an
  instruction) show up as a byte the relocator changes and the assembler doesn't.
- the player (player.asm) is relocated through its header fields only: every byte that the
  assembler changes for another page is one that the cartridge relocates, with the same value.

Needs python3 and the 64tass of tools/64tass, which the Makefile builds when it is missing.

    make            build and run
    python3 sidcrt_test.py [-v]
"""

import os
import random
import re
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SIDCRT = os.path.dirname(HERE)
REPO = os.path.abspath(os.path.join(SIDCRT, "..", "..", ".."))
OUT = os.path.join(HERE, "output")

sys.path.insert(0, os.path.join(REPO, "tests", "e2e", "monitor"))
import mcm6502  # noqa: E402

# Where the test puts the SID header; the cartridge reads it through SID_HEADER_LO/HI.
HEADER = 0x0200
# The routines return to this address, which holds no code.
RETURN = 0xFFF0
MAX_STEPS = 1_000_000

# The pages of the tests that relocate the players: low, in the middle, below BASIC ROM and
# between BASIC ROM and I/O.
RELOCATION_PAGES = (0x04, 0x13, 0x7F, 0x9C, 0xC0, 0xCA)


def assembler():
    path = os.path.join(REPO, "tools", "64tass", "64tass")
    if os.name == "nt" and os.path.exists(path + ".exe"):
        return path + ".exe"
    return path


def assemble(source, binary, *options):
    """Assemble a source of the sidcrt directory (or a copy in output/) into a raw binary."""
    command = [assembler(), "-q", *options, "-o", binary, source]
    done = subprocess.run(command, cwd=SIDCRT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if done.returncode != 0:
        raise RuntimeError("64tass failed: %s\n%s" % (" ".join(command), done.stdout.decode()))
    with open(binary, "rb") as f:
        return f.read()


def read_labels(path):
    labels = {}
    with open(path) as f:
        for line in f:
            m = re.match(r"\s*([A-Za-z_][\w.]*)\s*=\s*\$([0-9a-fA-F]+)", line)
            if m:
                labels[m.group(1)] = int(m.group(2), 16)
    return labels


def at_page(source, page, name):
    """A copy of a player source in output/ with its code assembled for another page."""
    with open(os.path.join(SIDCRT, source)) as f:
        text = f.read()
    moved, count = re.subn(r"(?m)^(\s*)\.logical \$0000", r"\1.logical $%02x00" % page, text)
    if count != 1:
        raise RuntimeError("%s must have one .logical $0000, found %d" % (source, count))
    path = os.path.join(OUT, name)
    with open(path, "w") as f:
        f.write(moved)
    return path


def word(data, offset):
    return data[offset] | data[offset + 1] << 8


CART = None      # sidcrt.bin, loaded at $8000
LABELS = None


def setUpModule():
    global CART, LABELS
    os.makedirs(OUT, exist_ok=True)
    CART = assemble("sidcrt.asm", os.path.join(OUT, "sidcrt.bin"),
                    "-b", "-l", os.path.join(OUT, "sidcrt.labels"))
    LABELS = read_labels(os.path.join(OUT, "sidcrt.labels"))


# The header as the firmware hands it over: the words at +04-+11 (version, data offset, load,
# init and play address, songs, start song) are little endian, the load address is at +7C/+7D
# and the end of the load range at +7E/+7F.
DEFAULT_HEADER = {0x00: ord("P"), 0x01: ord("S"), 0x02: ord("I"), 0x03: ord("D"), 0x04: 2,
                  0x06: 0x7C, 0x0A: 0x00, 0x0B: 0x10, 0x0C: 0x03, 0x0D: 0x10, 0x0E: 1,
                  0x7C: 0x00, 0x7D: 0x10, 0x7E: 0x00, 0x7F: 0x20}


class Cartridge:
    """The cartridge in a flat 64K memory, with the header at HEADER."""

    def __init__(self, header=None):
        self.mem = bytearray(0x10000)
        self.mem[0x8000:0x8000 + len(CART)] = CART
        # the start code copies readHeader, saveBank and friends to $0180
        start, end = LABELS["readMem"], LABELS["readMemEnd"]
        self.mem[0x0180:0x0180 + end - start] = self.mem[start:end]
        zp = LABELS["SID_HEADER_LO"]
        self.mem[zp] = HEADER & 0xFF
        self.mem[zp + 1] = HEADER >> 8
        for offset, value in {**DEFAULT_HEADER, **(header or {})}.items():
            self.mem[HEADER + offset] = value

    def label(self, name):
        return LABELS[name]

    def __getitem__(self, name):
        return self.mem[LABELS[name]]

    def __setitem__(self, name, value):
        self.mem[LABELS[name]] = value

    def call(self, name):
        cpu = mcm6502.CPU6502(self.mem)
        cpu.set_state(0, 0, 0, 0xFD, LABELS[name], mcm6502.I)
        self.mem[0x01FE] = (RETURN - 1) & 0xFF
        self.mem[0x01FF] = (RETURN - 1) >> 8
        steps = 0
        while cpu.pc != RETURN:
            cpu.step()
            steps += 1
            if steps > MAX_STEPS:
                raise AssertionError("%s did not return within %d instructions" % (name, MAX_STEPS))
        return steps


# --------------------------------------------------------------------------------------------
# memalloc

def pages(start, size):
    return set(range(start, start + size)) if start else set()


def in_cpu_ram(start, size):
    """Visible RAM with the BASIC and KERNAL ROM and I/O banked in, from $0400."""
    end = start + size
    return start >= 0x04 and (end <= 0xA0 or (start >= 0xC0 and end <= 0xD0))


def layout(header):
    """Run the cartridge's allocation for a header: (player, screen, charset, advanced, size)."""
    cart = Cartridge(header)
    cart.call("calculateExtraPlayerSize")
    cart.call("calculateLocations")
    return (cart["PLAYER_LOCATION"], cart["SCREEN_LOCATION"], cart["CHARROM_LOCATION"],
            cart["EXTRA_PLAYER_LOCATION"], cart["EXTRA_PLAYER_SIZE"])


def tune_pages(header):
    load = header[0x7D]
    end = header[0x7F] + (1 if header[0x7E] else 0)
    tune = set(range(load, end))
    if header[0x00] == ord("R") and header[0x77] & 0x02:
        tune |= set(range(load, 0xA0))      # a BASIC tune also needs its variables
    return tune


def has_room_for_player(tune):
    """Two pages of visible RAM that the tune doesn't use."""
    return any(in_cpu_ram(page, 2) and not pages(page, 2) & tune for page in range(0x04, 0xD0))


def layout_problems(header, result):
    """The rules that every layout keeps, as a list of the broken ones."""
    player, screen, charset, advanced, size = result
    problems = []
    base, length = header[0x78], header[0x79]
    p, s = pages(player, 2), pages(screen, 4)
    c = pages(charset, 4) if charset not in (0x00, 0x10) else set()
    e = pages(advanced, size)
    if not player:
        if has_room_for_player(tune_pages(header)):
            problems.append("no player, while the tune leaves room for it")
    elif not in_cpu_ram(player, 2):
        problems.append("player $%02x00 not in visible RAM" % player)
    if screen:
        if screen & 0x03:
            problems.append("screen $%02x00 not 1K aligned" % screen)
        if charset == 0x10 and (screen & 0x40 or screen & 0x30 == 0x10):
            problems.append("the VIC doesn't see the character ROM next to screen $%02x00" % screen)
        if charset not in (0x00, 0x10) and (charset >> 6 != screen >> 6 or charset & 0x07):
            problems.append("charset $%02x00 not 2K aligned in the VIC bank of screen $%02x00"
                            % (charset, screen))
        if (s & p) or (c & p) or (s & c):
            problems.append("player, screen and charset overlap")
    if advanced:
        if e & (p | s | c):
            problems.append("advanced player overlaps the player, screen or charset")
        if not in_cpu_ram(advanced, size):
            problems.append("advanced player $%02x00-$%02xff not in visible RAM"
                            % (advanced, advanced + size - 1))
    if base == 0 or length < 2 or base == 0xFF:
        tune = tune_pages(header)
        if p & tune:
            problems.append("player overlaps the tune")
        if (s | c) & tune:
            problems.append("screen or charset overlaps the tune")
        if e & tune:
            problems.append("advanced player overlaps the tune")
    if base == 0xFF and advanced:
        problems.append("advanced player without free pages")
    elif base and length >= 2 and base != 0xFF:
        free = set(range(base, base + length))
        if not p <= free:
            problems.append("player outside the free pages")
        if not e <= free:
            problems.append("advanced player outside the free pages")
    return problems


def header_for(rng, kind, songs=None):
    """A random PSID or RSID header for the given kind of free page information."""
    songs = songs or rng.randrange(1, 257)
    header = {0x00: rng.choice((ord("P"), ord("R"))), 0x0E: songs & 0xFF, 0x0F: songs >> 8,
              0x77: rng.randrange(256) & ~0x02, 0x78: 0, 0x79: 0}
    load = rng.randrange(0x04, 0xFF)
    end = rng.randrange(load + 1, 0x101)            # first page after the tune
    end_lo = rng.choice((0x00, rng.randrange(1, 0x100)))
    header[0x7D] = load
    header[0x7E] = end_lo
    header[0x7F] = (end - 1 if end_lo else end) & 0xFF
    if end_lo == 0 and end == 0x100:                # the tune ends at $ffff
        header[0x7E], header[0x7F] = 0xFF, 0xFF
    if kind == "load area":
        header[0x78] = rng.choice((0x00, rng.randrange(1, 0xFF)))
        header[0x79] = 0 if header[0x78] == 0 else rng.choice((0, 1))
    elif kind == "no free pages":
        header[0x78] = 0xFF                         # the firmware clears pageLength then
        header[0x79] = 0
    elif kind == "free pages":
        # a valid free page range of the SID file format: from $0400, not in ROM or I/O
        while True:
            base = rng.randrange(0x04, 0xCF)
            length = rng.randrange(2, 0xD0 - base + 1)
            if in_cpu_ram(base, length):
                break
        header[0x78], header[0x79] = base, length
    elif kind == "basic":
        header[0x00] = ord("R")
        header[0x77] |= 0x02
        header[0x7D] = 0x08
        header[0x7E] = rng.randrange(256)
        header[0x7F] = rng.randrange(0x08, 0xA0)
    return header


def show(header):
    return "header %s" % " ".join("+%02X=%02X" % (k, v) for k, v in sorted(header.items()))


class MemallocTest(unittest.TestCase):
    CASES = 1500

    def sweep(self, kind, seed):
        rng = random.Random(seed)
        for _ in range(self.CASES):
            header = {**DEFAULT_HEADER, **header_for(rng, kind)}
            result = layout(header)
            problems = layout_problems(header, result)
            if problems:
                self.fail("%s: player %02x screen %02x charset %02x advanced %02x (%d pages): %s"
                          % (show(header), *result, "; ".join(problems)))

    def test_layout_rules_hold_for_tunes_without_free_pages(self):
        self.sweep("load area", 1)

    def test_layout_rules_hold_for_tunes_with_free_pages(self):
        self.sweep("free pages", 2)

    def test_layout_rules_hold_for_tunes_that_leave_no_free_page(self):
        self.sweep("no free pages", 3)

    def test_layout_rules_hold_for_basic_tunes(self):
        self.sweep("basic", 4)

    def test_a_small_tune_gets_every_part(self):
        header = {**DEFAULT_HEADER, 0x77: 0, 0x78: 0, 0x79: 0}
        player, screen, charset, advanced, size = layout(header)
        self.assertTrue(player and screen and advanced,
                        "player %02x screen %02x advanced %02x" % (player, screen, advanced))
        self.assertEqual([], layout_problems(header, (player, screen, charset, advanced, size)))

    def test_the_advanced_player_grows_with_the_song_length_table(self):
        sizes = [layout({0x0E: songs & 0xFF, 0x0F: songs >> 8})[4] for songs in (1, 128, 256)]
        self.assertLess(sizes[0], sizes[2], "sizes for 1, 128 and 256 songs: %s" % sizes)
        self.assertLessEqual(sizes[0], sizes[1])

    def test_a_tune_from_0400_to_9fff_keeps_its_memory(self):
        header = {**DEFAULT_HEADER, 0x77: 0, 0x78: 0, 0x79: 0, 0x7D: 0x04, 0x7E: 0xFF, 0x7F: 0x9F}
        result = layout(header)
        self.assertEqual([], layout_problems(header, result))


# --------------------------------------------------------------------------------------------
# relocation

def instruction_size(table, opcode):
    entry = table.get(opcode)
    if entry is None:
        return 1
    mnemonic, mode = entry[0], entry[1]
    if mode in ("_abs", "_absx", "_absy") or mnemonic in ("JSR", "JMP"):
        return 3
    if mode is not None or mnemonic in ("BPL", "BMI", "BVC", "BVS", "BCC", "BCS", "BNE", "BEQ"):
        return 2
    return 1


def immediate_operands(code):
    """The offsets of the immediate operands, decoding the code from its start."""
    table = mcm6502.CPU6502().table
    found = set()
    offset = 0
    while offset < len(code):
        entry = table.get(code[offset])
        if entry is not None and entry[1] == "_imm":
            found.add(offset + 1)
        offset += instruction_size(table, code[offset])
    return found


def header_targets(binary, first, end):
    """The offsets that the .word fields of a player header point to."""
    return {word(binary, offset) for offset in range(first, end, 2)}


class AdvancedPlayerRelocationTest(unittest.TestCase):

    def relocate(self, page):
        cart = Cartridge()
        cart.call("calculateExtraPlayerSize")
        cart["EXTRA_PLAYER_LOCATION"] = page
        cart.call("copyExtraPlayer")
        cart.call("relocateExtraPlayer")
        return cart

    def test_relocated_code_matches_the_code_assembled_for_the_page(self):
        start = LABELS["extraPlayer"]
        header_size = word(CART, start - 0x8000)
        code_size = word(CART, start - 0x8000 + 2)
        at_zero = CART[start - 0x8000 + header_size:start - 0x8000 + header_size + code_size]
        # a field points to the lo-byte of an address or straight to its hi-byte
        fields = {t + i for t in header_targets(CART[start - 0x8000:], 4, header_size) for i in (0, 1)}
        immediates = immediate_operands(at_zero)
        for page in RELOCATION_PAGES:
            with self.subTest(page="$%02x00" % page):
                source = at_page("player/advanced/advancedplayer.asm", page, "advanced_%02x.asm" % page)
                built = assemble(source, os.path.join(OUT, "advanced_%02x.bin" % page),
                                 "--nostart", "-D", "INCLUDE_UCI=1", "-I", "player/advanced")
                self.assertEqual(header_size, word(built, 0))
                at_page_code = built[header_size:header_size + code_size]
                relocated = self.relocate(page).mem[page << 8:(page << 8) + code_size]
                by_assembler = {i for i in range(code_size) if at_page_code[i] != at_zero[i]}
                by_relocator = {i for i in range(code_size) if relocated[i] != at_zero[i]}
                where = lambda offsets: ", ".join("$%04x" % ((page << 8) + i) for i in sorted(offsets)[:8])
                wrong = {i for i in by_assembler & by_relocator if relocated[i] != at_page_code[i]}
                self.assertFalse(wrong, "relocated to another page than the assembler at " + where(wrong))
                extra = by_relocator - by_assembler - fields
                self.assertFalse(extra, "relocated, but no address and no header field at " + where(extra))
                missed = by_assembler - by_relocator - immediates
                self.assertFalse(missed, "an address that is not relocated at " + where(missed))
                for i in by_relocator:
                    self.assertEqual((at_zero[i] + page) & 0xFF, relocated[i])

    def test_the_relocator_never_touches_the_variables_after_the_code(self):
        start = LABELS["extraPlayer"] - 0x8000
        header_size = word(CART, start)
        code_size = word(CART, start + 2)
        page = 0x13
        cart = self.relocate(page)
        copied = CART[start + header_size + code_size:start + header_size + code_size + 0x40]
        self.assertEqual(copied, cart.mem[(page << 8) + code_size:(page << 8) + code_size + len(copied)])


class PlayerRelocationTest(unittest.TestCase):

    def test_every_address_of_the_player_is_relocated(self):
        start = LABELS["player"] - 0x8000
        header_size = word(CART, start)
        at_zero = CART[start + header_size:start + header_size + 0x200]
        fields = header_targets(CART[start:], 2, header_size)
        allowed = {target + i for target in fields for i in range(3)}
        for page in RELOCATION_PAGES:
            with self.subTest(page="$%02x00" % page):
                source = at_page("player/player.asm", page, "player_%02x.asm" % page)
                built = assemble(source, os.path.join(OUT, "player_%02x.bin" % page),
                                 "--nostart", "-I", "player")
                at_page_code = built[header_size:header_size + 0x200]
                cart = Cartridge()
                cart["PLAYER_LOCATION"] = page
                cart.call("copyPlayer")
                cart.call("setPlayerVars")
                relocated = cart.mem[page << 8:(page << 8) + len(at_page_code)]
                where = lambda offsets: ", ".join("$%04x" % ((page << 8) + i) for i in sorted(offsets)[:8])
                by_assembler = {i for i in range(len(at_page_code)) if at_page_code[i] != at_zero[i]}
                wrong = {i for i in by_assembler if relocated[i] != at_page_code[i]}
                self.assertFalse(wrong, "an address of the player that is not relocated at " + where(wrong))
                changed = {i for i in range(len(at_page_code)) if relocated[i] != at_zero[i]}
                extra = changed - by_assembler - allowed
                self.assertFalse(extra, "changed, but no address and no header field at " + where(extra))


if __name__ == "__main__":
    unittest.main()
