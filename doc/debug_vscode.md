# Debugging the RiscV firmware from VSCode with an FT232H or FT2232H

This guide sets up a machine to load the firmware through JTAG and debug it in VSCode. It is
written to be followed step by step, by a person or by an AI agent. Each step has a check.
Do not go on when a check fails; see *Problems* instead. How the debug port works is
described in `rvlite_debug.md`.

    VSCode (cppdbg) -- GDB -- OpenOCD -- FT232H / FT2232H -- JTAG -- FPGA -- RiscV core

**State (December 2026):** the VSCode configurations, OpenOCD files and GDB were tested against a
simulation of the CPU and its JTAG port. **Nothing has been tested on hardware yet**, including
the FTDI adapter files and `load_fpga.py`.

## Rules for an AI agent

* Ask the user to do everything physical: wiring, power, buttons. Ask which board it is
  (50T, 100T, Cyclone V or Ultimate II+L) and which adapter; do not guess.
* Do not write to flash: no `update.*` files, no flash commands of OpenOCD or other tools.
  Everything in this guide only changes the FPGA and DRAM. A power cycle restores the machine.
* `sudo` and installing software need the user's permission.
* Only one program can use the adapter. Close OpenOCD before you run `load_fpga.py`.
* Report what you saw, literally. "OpenOCD started" is not proof that the CPU can be debugged.

## Boards

| Board | FPGA | ID code (first digit may differ) | Bitstream with debug port | OpenOCD file |
|-------|------|----------|-----------|--------------|
| Ultimate 64-II / C64 Ultimate | Artix-7 50T  | `0x0362c093` | `external/u64e2_50t.bit`  | `u64ii.cfg` |
| Ultimate 64-II / C64 Ultimate | Artix-7 100T | `0x03631093` | `external/u64e2_100t.bit` | `u64ii.cfg` |
| Ultimate 64 / Elite | Cyclone V 5CEBA4 | `0x02b050dd` | `external/u64_riscv.sof` | `u64.cfg` |
| Ultimate II+L | ECP5 25F | `0x41111043` | `external/u2pl_debug_*.bit`, only from the zip | `u2pl.cfg` |

The debug port must be in the bitstream. Images from before 26 December 2026 do not have it, such
as the first `external/u64e2_100t.bit` on this branch. New images are handed out in a zip file until
they are tested; use those instead, by unpacking the zip in `external`. Do not commit them.
Look at the build date with `head -c 130 external/u64e2_50t.bit | strings`.

## Step 1: Wiring

Unplug the power supply of the board first; parts of it are powered even when it is off.
The adapter must use 3.3 V signals. Do not connect its power pins to the board.

| FT232H / FT2232H channel A | Signal | Pin of P5 on the Ultimate 64-II |
|--------|-----|------|
| ADBUS0 | TCK | 1    |
| ADBUS1 | TDI | 9    |
| ADBUS2 | TDO | 3    |
| ADBUS3 | TMS | 5    |
| GND    | GND | 2, 10 |

Photos are in `recovery/u64ii/README.md`. For the Cyclone V board, and for the Ultimate II+L, take the pins from the schematic.
A ready-made cable may need extra pins to enable its buffers. Then use its own file from
`interface/ftdi/` of OpenOCD, with `adapter speed 3000`.

## Step 2: Software (Linux)

1. Clone this repository, branch `rvlite_debug`, with submodules. Below, "the repository" is the
   folder that has `tools/` and `target/` (in `ult64` it is the submodule `ultimate`).
2. Toolchain `riscv32-unknown-elf-` (GCC and GDB), with its `bin` folder in `PATH`.
3. OpenOCD 0.12 or later, with the `ftdi` driver. Tested with Espressif's build v0.12.0-esp32-20260831.
4. For the Ultimate 64-II: `pip install pyftdi`.
5. VSCode with the extension `ms-vscode.cpptools`.
6. Access to the adapter without `sudo`:

       printf '%s\n' 'SUBSYSTEM=="usb", ATTRS{idVendor}=="0403", ATTRS{idProduct}=="6014", MODE="0666"' \
                     'SUBSYSTEM=="usb", ATTRS{idVendor}=="0403", ATTRS{idProduct}=="6010", MODE="0666"' \
           | sudo tee /etc/udev/rules.d/99-ftdi-jtag.rules
       sudo udevadm control --reload-rules && sudo udevadm trigger

**Check:** `lsusb -d 0403:` shows `0403:6014` (FT232H) or `0403:6010` (FT2232H);
`riscv32-unknown-elf-gdb --version` and `openocd --version` work.

## Step 3: Build the firmware

    make -C tools && make -C target/libs/riscv/lwip && make -C target/u64ii/riscv/ultimate

For the Cyclone V, use `target/u64/riscv/ultimate`; for the Ultimate II+L, `target/u2plus_L/riscv/ultimate`. Build on the machine where you debug, so that
the paths of the source files in the ELF are right.

**Check:** `target/u64ii/riscv/ultimate/result/ultimate.elf` exists, and is about 12 MB.

## Step 4: Load the FPGA

Turn the board on. For the **Ultimate 64-II** (for an FT2232H, use `ftdi://ftdi:2232h/1`):

    python3 tools/openocd/load_fpga.py external/u64e2_50t.bit --url ftdi://ftdi:232h/1

**Check:** it logs the ID code of the table and prints `Loaded ...`. It refuses a file for the
other FPGA. The machine then starts the firmware from its flash.

For the **Cyclone V**, convert the file with Quartus (the zip already has the `.svf`), and load it with
OpenOCD:

    quartus_cpf -c -q 10MHz -g 3.3 -n p external/u64_riscv.sof external/u64_riscv.svf
    openocd -f tools/openocd/ft232h.cfg -c "jtag newtap u64 fpga -irlen 10 -expected-id 0x02b050dd" \
            -c "init; svf external/u64_riscv.svf; shutdown"

