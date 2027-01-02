#!/bin/bash
# Checks who drives the bus in the three cycles after BA has gone low. Needs nvc.
set -e
cd "$(dirname "$0")"
R=../../..
W=$(mktemp -d)
nvc --std=2008 --work="$W/work" -a --relaxed $R/fpga/ip/busses/vhdl_source/dma_bus_pkg.vhd \
  ../vhdl_source/slot_timing.vhd ../vhdl_source/slot_master_v4.vhd tb_slot_ba_low_cycles.vhd
nvc -H 128m --std=2008 --work="$W/work" -e tb_slot_ba_low_cycles -r
