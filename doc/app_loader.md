# App loader: architecture and decision record

## Problem

Every tool that ships with the Ultimate is compiled into the firmware. A tool that only some users need still
costs flash space and review time for everybody, and a change to it needs a firmware release.

## Decision

The firmware can load a program from a file, run it, and return to the menu. Such a program is an app, and its
file has the extension `.u2a`. The firmware gives an app a small, versioned set of functions. An app can add
entries to the task menu and to the context menu of a file type.

The firmware contains the loader, the function tables and the registry of installed apps. Everything specific to
one tool stays in the app.

## Alternatives considered

| Alternative | Why not |
|---|---|
| Compile each tool into the firmware | The situation described above |
| Link apps against firmware addresses | Every firmware build would need its own build of every app |
| Relocate apps to any heap address | More loader code, for two CPU types. A fixed address is enough while one app runs at a time |
| Shared libraries loaded at run time | A second kind of file with its own versions. An app links what it needs |

## App file

All numbers are little-endian.

| Part | Size | Content |
|---|---|---|
| Header | 64 bytes | Magic `U2AP`, format version, range of supported ABI versions, name |
| Variant table | 24 bytes per variant | CPU type, load address, entry offset, file offset, size, bss size |
| Manifest | up to 4096 bytes | JSON, terminated by a zero byte |
| Payloads | | One binary image per variant |

One file can hold a variant for the Nios II and one for the RISC-V. The loader picks the one that fits.

## Manifest

The manifest gives the app an `id`, a `name` and a `version`. Two optional lists describe its menu entries:

- `filetypes`: file extension, label and action. The label appears in the context menu of matching files.
- `tasks`: category, label and action. The label appears in that category of the task menu.

The firmware passes the action to the app when the user picks the entry.

## Function tables (ABI)

The entry point of an app receives a pointer to a root structure, which points to one table per area: `sys`,
`mem`, `fs`, `ui` and `c64`. The rules are:

1. Each table starts with its own size and only grows at its end. An app can test whether a function exists.
2. Removing or changing a function raises the major version. The loader refuses an app that does not support the
   version of the firmware.
3. A function enters a table when an app needs it.

An app does not call the firmware in any other way.

## Memory

An app is linked for a fixed address, `0x03A00000`, and may use 2 MB including its bss. The address is a single
constant in the format header.

This range lies inside the area that the linker scripts reserve for the updater
(`0x03000000` to `0x03C00000`). An app and the updater must therefore not be in use at the same time.

## Life cycle

1. The loader checks the header, the variant and the ABI version before it writes to the app area. A refusal
   names the file and the reason.
2. It loads the payload, clears the bss, makes the code visible to the instruction fetch and calls the entry
   point.
3. When the app returns, the firmware releases the memory and closes the files that the app left open.

One app runs at a time, in a task of its own; the user interface that started it waits until it returns. An app only
starts while the C64 is stopped, so the C64 does not see the bus accesses of the app. There is no memory protection: an
app that writes to a wrong address can crash the firmware, as firmware code can.

## Registry

"Run App" on a `.u2a` file starts the app and registers the entries of its manifest. The registry is the file
`/Flash/config/apps.json`, so the entries are still there after a reboot.

- An app started from removable media can be copied to the internal flash first. The firmware asks.
- An app with an `id` that is already registered replaces the earlier entry.
- If the file is missing when the user picks an entry, the firmware says so and removes the entry.

## Consequences

- A tool can be released and updated without a firmware release.
- The function tables become an interface that has to stay compatible.
- An app has the same access to the machine as the firmware. Users should only run apps they trust.
- Starting apps through the REST API is not part of this design.
