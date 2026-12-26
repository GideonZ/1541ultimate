// The I/O registers that the I2C code touches, as plain variables.
#ifndef I2C_TESTS_U2P_H
#define I2C_TESTS_U2P_H
#include <stdint.h>
extern volatile uint8_t test_scl, test_sda, test_boardrev;
#define U2PIO_SCL      test_scl
#define U2PIO_SDA      test_sda
#define U2PIO_BOARDREV test_boardrev
#endif
