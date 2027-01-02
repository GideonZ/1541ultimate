#!/usr/bin/env python3
"""Makes the input of tb_reu_swap from the tables of VICE's reutiming2.

    make_reu_swap_cases.py REFDIR OUTPUT

REFDIR is testprogs/REU/reutiming2/ref of VICE. Its tables were recorded on real
units: every byte is the value of a CIA timer that counts down once a cycle, so it
shows in which cycle the REU read it.

The copies to the REU (e, e2, e3) tell when BA was low. The swaps (e5 for e2, e4 for
e, e6 for e3) have the same pauses, and their bytes are what the testbench expects.
If the last read falls in the first cycle with BA low, the CPU has the bus again in the
first cycle after the pause. The tables of f3 and f4 show that, but over many transfers,
so four short swaps for it are made here.

For each case it writes three lines: the length, the first byte, the cycle in which the
CPU has the bus again (0: not checked) and the number of cycles; BA in each cycle (0 low, 1 high, 2 goes low within the cycle); the bytes.
"""
import sys
from pathlib import Path

RAM = 0x42  # what a read gets in a cycle with BA low: the RAM under the I/O area
LENGTH = 6300


def ba_low(table):
    """The cycles with BA low, and those in which it goes low late, of a copy to the REU."""
    low, late, cycle, last, i = set(), set(), 0, table[0], 1
    while i < len(table):
        ram = (table[i] == RAM and (last - table[i]) % 256 != 1 and i + 1 < len(table))
        if ram:  # a read in a cycle that BA cut short; the timer goes on behind the pause
            late.add(cycle + 1)
            i += 1
        step = (last - table[i]) % 256
        low.update(range(cycle + (2 if ram else 1), cycle + step))
        cycle, last, i = cycle + step, table[i], i + 1
    return low | late, late


def main():
    source, output = Path(sys.argv[1]), Path(sys.argv[2])
    with output.open("w", newline="\n") as out:
        for copy, swap in (("e2", "e5"), ("e", "e4"), ("e3", "e6")):
            low, late = ba_low((source / f"{copy}-ref.bin").read_bytes())
            expected = (source / f"{swap}-ref.bin").read_bytes()[:LENGTH]
            cycles = 16000  # longer than the swap, whose last pauses are in the table
            print(LENGTH, expected[0], 0, cycles, file=out)
            print("".join("2" if c in late else "0" if c in low else "1"
                          for c in range(cycles)), file=out)
            print(*expected, file=out)
        for length in (3, 6):
            for pause in (7, 43):
                start = 2 * (length - 1)  # a swap takes two cycles a byte
                print(length, 200, start + pause, start + pause + 60, file=out)
                print("1" * start + "0" * pause + "1" * 60, file=out)
                print(*(200 - 2 * n for n in range(length - 1)), RAM, file=out)


if __name__ == "__main__":
    main()
