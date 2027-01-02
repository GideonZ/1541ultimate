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
            # 64tass writes a value as $hex, or in decimal when it is calculated, e.g. SID_COUNT
            m = re.match(r"\s*([A-Za-z_][\w.]*)\s*=\s*(?:\$([0-9a-fA-F]+)|([0-9]+))\s*$", line)
            if m:
                labels[m.group(1)] = int(m.group(2), 16) if m.group(2) else int(m.group(3))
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
# init and play address, songs, start song) are little endian, the load address is always at
# +08/+09, title, author and released follow each other from +16 with the offsets of author
# and released at +7C and +7D (empty here), and the end of the load range is at +7E/+7F.
DEFAULT_HEADER = {0x00: ord("P"), 0x01: ord("S"), 0x02: ord("I"), 0x03: ord("D"), 0x04: 2,
                  0x06: 0x7C, 0x08: 0x00, 0x09: 0x10, 0x0A: 0x00, 0x0B: 0x10, 0x0C: 0x03,
                  0x0D: 0x10, 0x0E: 1, 0x7C: 0x16, 0x7D: 0x16, 0x7E: 0x00, 0x7F: 0x20}


class C64(mcm6502.CPU6502):
    """The 6502 with the cartridge ROM at $8000 over the RAM while $01 has LORAM and HIRAM set,
    as in the 8K cartridge mode. Writes always go to the RAM, the cartridge reads the RAM under
    its ROM with $01 = $34 (an advanced player at $7f00 is copied over $8000-$84ff)."""

    def _read(self, addr):
        addr &= 0xFFFF
        if 0x8000 <= addr < 0x8000 + len(CART) and self.mem[0x01] & 0x03 == 0x03:
            self._reads.append(mcm6502.MemEvent(addr, CART[addr - 0x8000], False))
            return CART[addr - 0x8000]
        return super()._read(addr)


class Cartridge:
    """The cartridge in a 64K memory, with the header at HEADER."""

    def __init__(self, header=None):
        self.mem = bytearray(0x10000)
        self.mem[0x01] = 0x37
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

    def call(self, name, until=None):
        """Runs the routine until it returns, or until it gets to the label until."""
        cpu = C64(self.mem)
        cpu.set_state(0, 0, 0, 0xFD, LABELS[name], mcm6502.I)
        self.mem[0x01FE] = (RETURN - 1) & 0xFF
        self.mem[0x01FF] = (RETURN - 1) >> 8
        stop = LABELS[until] if until else RETURN
        steps = 0
        while cpu.pc not in (RETURN, stop):
            cpu.step()
            steps += 1
            if steps > MAX_STEPS:
                raise AssertionError("%s did not return within %d instructions" % (name, MAX_STEPS))
        self.cpu = cpu      # the registers after the routine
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
    load = header[0x09]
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
    header[0x09] = load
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
        header[0x09] = 0x08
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
        header = {**DEFAULT_HEADER, 0x77: 0, 0x78: 0, 0x79: 0, 0x09: 0x04, 0x7E: 0xFF, 0x7F: 0x9F}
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


# --------------------------------------------------------------------------------------------
# the title, author and released lines of the screen

SCREEN = 0x0400
COLUMN = 8          # after the labels
FIRST_LINE = 3      # title


def metadata_header(title, author, released, after=b""):
    """Title, author and released one after another from +16 as the firmware writes them, with
    the offsets of author and released, and the bytes from +76 (flags, free pages and SIDs)."""
    area = (title + author + released).encode("latin-1")
    assert len(area) <= 96
    area += bytes(96 - len(area))
    header = {0x16 + i: v for i, v in enumerate(area)}
    header[0x7C] = 0x16 + len(title)
    header[0x7D] = 0x16 + len(title) + len(author)
    for i, v in enumerate(after):
        header[0x76 + i] = v
    return header


def screen_code(c):
    """What printData writes for the characters of these tests: digits, space, '-' and letters."""
    return ord(c) & 0x1F if ord(c) >= 0x40 else ord(c)


