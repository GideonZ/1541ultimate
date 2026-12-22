#!/bin/bash
# Counts the cycles a transfer of the REU takes away from the CPU. Needs nvc.
set -e
cd "$(dirname "$0")"
R=../../..
W=$(mktemp -d)
nvc --std=2008 --work="$W/work" -a --relaxed $R/fpga/ip/busses/vhdl_source/mem_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/dma_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/slot_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/dma_bus_arbiter_pri.vhd \
  ../vhdl_source/reu_pkg.vhd ../vhdl_source/reu.vhd \
  ../vhdl_source/slot_timing.vhd ../vhdl_source/slot_master_v4.vhd tb_reu_dma_cycles.vhd
nvc -H 128m --std=2008 --work="$W/work" -e tb_reu_dma_cycles -r
