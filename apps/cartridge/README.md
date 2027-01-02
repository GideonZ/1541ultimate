# Cartridge app

This app is a showcase: a real app that uses the app loader. It is not proposed as a part of the Ultimate firmware
project.

Reads, writes and inspects a cartridge in the cartridge port. It is an app: the firmware loads it from
`cartridge.u2a`. `doc/app_loader.md` describes how.

    make -C apps/cartridge          # builds cartridge.u2a
    make -C apps/cartridge/tests    # host test, against simulated cartridges

## Use

Select `cartridge.u2a` in the file browser and choose "Run App". This also adds these menu entries:

| Entry | Where | What it does |
|---|---|---|
| Dump Cartridge | Task menu, C64 Machine | Saves the cartridge as a `.crt` file |
| Cart Inspector | Task menu, C64 Machine | Shows the memory of the cartridge |
| Flash Cartridge | Task menu, C64 Machine | Shows the flash cartridge and its banks |
| Write to Cartridge | Context menu of a `.crt` file | Erases the flash cartridge and writes the file to it |

The cartridge is only accessible when the machine was started with "Cartridge Preference" set to Internal or
Manual. The app says so when it is not.

## Cartridges

"Earlier version" is the same dump and flash code in an earlier version of this app, with a real cartridge. "This
version" is what was checked with the code in this repository. An empty field was not tested.

| Cartridge | Function | Earlier version | This version |
|---|---|---|---|
| Magic Desk | Dump | | Simulated |
| EasyFlash | Dump | | Simulated, emulator |
| EasyFlash | Write, verify | Real cartridge | Simulated, emulator |
| MegaByter | Dump | | Real cartridge |
| MegaByter | Write | Real cartridge | Real cartridge |
| GMod2 | Dump | Real cartridge | |

EasyFlash 3 (one slot), C64MegaCart and writing a GMod2 are supported and tested in the MultiCore / TRX64 Ultimate
project. They were not tested with this firmware, so they are switched off in `src/cart_base.h`. The app recognizes an
EasyFlash 3 and does not write to it.