def print_metadata(header):
    """Runs the printing of title, author and released up to the SID information: the four
    lines from the title, each as the screen codes after the labels, and the next line."""
    cart = Cartridge(header)
    start, end = LABELS["screenWriteBegin"], LABELS["screenWriteEnd"]
    cart.mem[0x0100:0x0100 + end - start] = cart.mem[start:end]
    cart.mem[LABELS["screenWriteAddress"] + 1] = 0xFE
    cart.mem[0xFF] = SCREEN >> 8
    cart.mem[SCREEN:SCREEN + 1000] = bytes([0x20]) * 1000
    cart.call("printMetadata", until="printSidInfo")
    lines = []
    for line in range(FIRST_LINE, FIRST_LINE + 4):
        at = SCREEN + line * 40 + COLUMN
        lines.append(bytes(cart.mem[at:at + 32]))
    return lines, cart["CURRENT_LINE"]


def on_screen(text):
    return bytes(screen_code(c) for c in text) + bytes([0x20]) * (32 - len(text))


class MetadataTest(unittest.TestCase):

    def check(self, header, title, author, released, year, next_line):
        lines, line = print_metadata(header)
        self.assertEqual([on_screen(title), on_screen(author), on_screen(released), on_screen(year)], lines)
        self.assertEqual(next_line, line)

    def test_the_year_is_split_off_the_released_field(self):
        self.check(metadata_header("TITLE", "AUTHOR", "1987 PUBLISHER"),
                   "TITLE", "AUTHOR", "PUBLISHER", "1987", 8)

    def test_a_year_range_is_split_off_the_released_field(self):
        self.check(metadata_header("TITLE", "AUTHOR", "1995-97 GROUP"), "TITLE", "AUTHOR", "GROUP", "1995-97", 8)

    def test_a_released_field_without_year_is_one_line(self):
        self.check(metadata_header("TITLE", "AUTHOR", "SOME GROUP"), "TITLE", "AUTHOR", "SOME GROUP", "", 7)

    def test_long_fields_show_32_characters_and_the_publisher_gets_the_whole_line(self):
        title, author, publisher = "T" * 18 + "1234567890" * 2, "A" * 20, "P" * 30 + "XYZ"  # 96 bytes
        self.check(metadata_header(title, author, "2026 " + publisher),
                   title[:32], author, publisher[:32], "2026", 8)

    def test_full_fields_without_terminators_stop_at_the_flags(self):
        title, author, released = "T" * 32, "A" * 32, "R" * 32
        self.check(metadata_header(title, author, released, bytes([0x41, 0x42])),
                   title, author, released, "", 7)

    def test_a_publisher_up_to_the_flags(self):
        title, author, publisher = "T" * 32, "A" * 32, "P" * 27
        self.check(metadata_header(title, author, "1987 " + publisher, bytes([0x41, 0x42])),
                   title, author, publisher, "1987", 8)

    def test_an_empty_author_prints_nothing(self):
        self.check(metadata_header("TITLE", "", "1987 PUBLISHER"), "TITLE", "", "PUBLISHER", "1987", 8)

    def test_a_space_after_the_field_does_not_split_the_year(self):
        # the released field "1987" ends at +76, the byte 7 after its start is the free page
        # length at +79, here $20 like a space
        title, author = "T" * 46, "A" * 46
        header = metadata_header(title, author, "1987", bytes([0x00, 0x00, 0x10, 0x20]))
        self.assertEqual(0x72, header[0x7D])
        self.check(header, title[:32], author[:32], "1987", "", 7)


# --------------------------------------------------------------------------------------------
# the USES table of the screen: the chips that play the tune

USES_LINE = 12      # the USES label and the header of the table, the chips from 2 lines below
CHIP_COLUMN = 8
MODEL_COLUMN = 16   # USES_MODEL_COLUMN
ADDRESS_COLUMN = 22 # USES_ADDRESS_COLUMN
HIDDEN = SCREEN + 0x03E8    # where the extra player writes SID 1 when it is no detected chip


