#!/bin/bash
# Simulates a GeoRAM being put back with the force bit after a DMA load (#400). Needs nvc.
set -e
cd "$(dirname "$0")"
R=../../..
W=$(mktemp -d)
nvc --std=2008 --work="$W/work" -a --relaxed $R/fpga/ip/busses/vhdl_source/io_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/slot_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/io_dummy.vhd \
  $R/fpga/ip/memory/vhdl_source/dpram.vhd \
  $R/fpga/devices/vhdl_source/microwire_eeprom.vhd \
  ../vhdl_source/all_carts_v5.vhd tb_georam_force.vhd
nvc -H 128m --std=2008 --work="$W/work" -e tb_georam_force -r
