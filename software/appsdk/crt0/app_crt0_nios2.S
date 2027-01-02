/*
 * app_crt0_nios2.S
 *
 * Entry of an app on the Nios II. The loader calls it with the arguments of app_main in r4 and r5 and on the stack of
 * the task it made for the app. The exit code of app_main stays in r2.
 */

    .section .text._app_start, "ax", @progbits
    .global  _app_start
    .type    _app_start, @function
    .align   2
_app_start:
    addi    sp, sp, -4
    stw     ra, 0(sp)
    call    app_main
    ldw     ra, 0(sp)
    addi    sp, sp, 4
    ret
    .size   _app_start, . - _app_start