def print_uses(sids, records=()):
    """Runs printUses for the SIDs, as (address, chip) with chip the index of a firmware record
    or $80 + the label of a detected model (0 = unknown, 1 = 6581, 2 = 8580). Returns the rows of
    the chips as (name, model, first address) and where the extra player writes SID 1."""
    cart = Cartridge()
    start, end = LABELS["screenWriteBegin"], LABELS["screenWriteEnd"]
    cart.mem[0x0100:0x0100 + end - start] = cart.mem[start:end]
    cart.mem[LABELS["screenWriteAddress"] + 1] = 0xFE
    cart.mem[LABELS["SCREEN_LOCATION"]] = SCREEN >> 8
    cart.mem[SCREEN:SCREEN + 1000] = bytes([0x20]) * 1000
    variable = SCREEN + 0x0300 + LABELS["OFFSET_MODEL_SCREEN_LOCATION"]
    cart.mem[variable] = HIDDEN & 0xFF
    cart.mem[variable + 1] = HIDDEN >> 8
    cart["SID_COUNT"] = len(sids)
    for i, (address, chip) in enumerate(sids):
        cart.mem[LABELS["SIDS_ADDRESS"] + i] = address
        cart.mem[LABELS["SIDS_CHIP"] + i] = chip
    for i, name in enumerate(records):
        at = LABELS["SID_INFO_RECORDS"] + i * 16
        cart.mem[at:at + len(name) + 1] = name.encode("ascii") + b"\0"
    cart["CURRENT_LINE"] = USES_LINE
    cart.call("printUses")

    def text(at, length):
        return "".join(chr(c + 0x40) if 1 <= c <= 0x1A else chr(c) for c in cart.mem[at:at + length]).rstrip()

    rows = []
    for line in range(USES_LINE + 2, cart["CURRENT_LINE"]):
        at = SCREEN + line * 40
        rows.append((text(at + CHIP_COLUMN, MODEL_COLUMN - CHIP_COLUMN),
                     text(at + MODEL_COLUMN, ADDRESS_COLUMN - MODEL_COLUMN),
                     text(at + ADDRESS_COLUMN, 5)))
    print_uses.header = text(SCREEN + USES_LINE * 40, 40)
    return rows, cart.mem[variable] | cart.mem[variable + 1] << 8


def row_address(row):
    return SCREEN + (USES_LINE + 2 + row) * 40 + CHIP_COLUMN


class UsesTest(unittest.TestCase):

    def test_the_header_names_the_columns(self):
        print_uses([(0x40, 0x81)])
        self.assertEqual("USES  : CHIP    MODEL ADDRESSES", print_uses.header)

    def test_a_detected_6581_or_8580_is_a_mos_chip(self):
        rows, _ = print_uses([(0x40, 0x81), (0x42, 0x82)])
        self.assertEqual([("MOS", "6581", "$D400"), ("MOS", "8580", "$D420")], rows)

    def test_a_detected_chip_of_an_unknown_model_is_a_sid(self):
        rows, _ = print_uses([(0x40, 0x80)])
        self.assertEqual([("SID", "????", "$D400")], rows)

    def test_a_chip_of_the_firmware_keeps_its_name(self):
        rows, _ = print_uses([(0x40, 0x81), (0xE0, 0x00)], ["ULTISID 8580"])
        self.assertEqual([("MOS", "6581", "$D400"), ("ULTISID", "8580", "$DE00")], rows)

    def test_the_extra_player_writes_the_name_and_model_of_a_detected_sid_1(self):
        _, location = print_uses([(0x40, 0x80)])
        self.assertEqual(row_address(0), location)

    def test_the_extra_player_writes_sid_1_behind_the_screen_when_the_firmware_names_it(self):
        _, location = print_uses([(0x40, 0x00), (0x42, 0x81)], ["ULTISID 8580"])
        self.assertEqual(HIDDEN, location)

    def test_the_texts_of_the_extra_player_fit_the_columns_of_the_table(self):
        # the extra player writes them from the CHIP column of SID 1 when it detects the SID
        # model again, as printUses shows a detected chip
        with open(os.path.join(SIDCRT, "player", "advanced", "advancedplayer.asm")) as f:
            line = next(l for l in f if l.startswith("sidModelDesc"))
        texts = re.findall(r"'([^']*)'", line.split(";")[0])
        width = MODEL_COLUMN - CHIP_COLUMN
        expected = {"8580": "MOS", "6581": "MOS", "????": "SID"}
        self.assertEqual(sorted(expected), sorted(t[width:] for t in texts))
        for t in texts:
            self.assertEqual(expected[t[width:]], t[:width].rstrip())
            self.assertLessEqual(len(t), ADDRESS_COLUMN - CHIP_COLUMN)
            self.assertLessEqual(HIDDEN + len(t), SCREEN + 0x03F8, "over the sprite pointers")


