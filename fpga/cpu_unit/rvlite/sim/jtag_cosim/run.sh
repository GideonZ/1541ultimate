#!/bin/bash
# Debugs a program on the simulated CPU with OpenOCD and GDB, through the JTAG
# port of each FPGA family.   usage: run.sh [xilinx] [lattice] [altera]
#
# Needs nvc (1.12 or later), OpenOCD 0.12, riscv32-unknown-elf-gcc/gdb, and the unisims of
# Vivado for 'xilinx'. Results are in $WORK (default /tmp/jtag_cosim).
# GENERICS can set other generics of tb_jtag_cosim, such as -gg_half_tck=17ns.
set -e
HERE=$(cd $(dirname $0); pwd)
ROOT=$(cd $HERE/../../../../..; pwd)
WORK=${WORK:-/tmp/jtag_cosim}
OPENOCD=${OPENOCD:-openocd}
CROSS=${CROSS:-/opt/build-tools/riscv/bin/riscv32-unknown-elf-}
UNISIM=${UNISIM:-/opt/build-tools/Xilinx/Vivado/2024.1/data/vhdl/src/unisims}
PORT=${PORT:-9824}
[ $# = 0 ] && set -- xilinx lattice altera

mkdir -p $WORK; cd $WORK
CPU=$ROOT/fpga/cpu_unit/rvlite/vhdl_source
BUS=$ROOT/fpga/ip/busses/vhdl_source
JTAG=$ROOT/fpga/io/jtag/vhdl_source
CMN=$ROOT/fpga/ip/synchroniser/vhdl_source
analyze() { nvc -M 256m --std=1993 --work=$1 -L $WORK -a --relaxed "${@:2}" > $1.log 2>&1 || { cat $1.log; exit 1; }; }

cc -shared -fPIC -O2 -o remote_bitbang.so $HERE/remote_bitbang.c
${CROSS}gcc -march=rv32i -mabi=ilp32 -g -O1 -ffreestanding -nostdlib -T $HERE/demo.ld -o demo.elf $HERE/demo.c

analyze ecp5u    $HERE/tap_model.vhd $HERE/jtagg_model.vhd
analyze cyclonev $HERE/tap_model.vhd $HERE/cyclonev_jtag_model.vhd
analyze unisim   $UNISIM/unisim_VPKG.vhd $UNISIM/unisim_VCOMP.vhd
analyze work     $UNISIM/primitive/BSCANE2.vhd $UNISIM/primitive/JTAG_SIME2.vhd \
    $ROOT/target/simulation/packages/vhdl_source/tl_string_util_pkg.vhd \
    $BUS/io_bus_pkg.vhd $BUS/mem_bus_pkg.vhd $BUS/mem_bus_arbiter_pri_32.vhd $CMN/level_synchronizer.vhd \
    $CPU/{core_pkg,alu_pkg,bootrom_pkg,dsram,alu_logical,alu_branch,multiply,gprf,trng_rings,trng}.vhd \
    $CPU/{csr,fetch,decode_comb,decode,execute,writeback,core_debug,core,icache,line_icache}.vhd \
    $CPU/{line_dcache,mem_write_snoop,field_engine,bus_converter,bootrom,debug_module,rvlite_wrapper}.vhd \
    $JTAG/{jtag_dtm,jtag_tap_xilinx,jtag_tap_lattice,jtag_tap_altera}.vhd $HERE/tb_jtag_cosim.vhd

# wait_for <pid> <log> <condition>: stops when the process ends before the condition is true
wait_for() {
    for i in $(seq 150); do
        eval "$3" && return 0
        kill -0 $1 2>/dev/null || break
        sleep 0.1
    done
    echo "Failed to start, see $WORK/$2:"; tail -20 $2
    kill $sim $ocd 2>/dev/null
    exit 1
}

failed=0
ocd=
for vendor in "$@"; do
    case $vendor in xilinx) cfg=u64ii;; lattice) cfg=u2pl;; altera) cfg=u64;; esac
    nvc -M 256m --ieee-warnings=off --std=1993 -L $WORK -e --jit --no-save -gg_vendor=$vendor -gg_port=$PORT $GENERICS tb_jtag_cosim \
        -r --load=$WORK/remote_bitbang.so > $vendor.sim.log 2>&1 &
    sim=$!
    wait_for $sim $vendor.sim.log "ss -ltn | grep -q 127.0.0.1:$PORT"
    $OPENOCD -c "adapter driver remote_bitbang; remote_bitbang host localhost; remote_bitbang port $PORT" \
        -c "gdb_port $((PORT+1)); telnet_port disabled; tcl_port disabled" \
        -f $ROOT/tools/openocd/$cfg.cfg -c "init" > $vendor.openocd.log 2>&1 &
    ocd=$!
    wait_for $ocd $vendor.openocd.log "grep -q 'Listening on port $((PORT+1)) ' $vendor.openocd.log"
    timeout 100 ${CROSS}gdb -q -batch -ex "target extended-remote localhost:$((PORT+1))" -x $HERE/demo.gdb demo.elf \
        > $vendor.gdb.log 2>&1 || true
    kill $ocd 2>/dev/null || true
    wait $ocd 2>/dev/null || true
    kill $sim 2>/dev/null || true
    wait $sim 2>/dev/null || true
    ok=$(grep -c '^CHECK .* 1$' $vendor.gdb.log || true)
    total=$(grep -c '^printf "CHECK' $HERE/demo.gdb)
    echo "$vendor: $ok of $total checks passed"
    [ $ok = $total ] || failed=1
    PORT=$((PORT+2))
done
exit $failed
