/*
 * filetype_u2p.cc
 *
 * Written by 
 *    Gideon Zweijtzer <info@1541ultimate.net>
 *
 *  This file is part of the 1541 Ultimate-II application.
 *  Copyright (C) 200?-2015 Gideon Zweijtzer <info@1541ultimate.net>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "filetype_u2p.h"
#include "filemanager.h"
#include "menu.h"
#include "userinterface.h"
#include "c64.h"
#include "browsable_root.h"
#include "product.h"

extern "C" {
	#include "dump_hex.h"
}

#ifdef U64
#ifndef RISCV
#include "esp32.h"
#endif
#endif
#include "acia.h"
#include "update_unattended.h"
#include "FreeRTOS.h"
#include "task.h"

// tester instance
FactoryRegistrator<BrowsableDirEntry *, FileType *> tester_u2p(FileType :: getFileTypeFactory(), FileTypeUpdate :: test_type);

#define UPDATE_RUN 0x7501

// Set from the moment an unattended update is accepted until its updater runs.
static bool unattended_pending = false;

/*************************************************************/
/* Update File Browser Handling                              */
/*************************************************************/

FileTypeUpdate :: FileTypeUpdate(BrowsableDirEntry *br, int format)
{
	printf("Creating Update type from info: %s\n", br->getName());
	browsable = br;
    this->format = format;
}

FileTypeUpdate :: ~FileTypeUpdate()
{
}


int FileTypeUpdate :: fetch_context_items(IndexedList<Action *> &list)
{
    int count = 0;
	list.append(new Action("Run Update", FileTypeUpdate :: execute, UPDATE_RUN, format ));
	count++;
    return count;
}

FileType *FileTypeUpdate :: test_type(BrowsableDirEntry *br)
{
	FileInfo *inf = br->getInfo();
	uint32_t cap = getFpgaCapabilities();

    if(strcmp(inf->extension, "CFW")==0) { // Commodore compatible multi-target firmware
        return new FileTypeUpdate(br, 1);
    }

    if (getFpgaType() >= 3) {
        return NULL; // From 3 onwards, we only support "cfw"
    }

    if(strcmp(inf->extension, getProductUpdateFileExtension())==0)
        return new FileTypeUpdate(br, 0);
    return NULL;
}

void (*function)();

void jump_run(uint32_t a)
{
    uint32_t *dp = (uint32_t *)&function;
    *dp = a;
    ioWrite8(ITU_IRQ_GLOBAL, 0);
    function();
    while(1)
    	;
}

SubsysResultCode_e FileTypeUpdate :: execute(SubsysCommand *cmd)
{
    if (unattended_pending) {
        // Two loads into the same memory would leave neither updater whole.
        cmd->user_interface->popup("An update is about to start", BUTTON_OK);
        return SSRET_NO_LOCK;
    }
	File *file = 0;
    int remain;

    FileManager *fm = FileManager :: getFileManager();
    FileInfo inf(32);
    fm->fstat(cmd->path.c_str(), cmd->filename.c_str(), inf);
	remain = inf.size;

	printf("Update Load.. %s\n", cmd->filename.c_str());
	FRESULT fres = fm->fopen(cmd->path.c_str(), cmd->filename.c_str(), FA_READ, &file);
    if ((fres != FR_OK) || !file) {
		printf("Error opening file.\n");
        cmd->user_interface->popup(FileSystem :: get_error_string(fres), BUTTON_OK);
		return SSRET_CANNOT_OPEN_FILE;
    }

    uint32_t start = 0;
    if (cmd->mode == 0) {
        start = load_format_0(cmd, file, remain);
    } else {
        start = load_format_1(cmd, file, remain);
    }
    fm->fclose(file);
    // this is a hack!
    cmd->user_interface->host->release_ownership();
    file = NULL;
#if U64
#ifndef RISCV
    esp32.Quit();
#endif
#endif
#ifndef RECOVERYAPP
    acia.deinit();
#endif
    if (start) {
        jump_run(start);
    }
    return SSRET_OK;
}