# --------------------------------------------------------------------------------------------
# the NEEDS line of the screen: the clock, the SID models and the FM OPL chip

PAL_6581 = 0x14             # flags +77: PAL (bits 2-3 = 01) and a 6581 (bits 4-5 = 01)
FM_OPL = 0x08               # flags +76: bit 11, the tune also plays on the FM OPL chip
PAUSE_MIXER = 0x80          # advancedplayer.asm
PAUSE_FM_CHIP = 0x40


def screen_text(data):
    """Screen codes as text, with the vertical line as |."""
    return "".join("|" if c == 0x5D else chr(c + 0x40) if 1 <= c <= 0x1A else chr(c) for c in data)


def print_needs(header):
    cart = Cartridge(header)
    start, end = LABELS["screenWriteBegin"], LABELS["screenWriteEnd"]
    cart.mem[0x0100:0x0100 + end - start] = cart.mem[start:end]
    cart.mem[LABELS["screenWriteAddress"] + 1] = 0xFE
    cart.mem[LABELS["SCREEN_LOCATION"]] = SCREEN >> 8
    cart.mem[SCREEN:SCREEN + 1000] = bytes([0x20]) * 1000
    cart["CURRENT_LINE"] = USES_LINE
    cart.call("printNeeds")
    at = SCREEN + USES_LINE * 40 + CHIP_COLUMN
    return screen_text(cart.mem[at:at + 40 - CHIP_COLUMN]).rstrip()


def pause_mode(header, info=None):
    """getPauseMode, with the information of the firmware as (version, pause mode)."""
    cart = Cartridge(header)
    if info:
        cart.mem[LABELS["SID_INFO_VERSION"]] = info[0]
        cart.mem[LABELS["SID_INFO_PAUSE"]] = info[1]
    cart.call("getPauseMode")
    return cart.cpu.a


class NeedsTest(unittest.TestCase):

    def test_a_v5_tune_with_the_fm_flag_needs_fm(self):
        self.assertEqual("PAL | 6581 | FM", print_needs({0x04: 5, 0x76: FM_OPL, 0x77: PAL_6581}))

    def test_a_v5_tune_without_the_fm_flag_needs_no_fm(self):
        self.assertEqual("PAL | 6581", print_needs({0x04: 5, 0x77: PAL_6581}))

    def test_only_v5_defines_the_fm_flag(self):
        # the firmware clears it for the older versions, the player doesn't read it either
        self.assertEqual("PAL | 6581", print_needs({0x04: 4, 0x76: FM_OPL, 0x77: PAL_6581}))

    def test_fm_follows_an_unknown_sid_model(self):
        self.assertEqual("PAL | SID UNKNOWN | FM", print_needs({0x04: 5, 0x76: FM_OPL, 0x77: 0x04}))

    def test_fm_follows_the_model_of_each_sid(self):
        # SID 2 at $D420 needs an 8580 (flags bits 6-7 = 10)
        header = {0x04: 5, 0x76: FM_OPL, 0x77: PAL_6581 | 0x80, 0x7A: 0x42}
        self.assertEqual("PAL | 6581 8580 | FM", print_needs(header))

    def test_the_player_mutes_the_fm_chip_of_a_v5_fm_tune_in_a_pause(self):
        self.assertEqual(PAUSE_FM_CHIP, pause_mode({0x04: 5, 0x76: FM_OPL}))
        self.assertEqual(0, pause_mode({0x04: 5}))
        self.assertEqual(0, pause_mode({0x04: 4, 0x76: FM_OPL}))

    def test_the_firmware_tells_what_its_mixer_mutes_in_a_pause(self):
        # the firmware sets PAUSE_FM_CHIP for an FM tune when its mixer mutes the FM sound too
        self.assertEqual(PAUSE_MIXER, pause_mode({0x04: 5, 0x76: FM_OPL}, (1, PAUSE_MIXER | PAUSE_FM_CHIP)))
        self.assertEqual(PAUSE_MIXER | PAUSE_FM_CHIP, pause_mode({0x04: 5, 0x76: FM_OPL}, (1, PAUSE_MIXER)))
        self.assertEqual(PAUSE_MIXER, pause_mode({0x04: 5}, (1, PAUSE_MIXER)))
        self.assertEqual(0, pause_mode({0x04: 5}, (1, 0)))


