#!/bin/bash
# Simulates the request path of memreq_halfrate2 with violated hold timing (#1173). Needs nvc.
# 'busy' gets a 1.5 ns clock-to-out delay, so that it is slower than the request itself.
set -e
cd "$(dirname "$0")"
R=../../..
W=$(mktemp -d)
sed 's/\(busy <= .*\) when rising_edge(clock_1x);/\1 after 1500 ps when rising_edge(clock_1x);/' \
  ../memreq_halfrate2.vhd > "$W/memreq_halfrate2.vhd"
grep -q "after 1500 ps" "$W/memreq_halfrate2.vhd"
nvc --std=2008 --work="$W/work" -a --relaxed $R/fpga/ip/busses/vhdl_source/mem_bus_pkg.vhd \
  $R/fpga/ip/synchroniser/vhdl_source/pulse_synchronizer.vhd \
  $R/fpga/ip/busses/vhdl_source/mem_bus_arbiter_pri_32.vhd \
  "$W/memreq_halfrate2.vhd" tb_memreq_halfrate2.vhd
for skew in "0 ns" "1 ns" "2 ns"; do
  nvc -H 128m --std=2008 --work="$W/work" -e tb_memreq_halfrate2 "-gg_skew=$skew" -r
done