uint32_t FileTypeUpdate :: load_format_0(SubsysCommand *cmd, File *file, uint32_t remain)
{
	uint32_t bytes_read;
	bool progress;
	int sectors;
    int secs_per_step;
    int bytes_per_step;
    int total_bytes_read;
    uint8_t *dest;

	struct {
		uint32_t load;
		uint32_t length;
		uint32_t start;
	} header;
	uint32_t start = 0;

    total_bytes_read = 0;
    // load file in REU memory
    while(remain) {
        file->read(&header, 12, &bytes_read);
        remain -= bytes_read;
        total_bytes_read += bytes_read;
        if (header.start)
            start = header.start;
        if (bytes_read == 12) {
            dest = (uint8_t *)(header.load);
            file->read(dest, header.length, &bytes_read);
            remain -= bytes_read;
            total_bytes_read += bytes_read;
        }
    }
    return start;
}

#define FINGERPRINT 0x4115ADDE

typedef struct {
    uint32_t fingerprint; // 0xDEAD1541
    char prod_family[16]; // If set, only the product family needs to match
    char prod_name[16];   // It family is not set, the exact product name needs to match
} t_update_pre_header;

uint32_t FileTypeUpdate :: load_format_1(SubsysCommand *cmd, File *file, uint32_t remain)
{
	uint32_t bytes_read;
	bool progress;
	int sectors;
    int secs_per_step;
    int bytes_per_step;
    int total_bytes_read;
    uint8_t *dest;

    t_update_pre_header pre_header;

    file->read(&pre_header, sizeof(pre_header), &bytes_read);
    remain -= bytes_read;
    total_bytes_read += bytes_read;

    if (bytes_read != sizeof(pre_header) || pre_header.fingerprint != FINGERPRINT) {
        cmd->user_interface->popup("Invalid Update Image", BUTTON_OK);
        return 0;
    }
    if (pre_header.prod_family[0]) {
        if (strncmp(pre_header.prod_family, getProductFamily(), 16) != 0) {
            cmd->user_interface->popup("Wrong Product Family", BUTTON_OK);
            return 0;
        }
    }
    if (pre_header.prod_name[0]) {
        if (strncmp(pre_header.prod_name, getProductString(), 16) != 0) {
            cmd->user_interface->popup("Update for Wrong Product", BUTTON_OK);
            return 0;
        }
    }
    return load_format_0(cmd, file, remain);
}

/*************************************************************/
/* Unattended update                                         */
/*************************************************************/

typedef struct {
    File *file;
    uint32_t body;    // where the first segment header is in the file
    uint32_t size;    // of the file
    uint32_t options; // where the loaded updater reads its flags
    uint32_t flags;
} t_unattended_update;

// Loads the segments of an update file as load_format_0() does, and stops at
// the first one that is not there in full. Returns the start address, or 0
// when the file did not load: then nothing of it may be started.
uint32_t FileTypeUpdate :: load_checked(File *file, uint32_t remain)
{
    struct {
        uint32_t load;
        uint32_t length;
        uint32_t start;
    } header;
    uint32_t bytes_read;
    uint32_t start = 0;

    while (remain) {
        bytes_read = 0;
        file->read(&header, 12, &bytes_read);
        if (bytes_read != 12 || remain < 12 || header.length > remain - 12) {
            return 0;
        }
        remain -= 12;
        if (header.start) {
            start = header.start;
        }
        bytes_read = 0;
        file->read((void *)header.load, header.length, &bytes_read);
        if (bytes_read != header.length) {
            return 0;
        }
        remain -= header.length;
    }
    return start;
}

