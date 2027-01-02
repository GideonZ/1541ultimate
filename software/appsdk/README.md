# App SDK

An app is a C program that the firmware loads from a `.u2a` file. `doc/app_loader.md` describes how that works.

## Build the sample

```
make -C software/appsdk/samples/hello
```

This needs `nios2-elf-gcc` and `riscv32-unknown-elf-gcc` in the path, as in the build container. The result is
`hello.u2a`, with one variant for the U64 and one for the U64 Elite II.

## Write an app

Copy `samples/hello` and change these files:

- `Makefile`: the name of the app, the path of this directory, the C sources and the manifest.
- `manifest.json`: the id, name and version of the app, and its menu entries. Leave it out if the app needs none.
- `hello.c`: `app_main` is where the app starts. It returns 0 when it succeeded.

`app_api.h` in `software/app_loader` lists all functions that an app can call.

## Rules

- There is no C library. An app uses the functions of the firmware or brings its own. The compiler can still insert
  calls to `memcpy` and `memset`, for example for a structure assignment. An app that needs them has to define them.
- An app uses no interrupts and starts no tasks.
- When `ui->getch` returns -2, the screen is gone and the app has to return.
- The build fails when a RISC-V app uses the register `gp`, because it belongs to the firmware.
