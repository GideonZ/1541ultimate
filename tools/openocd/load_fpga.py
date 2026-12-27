#!/usr/bin/env python3
"""Loads a bitstream into the FPGA of the Ultimate 64-II, with an FT232H or FT2232H.
The flash is not changed. Uses the JTAG functions of recovery/u64ii/recover.py.

    pip install pyftdi
    load_fpga.py external/u64e2_50t.bit [--url ftdi://ftdi:2232h/1]
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../recovery/u64ii'))
from recover import JtagClient

# ID code without the version -> part name in the header of the .bit file
PARTS = {0x362c093: b'7a50t', 0x3631093: b'7a100t'}

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('bitfile')
parser.add_argument('--url', default='ftdi://ftdi:232h/1', help='pyftdi URL of the adapter (default: %(default)s)')
args = parser.parse_args()

with open(args.bitfile, 'rb') as f:
    header = f.read(256)

jtag = JtagClient(args.url)
idcode = jtag.xilinx_read_id()
part = PARTS.get(idcode & 0x0fffffff)
if part is None:
    sys.exit(f'Unexpected ID code {idcode:08x}. Check the wiring and the power of the board.')
if part not in header:
    sys.exit(f'{args.bitfile} is not for this FPGA ({part.decode()}).')
jtag.xilinx_load_fpga(args.bitfile)
jtag.jtag.reset()
print(f'Loaded {args.bitfile} into the {part.decode()}.')