// Reads the update file through without loading it, and looks for the place
// where its updater takes the flags of update_options.h. Returns what is wrong
// with the file, or NULL when the updater can run unattended; `body` is then
// the offset of the first segment and `options` the address of the flags once
// the file is loaded.
const char *FileTypeUpdate :: check_unattended(File *file, uint32_t remain, int format, uint32_t *body, uint32_t *options)
{
    uint32_t bytes_read;
    *body = 0;

    if (format == 1) {
        t_update_pre_header pre_header;
        file->read(&pre_header, sizeof(pre_header), &bytes_read);
        if (bytes_read != sizeof(pre_header) || pre_header.fingerprint != FINGERPRINT) {
            return "Invalid Update Image";
        }
        if (pre_header.prod_family[0] && strncmp(pre_header.prod_family, getProductFamily(), 16) != 0) {
            return "Wrong Product Family";
        }
        if (pre_header.prod_name[0] && strncmp(pre_header.prod_name, getProductString(), 16) != 0) {
            return "Update for Wrong Product";
        }
        *body = sizeof(pre_header);
        remain -= sizeof(pre_header);
    }

    const char *error = NULL;
    uint32_t start = 0;
    int found = 0;

    struct {
        uint32_t load;
        uint32_t length;
        uint32_t start;
    } header;

    while (remain && !error) {
        file->read(&header, 12, &bytes_read);
        if (bytes_read != 12 || remain < 12 || header.length > remain - 12) {
            error = "Update file is cut short";
            break;
        }
        remain -= 12;
        if (header.start) {
            start = header.start;
        }
        if (!update_scan_options(file, header.load, header.length, &found, options)) {
            error = "Update file cannot be read";
            break;
        }
        remain -= header.length;
    }

    if (error) {
        return error;
    }
    if (!start) {
        return "Update file has no start address";
    }
    if (found != 1) {
        // None: an updater from before unattended updates, which asks on the
        // screen. More than one: no telling which of them the updater reads.
        return "The updater in this file cannot run unattended";
    }
    return NULL;
}

SubsysResultCode_e FileTypeUpdate :: start_unattended(const char *pathname, uint32_t flags, const char **error)
{
    *error = NULL;
    if (unattended_pending) {
        *error = "An update is about to start";
        return SSRET_NO_LOCK;
    }
    // The updater takes the screen for itself, so it does not start under a
    // menu that is open on the machine.
    if (UserInterface :: anyMenuActive()) {
        *error = "A menu is open on the machine";
        return SSRET_NO_LOCK;
    }

    FileManager *fm = FileManager :: getFileManager();
    FileInfo inf(32);
    if (fm->fstat(pathname, inf) != FR_OK) {
        return SSRET_CANNOT_OPEN_FILE;
    }
    int format;
    if (strcmp(inf.extension, "CFW") == 0) {
        format = 1;
    } else if ((getFpgaType() < 3) && (strcmp(inf.extension, getProductUpdateFileExtension()) == 0)) {
        format = 0;
    } else {
        *error = "Not an update file for this product";
        return SSRET_ERROR_IN_FILE_FORMAT;
    }

    File *file = NULL;
    FRESULT fres = fm->fopen(pathname, FA_READ, &file);
    if ((fres != FR_OK) || !file) {
        return SSRET_CANNOT_OPEN_FILE;
    }

    t_unattended_update *update = new t_unattended_update;
    update->file = file;
    update->size = inf.size;
    update->flags = flags | UPDATE_UNATTENDED;
    *error = check_unattended(file, inf.size, format, &update->body, &update->options);
    if (*error) {
        fm->fclose(file);
        delete update;
        return SSRET_ERROR_IN_FILE_FORMAT;
    }

    unattended_pending = true;
    if (xTaskCreate(unattended_task, "Unattended Update", configMINIMAL_STACK_SIZE, update, PRIO_MAIN, NULL) != pdPASS) {
        unattended_pending = false;
        fm->fclose(file);
        delete update;
        return SSRET_OUT_OF_MEMORY;
    }
    return SSRET_OK;
}

void FileTypeUpdate :: unattended_task(void *context)
{
    t_unattended_update *update = (t_unattended_update *)context;

    vTaskDelay(1000 / portTICK_PERIOD_MS); // whoever asked gets the answer first

    uint32_t start = 0;
    if (update->file->seek(update->body) == FR_OK) {
        start = load_checked(update->file, update->size - update->body);
    }
    FileManager :: getFileManager()->fclose(update->file);

    void *options = (void *)(uintptr_t)update->options;
    if (start && update_options_in_place(options)) {
        update_write_options(options, update->flags);
#if U64
#ifndef RISCV
        esp32.Quit();
#endif
#endif
#ifndef RECOVERYAPP
        acia.deinit();
#endif
        jump_run(start);
    }
    printf("Unattended update: the file could not be loaded.\n");
    unattended_pending = false;
    delete update;
    vTaskDelete(NULL);
}

SubsysResultCode_e update_start_unattended(const char *pathname, uint32_t flags, const char **error)
{
    return FileTypeUpdate :: start_unattended(pathname, flags, error);
}
