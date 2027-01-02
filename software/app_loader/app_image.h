/*
 * app_image.h
 *
 * App loader: reads a .u2a file into memory.
 */

#ifndef APP_LOADER_APP_IMAGE_H_
#define APP_LOADER_APP_IMAGE_H_

#include "app_manifest.h"
#include "filemanager.h"

// Checks an open .u2a file, reads its manifest, loads the variant for 'arch' to 'area' and clears its bss. 'area' is
// the memory at U2A_LOAD_ADDR and stays untouched until all checks have passed.
// Returns NULL and sets 'entry_offset', or returns the message for the user. The id in 'manifest' is empty when the
// app has no manifest.
const char *app_image_load(File *file, uint16_t arch, uint8_t *area, AppManifest &manifest, uint32_t &entry_offset);

#endif /* APP_LOADER_APP_IMAGE_H_ */
