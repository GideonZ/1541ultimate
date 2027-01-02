#!/bin/bash
# Checks when the DMA write data goes on and off the bus. Needs nvc.
set -e
cd "$(dirname "$0")"
W=$(mktemp -d)
nvc --std=2008 --work="$W/work" -a --relaxed ../vhdl_source/slot_timing.vhd tb_slot_dma_data.vhd
nvc --std=2008 --work="$W/work" -e tb_slot_dma_data -r
