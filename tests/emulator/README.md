# E2E suites in an emulator

`.github/workflows/emulator.yml` builds the U64-II application of a change, boots it in
[ue2emu](https://github.com/Jondalar/UE2-C64U-Emulator) and runs registered suites against it
through `run-tests`, unchanged. It runs on GitHub's own runners, so it needs no device and does
not wait for the self-hosted build machine.

It covers two units for now:

| Unit | Suites |
| --- | --- |
| `rest-api` | `readmem-mode`, `dma-round-trip`, `menu-screen`, `create-disk-image`, `rest-api-coverage`, `openapi-contract` |
| `file-browser` | `browser-long-filename`, `browser-cbm-names`, `cfg-single-group`, `cfg-unknown-items`, `cfg-whitespace` |

## What a green run shows, and what it does not

ue2emu runs the unmodified RISC-V application with an emulated C64. A green run shows that this
firmware boots and that its REST API and file browser behave as the suites expect.

It shows nothing about the FPGA, cartridge and bus timing, the real audio and video outputs, or
the U64, U2, U2+ and U2+L: those need the hardware gate (`e2e.yml`).

A suite that fails here and passes on a device can be a gap in the emulator. At the time of
writing these are known, and left out for it:

- `input`: the second and third fire button of a joystick are not emulated.
- `d64-read`: the status of the Software IEC drive does not arrive in time.
- `browser-filesystem-refresh`: the menu offers no tape index.
- `readmem-writemem`: fails from the quick profile up, when memory written in one menu mode is
  read back in the other. Not investigated.

## What runs for a change

`plan.py` gives each unit a key: a hash over the git object ids of every file that can change its
result. When a unit passed before with the same key, it is skipped.

| A change to | runs |
| --- | --- |
| `doc/`, `fpga/`, the Makefiles of another product, `tests/soak/` | nothing |
| `tests/e2e/api/` | `rest-api`, with the firmware from the cache |
| `tests/e2e/filemanager/` | `file-browser`, with the firmware from the cache |
| `tests/lib/`, `run-tests`, `doc/api/`, `tools/` | both units |
| `software/`, `roms/`, `target/u64ii/riscv/ultimate/` | the build and both units |

The key names what does *not* count, so a new directory counts until somebody excludes it. Two
checks catch a wrong exclusion: `plan.py check-deps` compares the key with the files the compiler
read, and `tests/lib/emulator_plan_test.py` follows the imports of the suites.

GitHub gives a pull request the caches of its target branch and its own, never those of another
pull request. So a pull request cannot store a pass for anybody else. Only a clean pass is stored,
not one that needed a second attempt.

The commit hash inside a cached firmware is that of the commit that built it.

## Run a unit by hand

On Linux, with the packages the workflow installs, and after building the application:

```sh
tests/emulator/fetch.sh ue2emu ~/ue2emu
sudo sysctl -w net.ipv4.ip_unprivileged_port_start=0
PATH=~/ue2emu:$PATH tests/emulator/run.sh rest-api \
    target/u64ii/riscv/ultimate/result/ultimate.elf /tmp/results
```

## Add a unit

1. Add it to `UNITS` in `plan.py`, with its suites and the directories under `tests/e2e` they use.
2. Add its two outputs and its lookup step to the `plan` job in `emulator.yml`.
3. Run `python3 tests/lib/emulator_plan_test.py`. It fails until both agree.

The versions of the emulator and the compiler, with their SHA-256 sums, are in `downloads.sha256`.
