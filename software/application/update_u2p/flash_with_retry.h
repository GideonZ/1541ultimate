#ifndef FLASH_WITH_RETRY_H
#define FLASH_WITH_RETRY_H

#include <stdio.h>
#include "FreeRTOS.h"
#include "task.h"
#include "prog_flash.h"
#include "userinterface.h"

// Writes one image, and does not return before that has worked. After a failure the flash holds
// half an image: the machine may not start any more once it is switched off, so all there is to
// do is to try again, for as long as this updater runs.
// A new try erases the image's sectors again. No two images may share a sector.
static void flash_with_retry(Flash *flash, Screen *screen, UserInterface *ui, int address, bool header,
        void *start, void *end, const char *version, const char *descr)
{
    static const char *button[] = { " Try again " };
    char msg[128];

    while (!flash_buffer_at(flash, screen, address, header, start, end, version, descr)) {
        // Lines of 38 characters at most: the popup has to fit on a 40 column screen
        snprintf(msg, sizeof(msg), "Write failed:\n%s\nDo NOT switch off now! The machine\nmay not start again.", descr);
        // The popup also closes with the menu button, or at once when there is no C64 to show it on.
        // Only the button starts a new try.
        while (ui->popup(msg, 1, button, "t") != 1) {
            vTaskDelay(20);
        }
        flash->protect_disable(); // in case it failed because this did not work the first time
    }
}

#endif