For the **Ultimate II+L**, the normal image never has the debug port, because it nearly fills the
FPGA. Load a debug image with `ecpprog` (in `tools/ecpprog`, needs `libftdi1-dev`), always with
`-S`: without it, `ecpprog` writes to flash. For channel B of an FT2232H, add `-I B`.

    make -C tools/ecpprog/ecpprog
    tools/ecpprog/ecpprog/ecpprog -S external/u2pl_debug_single_drive.bit

## Step 5: Test the debug port without VSCode

Use `ft2232h.cfg` for an FT2232H, and `u64.cfg` for the Cyclone V
or `u2pl.cfg` for the Ultimate II+L.

    openocd -f tools/openocd/ft232h.cfg -f tools/openocd/u64ii.cfg -c "init; halt; echo [reg pc]; resume; shutdown"

**Check:** the output has the ID code, `Examination succeed`, and a line `pc (/32): 0x...`. The machine
freezes for a moment and continues. If this does not work, VSCode will not work either.

## Step 6: Configure VSCode

Open the repository (not a parent folder) in VSCode, and copy the templates:

    mkdir -p .vscode && cp -n tools/vscode/*.json .vscode/

`cp -n` keeps existing files; if there are any, merge the contents by hand. `.vscode` is ignored
by git. Only `.vscode/settings.json` has to be changed:

| Setting | Value |
|---------|-------|
| `rvlite.gdb`, `rvlite.openocd` | Full path of GDB and OpenOCD. Do not rely on `PATH`. |
| `rvlite.python` | The Python that has `pyftdi` |
| `rvlite.adapter`, `rvlite.adapterUrl` | `ft232h` with `ftdi://ftdi:232h/1`, or `ft2232h` with `ftdi://ftdi:2232h/1` |
| `rvlite.fpga` | `50t` or `100t` |

VSCode marks these settings as unknown; that is harmless.

## Step 7: Debug

Choose a configuration in *Run and Debug*, and press F5. VSCode starts and stops OpenOCD itself.

| Configuration | Use |
|---------------|-----|
| U64-II: load FPGA, load and debug | Clean start. Use this first, and when in doubt. |
| U64-II: load and debug | Faster: only loads the program. The FPGA must already have the debug port. |
| U64-II: attach | Look at the running firmware. The ELF must be exactly the program that runs. |
| U64 RiscV: load and debug / attach | The same for the Cyclone V, after step 4 |
| U2+L: load and debug / attach | The same for the Ultimate II+L, after step 4 |

**Check:** the program stops in `main()` in `software/portable/riscv/riscv_main.c`. Set a
breakpoint in `ultimate_main`, and press F5: it stops there, with a call stack and variables.
Press F5 again: the machine shows its normal screen.

*Load and debug* does this, which you can also type in GDB:

    target extended-remote localhost:3333
    monitor rvlite_prepare
    load
    tbreak main
    continue

`rvlite_prepare` (in `tools/openocd/rvlite.cfg`) resets the CPU and lets the boot ROM initialize
the DRAM. It stops the CPU at `0x30000`, just before the application from flash starts. Without
this step, `load` would write to memory that does not work yet.

## Good to know

* **Reset:** the debugger only resets the CPU. DMA, network, USB and the C64 keep running, and may
  still write to memory. If a restarted program behaves strangely, load the FPGA again.
* **Halted CPU:** FreeRTOS, the network and the menu stop as well. Connections time out.
* **Disconnecting** lets the CPU run on, also when it was halted.
* **Breakpoints:** any number in the program. There are 2 hardware triggers, shared by watchpoints
  and hardware breakpoints. A watchpoint is for one exact address.
* **GDB commands:** type `-exec <command>` in the debug console, such as `-exec info registers`.
* **I/O registers** start at `0x10000000`. Reading one can have side effects, such as taking a byte
  from a FIFO. Do not open that range in a memory view.
* **Optimization:** the firmware is built with `-Os`, so steps jump around and some variables are
  `<optimized out>`. Building everything with `-Og` does not fit in memory. Put
  `#pragma GCC optimize ("Og")` at the top of the file you debug, and remove it afterwards.
* **Tasks:** the call stack is that of the running FreeRTOS task. The other tasks are not shown.

## Problems

| Symptom | Cause and solution |
|---------|--------------------|
| `unable to open ftdi device` | Adapter not found, no access (udev), wrong adapter file, or in use by another program |
| ID code `ffffffff` or `00000000`, `all ones`, `all zeroes` | Board is off, TDI and TDO swapped, or no ground |
| ID code is sometimes wrong | Shorten the wires; lower `adapter speed` to 1000 or 500 |
| ID code is right, but `Unsupported DTM version` | The bitstream has no debug port. Do step 4 again; a power cycle loads the old one from flash. |
| `Unexpected ID code` from `load_fpga.py` | Another FPGA, or bad wiring |
| `The boot ROM did not start an application` | Normal when the flash is empty, or has a Nios II application (Cyclone V). Otherwise load the FPGA again. |
| `load` fails, or a verify error in `compare-sections` | Lower the speed; load the FPGA again |
| VSCode waits, then reports a timeout | Read the OpenOCD output in the debug console, and do step 5. Check if port 3333 is in use: `ss -ltnp \| grep 3333`. |
| Breakpoint is grey, or the source is not found | The ELF is of another build or machine. Build again, or add `sourceFileMap` in `launch.json`. |
| `Permission denied` on `OpenDebugAD7` | Restart VSCode, so that the C/C++ extension finishes its installation |

When asking for help, give the board, the adapter, the build date of the bitstream, and the
complete output of step 5.
