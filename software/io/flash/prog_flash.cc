/*
 * prog_flash.cc
 *
 *  Created on: May 19, 2016
 *      Author: gideon
 */

#include "prog_flash.h"
#include <string.h>
#include <stdio.h>
#include "screen.h"
#include "dump_hex.h"

static bool my_memcmp(Screen *screen, void *a, void *b, int len)
{
    uint32_t *pula = (uint32_t *)a;
    uint32_t *pulb = (uint32_t *)b;
    len >>= 2;
    while(len--) {
        if(*pula != *pulb) {
            console_print(screen, "ERR: %p: %8x, %p %8x.\n", pula, *pula, pulb, *pulb);
            return false;
        }
        pula++;
        pulb++;
    }
    return true;
}

bool flash_buffer(Flash *flash, Screen *screen, int id, void *buffer, void *buf_end, const char *version, const char *descr)
{
	t_flash_address image_address;
	flash->get_image_addresses(id, &image_address);
	int address = image_address.start;
	return flash_buffer_at(flash, screen, address, image_address.has_header, buffer, buf_end, version, descr);
}

bool flash_buffer_length(Flash *flash, Screen *screen, int address, bool header, void *buffer, uint32_t length, const char *version, const char *descr)
{
    char *buf_end = (char *)buffer;
    buf_end += length;
    return flash_buffer_at(flash, screen, address, header, buffer, buf_end, version, descr);
}

bool flash_buffer_at(Flash *flash, Screen *screen, int address, bool header, void *buffer, void *buf_end, const char *version, const char *descr, int *failed_sector)
{
	if (failed_sector) {
		*failed_sector = -1;
	}
	static int last_sector = -1;
	int length = (int)buf_end - (int)buffer;
	if (length > 9000000) {
		return false;
	}
    int page_size = flash->get_page_size();
    int page = address / page_size;
    char *p;
    char *verify_buffer = new char[page_size];
    char *last_page = new char[page_size];
    uint8_t *bin = NULL;
    bool ok = true;

    //console_print(screen, "            \n");
    if(header) {
        console_print(screen, "Flashing  \033\027%s\033\037,\n  version \033\027%s\033\037..\n", descr, version);
        bin = new uint8_t[length+16];

        // For backward compatibility reasons, the length is always stored as BIG ENDIAN
        // The bootloader should deal with this, regardless of the endianness of the CPU.
        uint32_t ul = (uint32_t)length;
        bin[0] = ul >> 24;
        bin[1] = (ul >> 16) & 0xFF;
        bin[2] = (ul >> 8) & 0xFF;
        bin[3] = ul & 0xFF;

        memset(bin+4, 0, 12);
        strcpy((char*)bin+4, version);
        memcpy(bin+16, buffer, length);
        length+=16;
        p = (char *)bin;
    }
    else {
        console_print(screen, "Flashing  \033\027%s\033\037..      \n", descr);
        p = (char *)buffer;
    }

	bool do_erase = flash->need_erase();
	int sector;
    while(length > 0) {
		if (do_erase) {
			sector = flash->page_to_sector(page);
			if (sector != last_sector) {
				last_sector = sector;
				//printf("Erasing     %d   \n", sector);
				if(!flash->erase_sector(sector)) {
			        console_print(screen, "Erase failed on sector %d.\n", sector);
					last_sector = -1;
					ok = false;
					break;
				}
			}
		}
        if (length < page_size) {
            // A page is written and verified whole: what the image does not fill stays as erased
            memset(last_page, 0xFF, page_size);
            memcpy(last_page, p, length);
            p = last_page;
        }
        console_print(screen, "Programming %d  \r", page);
        int retry = 3;
        while(retry > 0) {
            retry --;
            if(!flash->write_page(page, p)) {
                console_print(screen, "Programming error on page %d.\n", page);
                continue;
            }
            if (do_erase) { // HACK: For AT45, which does not need to erase, we do not verify either; because write page size = 528 and read page size = 512. ;-)
                flash->read_page(page, verify_buffer);
                if(!my_memcmp(screen, verify_buffer, p, page_size)) {
                    console_print(screen, "Verify failed on page %d.\n", page, retry);
                    // console_print(screen, "%p %p %d\n", verify_buffer, p, page_size);
                    dump_hex_verify(p, verify_buffer, page_size);
                    continue;
                }
            }
            retry = -2;
        }
        if(retry != -2) {
			last_sector = -1;
            printf("Programming failed...\n");
            ok = false;
            break;
        }
        page ++;
        p += page_size;
        length -= page_size;
    }
    // An updater may try again after a failure, so these can't be left behind
    delete[] verify_buffer;
    delete[] last_page;
    delete[] bin;
    if (!ok && failed_sector) {
        *failed_sector = flash->page_to_sector(page);
    }
    return ok;
}
