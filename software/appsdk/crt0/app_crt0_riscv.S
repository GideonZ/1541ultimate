/*
 * app_crt0_riscv.S
 *
 * Entry of an app on the RISC-V. The loader calls it with the arguments of app_main in a0 and a1 and on the stack of
 * the task it made for the app. The exit code of app_main stays in a0. gp belongs to the firmware and is not set here.
 */

    .option  norelax
    .section .text._app_start, "ax", @progbits
    .global  _app_start
    .type    _app_start, @function
    .balign  4
_app_start:
    addi    sp, sp, -16
    sw      ra, 12(sp)
    call    app_main
    lw      ra, 12(sp)
    addi    sp, sp, 16
    ret
    .size   _app_start, . - _app_start
