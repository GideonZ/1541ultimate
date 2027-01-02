#!/bin/bash
# Checks what the REU does around the pauses for the VIC. Needs nvc and python3.
# Usage: run_reu_vic_pauses.sh [REFDIR], with testprogs/REU/reutiming2/ref of VICE.
# Without it the swaps, tb_reu_swap, are left out.
set -e
[ -z "$1" ] || REF=$(realpath "$1")
cd "$(dirname "$0")"
R=../../..
W=$(mktemp -d)
nvc --std=2008 --work="$W/work" -a --relaxed $R/fpga/ip/busses/vhdl_source/mem_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/dma_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/slot_bus_pkg.vhd \
  $R/fpga/ip/busses/vhdl_source/dma_bus_arbiter_pri.vhd \
  ../vhdl_source/reu_pkg.vhd ../vhdl_source/reu.vhd \
  ../vhdl_source/slot_timing.vhd ../vhdl_source/slot_master_v4.vhd \
  tb_reu_ba.vhd tb_reu_toc64.vhd tb_reu_swap.vhd
nvc -H 128m --std=2008 --work="$W/work" -e tb_reu_ba -r
nvc -H 128m --std=2008 --work="$W/work" -e tb_reu_toc64 -r
if [ -n "$REF" ]; then
  python3 make_reu_swap_cases.py "$REF" "$W/cases.txt"
  nvc -H 128m --std=2008 --work="$W/work" -e -gg_file="$W/cases.txt" tb_reu_swap -r
fi
