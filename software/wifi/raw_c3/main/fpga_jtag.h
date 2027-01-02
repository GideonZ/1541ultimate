/*
 * fpga_jtag.h
 *
 * The JTAG port of the cartridge's FPGA, a Lattice ECP5, as far as the module
 * needs it: to read which device is there, and to have it load itself again
 * from the flash.
 */
#ifndef FPGA_JTAG_H_
#define FPGA_JTAG_H_
#include <stdint.h>

/* The ID code of the device on the JTAG pins; 0xFFFFFFFF or 0 when nothing
   answers. An LFE5U-25F reads 0x41111043. */
uint32_t fpga_jtag_idcode(void);

/* True for the ID code of an ECP5. */
int fpga_jtag_is_ecp5(uint32_t idcode);

/* Has the FPGA load its configuration from the flash again, as it does when
   the power comes on. The cartridge starts anew; the C64 keeps running. The
   module may lose its own enable signal while the FPGA loads. */
void fpga_jtag_refresh(void);

#endif /* FPGA_JTAG_H_ */
