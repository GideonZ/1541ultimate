/*
 * app_c64.h
 *
 * App loader: the 'c64' table, access to the bus of the stopped C64 and to the cartridge in its port.
 */

#ifndef APP_LOADER_APP_C64_H_
#define APP_LOADER_APP_C64_H_

#include "app_api.h"

extern const u2p_c64_api_t app_c64_table;

// Undoes cart_setup_bus when the app did not. Called after the app has returned.
void app_c64_release(void);

#endif /* APP_LOADER_APP_C64_H_ */
