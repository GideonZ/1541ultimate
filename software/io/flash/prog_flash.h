/*
 * prog_flash.h
 *
 *  Created on: May 19, 2016
 *      Author: gideon
 */

#ifndef PROG_FLASH_H_
#define PROG_FLASH_H_

#include "flash.h"
#include "screen.h"

bool flash_buffer(Flash *flash, Screen *screen, int id, void *buffer, void *buf_end, const char *version, const char *descr);
// failed_sector: gets the sector where it stopped, -1 when nothing was tried. Those before it are written.
bool flash_buffer_at(Flash *flash, Screen *screen, int address, bool header, void *buffer, void *buf_end, const char *version, const char *descr, int *failed_sector = NULL);
bool flash_buffer_length(Flash *flash, Screen *screen, int address, bool header, void *buffer, uint32_t length, const char *version, const char *descr);

#endif /* PROG_FLASH_H_ */
