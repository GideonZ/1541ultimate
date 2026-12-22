#!/bin/bash
# Checks that the REU answers on all 32 addresses of its register block. Needs nvc.
set -e
cd "$(dirname "$0")"
R=../../..
W=$(mktemp -d)
nvc --std=2008 --work="$W/work" -a --relaxed $R/fpga/ip/busses/vhdl_source/mem_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/dma_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/slot_bus_pkg.vhd \
  ../vhdl_source/reu_pkg.vhd ../vhdl_source/reu.vhd tb_reu_unused_registers.vhd
nvc -H 128m --std=2008 --work="$W/work" -e tb_reu_unused_registers -r