# --------------------------------------------------------------------------------------------
# the RESTORE key: the NMI vector at $FFFA points to an RTI at $FFFC, where the CPU never takes
# the reset vector from

KERNAL_NMI = 0xFE47
OF_THE_TUNE = bytes([0x00, 0x30, 0x12])     # what the tune has at $FFFA-$FFFC


def nmi_setup(header=None):
    """Runs setNmiVector of the cartridge for a header, with the KERNAL's vector at $0318 and
    OF_THE_TUNE at $FFFA-$FFFC. Returns the memory."""
    cart = Cartridge(header)
    cart.mem[0x0318], cart.mem[0x0319] = KERNAL_NMI & 0xFF, KERNAL_NMI >> 8
    cart.mem[0xFFFA:0xFFFD] = OF_THE_TUNE
    cart.call("setNmiVector")
    return cart.mem


def load_end(end):
    """The end of the load range (exclusive) in the header, $10000 stored as $0000."""
    return {0x7E: end & 0xFF, 0x7F: (end >> 8) & 0xFF}


class RestoreTest(unittest.TestCase):

    def check_rti(self, mem):
        self.assertEqual(0xFFFC, mem[0xFFFA] | mem[0xFFFB] << 8, "the NMI vector")
        self.assertEqual(0x40, mem[0xFFFC], "no RTI at $FFFC")
        self.assertEqual(KERNAL_NMI, mem[0x0318] | mem[0x0319] << 8, "the vector of the KERNAL is kept")

    def test_restore_does_nothing_for_a_psid_tune(self):
        self.check_rti(nmi_setup())

    def test_restore_does_nothing_for_an_rsid_tune(self):
        # e.g. Combat School: $01 = $35 in init, no NMI vector of its own
        self.check_rti(nmi_setup({0x00: ord("R"), 0x0C: 0x00, 0x0D: 0x00}))

    def test_a_tune_that_loads_up_to_fffa_gets_the_vector(self):
        self.check_rti(nmi_setup(load_end(0xFFFA)))     # its last byte is $FFF9

    def test_a_tune_that_loads_over_the_vector_keeps_its_own(self):
        for end in (0xFFFB, 0xFFFD, 0xFFFF, 0x10000):
            with self.subTest(end="$%05x" % end):
                self.assertEqual(OF_THE_TUNE, bytes(nmi_setup(load_end(end))[0xFFFA:0xFFFD]))

    def test_the_cartridge_sets_the_vector_up_with_the_player(self):
        # setPlayerVars, which both the SID and the MUS cartridge call, includes setNmiVector
        cart = Cartridge()
        cart["PLAYER_LOCATION"] = 0x13
        cart.call("copyPlayer")
        cart.call("setPlayerVars")
        self.assertEqual(0xFFFC, cart.mem[0xFFFA] | cart.mem[0xFFFB] << 8)
        self.assertEqual(0x40, cart.mem[0xFFFC])


# --------------------------------------------------------------------------------------------
# prepareSidHeader

class PrepareSidHeaderTest(unittest.TestCase):

    def test_a_zero_init_address_becomes_the_load_address(self):
        cart = Cartridge({0x08: 0x00, 0x09: 0x30, 0x0A: 0x00, 0x0B: 0x00})
        cart.call("prepareSidHeader")
        self.assertEqual([0x00, 0x30], list(cart.mem[HEADER + 0x0A:HEADER + 0x0C]))
        self.assertEqual([0x00, 0x30], list(cart.mem[HEADER + 0x08:HEADER + 0x0A]))

    def test_an_init_address_stays(self):
        cart = Cartridge({0x08: 0x00, 0x09: 0x30, 0x0A: 0x03, 0x0B: 0x30})
        cart.call("prepareSidHeader")
        self.assertEqual([0x03, 0x30], list(cart.mem[HEADER + 0x0A:HEADER + 0x0C]))


if __name__ == "__main__":
    unittest.main()
