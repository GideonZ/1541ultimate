# JTAG debug port of the rvlite RiscV core

The rvlite core can be debugged with standard tools, OpenOCD and GDB, through
the JTAG port of the FPGA. It follows the RISC-V External Debug Support
specification, version 0.13.2.

    GDB -- OpenOCD -- JTAG cable -- jtag_tap_xxx -- jtag_dtm -- debug_module -- core_debug

| Block          | Location             | Function |
|----------------|----------------------|----------|
| `jtag_tap_xilinx`, `jtag_tap_lattice`, `jtag_tap_altera` | `fpga/io/jtag` | JTAG block of the FPGA. The only part that differs per vendor. |
| `jtag_dtm`     | `fpga/io/jtag`       | Debug transport: registers `dtmcs` and `dmi`, and the crossing from TCK to the CPU clock |
| `debug_module` | `fpga/cpu_unit/rvlite` | Run control, abstract commands, program buffer |
| `core_debug`   | `fpga/cpu_unit/rvlite` | Part of the core: debug mode, `dcsr`, `dpc`, single step, triggers |

## Use

    openocd -f interface/<adapter>.cfg -f tools/openocd/u64ii.cfg
    riscv32-unknown-elf-gdb result/ultimate.elf
    (gdb) target extended-remote localhost:3333
    (gdb) monitor reset halt

How to set up VSCode with an FT232H or FT2232H, and load a program: see `debug_vscode.md`.

| Configuration | FPGA          | IR length | `dtmcs`      | `dmi`        |
|---------------|---------------|-----------|--------------|--------------|
| `u64ii.cfg`   | Artix-7       | 6         | USER2 (0x03) | USER3 (0x22) |
| `u2pl.cfg`    | ECP5          | 8         | ER1 (0x32)   | ER2 (0x38)   |
| `u64.cfg`     | Cyclone V     | 10        | USER0 (0x0C) | USER1 (0x0E) |

## Adding it to a design

1. Set `g_debug => true` on `rvlite_wrapper`. This needs `g_line_icache`, or no
   instruction cache at all: the older `icache` cannot be flushed.
2. Add the `jtag_tap_xxx` of the FPGA, and connect `dmi_req` and `dmi_resp`.
3. For Cyclone V, the top level needs the ports `altera_reserved_tck`, `_tms`,
   `_tdi` and `_tdo`.

With `g_debug => false` (the default) none of this logic exists.

## Properties

* A halt is precise. `dpc` is the address of the first instruction that has not
  been executed. Interrupts are not taken in debug mode, nor during a single step.
* There is no debug ROM. The debug module gives instructions directly to the
  decoder of the halted core.
* `g_triggers` (default 2) hardware triggers, for an instruction, load or store
  at one exact address. They stop before the instruction is executed. Software
  breakpoints are unlimited.
* `fence.i` flushes the instruction cache when `g_debug` is true. Without
  `g_debug` it still does nothing.
* Memory and I/O are accessed by the core, through the data cache. The debugger
  sees what the program sees, but only when the core is halted.
* `ebreak` in a program is a normal exception, until the debugger sets
  `dcsr.ebreakm`.

## Limitations

* A reset from the debugger resets the core and its caches, not the peripherals.
  They keep running: DMA, the C64 side, the interrupt controller. To restart the
  application cleanly, reset the machine.
* When the core is halted, FreeRTOS and the network stack stop too.
* The debug port can halt and change everything, and has no authentication.
  Anyone with access to the JTAG pins could already load another bitstream.
* ECP5 and Cyclone V have one JTAG block. The debug port cannot be combined with
  Reveal or `jtag_client_lattice`, or with SignalTap or a Nios II debug port.
  On Artix-7, it can be used together with `jtag_client` (USER4) and the Vivado
  debug hub (USER1).
* The bootloaders use the older `icache`, and have no debug port.
* Ultimate II+L: the generic `g_debug` of `u2p_riscv_lattice` is false by default.
  With everything enabled, the debug port fills the FPGA to 98% of the slices. It
  meets timing, but is hard to route. With `g_dual_drive => false` it is 88%.

* Ultimate 64 / Elite: only in the target `u64_riscv`, which has the RiscV core instead
  of the Nios II. The target `u64_a4` still has the debug port of the Nios II.

## Simulation

* `fpga/cpu_unit/rvlite/vhdl_sim/tb_debug.vhd`: the debug module and the core.
  Directed tests, then halts and steps at random moments, while the result of the
  program must not change.
* `fpga/cpu_unit/rvlite/sim/jtag_cosim/run.sh`: OpenOCD and GDB debug a program
  on the simulated CPU, through the JTAG port of each of the FPGA families.
  Xilinx uses the vendor's model of the JTAG block. For ECP5 and Cyclone V the
  models are our own, so these do not prove the behaviour of the real blocks.
