#ifndef FLASH_WITH_RETRY_H
#define FLASH_WITH_RETRY_H

#include <stdio.h>
#include "FreeRTOS.h"
#include "task.h"
#include "prog_flash.h"
#include "userinterface.h"

// Set as soon as the old firmware in the flash is not complete any more
static bool firmware_changed = false;

// A checksum over the flash sector that holds this address. False when it can't be read.
static bool sum_sector(Flash *flash, int address, uint32_t &sum)
{
    int page_size = flash->get_page_size();
    int page = address / page_size;
    int sector = flash->page_to_sector(page);
    uint8_t *buffer = new uint8_t[page_size];
    bool ok = true;
    sum = 2166136261u; // FNV-1a
    for (; ok && (flash->page_to_sector(page) == sector); page++) {
        ok = flash->read_page(page, buffer);
        for (int i = 0; ok && (i < page_size); i++) {
            sum = (sum ^ buffer[i]) * 16777619u;
        }
    }
    delete[] buffer;
    return ok;
}

// Writes one image. After a failure the flash normally holds half an image: the machine may not
// start any more once it is switched off, so all there is to do is to try again, for as long as
// this updater runs.
// Only when nothing was written yet, because the flash is locked for example, there is a way out:
// then this returns false, and the caller must not write anything else.
// A new try erases the image's sectors again. No two images may share a sector.
static bool flash_with_retry(Flash *flash, Screen *screen, UserInterface *ui, int address, bool header,
        void *start, void *end, const char *version, const char *descr)
{
    static const char *button[] = { " Try again ", " Cancel " };
    char msg[128];
    uint32_t before = 0, now = 0;
    int first_sector = flash->page_to_sector(address / flash->get_page_size());
    int failed_sector;

    if (!firmware_changed && !(flash->need_erase() && sum_sector(flash, address, before))) {
        firmware_changed = true; // can't tell afterwards, so expect the worst
    }
    while (!flash_buffer_at(flash, screen, address, header, start, end, version, descr, &failed_sector)) {
        // The first sector alone does not tell: the new image may begin just like the old one
        if ((failed_sector != first_sector) || !sum_sector(flash, address, now) || (now != before)) {
            firmware_changed = true;
        }
        // Lines of 37 characters at most: the popup has to fit on a 40 column screen
        snprintf(msg, sizeof(msg), "Write failed:\n%s\n%s", descr, firmware_changed ?
                "Do NOT switch off now! The machine\nmay not start again." :
                "Your firmware was not changed.\nYou can cancel and switch off.");
        // The popup also closes with the menu button, or at once when there is no C64 to show it on.
        // Only the buttons count, and Cancel only when it is there.
        int choice;
        while (((choice = ui->popup(msg, firmware_changed ? 1 : 2, button, "tc")) != 1) &&
                (firmware_changed || (choice != 2))) {
            vTaskDelay(20);
        }
        if (choice == 2) {
            return false;
        }
        flash->protect_disable(); // in case it failed because this did not work the first time
    }
    firmware_changed = true;
    return true;
}

#endif
