/*
 * app_header.h
 *
 * App loader: checks the header and the variant table of a .u2a file.
 */

#ifndef APP_LOADER_APP_HEADER_H_
#define APP_LOADER_APP_HEADER_H_

#include "app_format.h"

// Checks the header of a file of 'file_size' bytes against the ABI major version of the firmware.
// Returns NULL if the app can be loaded, otherwise the message for the user.
const char *app_header_check(const u2p_app_header_t &header, uint32_t file_size, uint16_t abi_major);

// Finds the variant for 'arch' in a table of 'count' entries and checks that it fits the app area and the file.
// Returns NULL and sets 'variant', or returns the message for the user.
const char *app_variant_select(const u2p_app_variant_t *table, int count, uint16_t arch, uint32_t file_size,
                               const u2p_app_variant_t *&variant);

#endif /* APP_LOADER_APP_HEADER_H_ */
