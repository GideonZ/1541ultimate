/*
 * filetype_prg.cc
 *
 * Written by 
 *    Gideon Zweijtzer <info@1541ultimate.net>
 *    Daniel Kahlin <daniel@kahlin.net>
 *
 *  This file is part of the 1541 Ultimate-II application.
 *  Copyright (C) 200?-2011 Gideon Zweijtzer <info@1541ultimate.net>
 *  Copyright (C) 2011 Daniel Kahlin <daniel@kahlin.net>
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

#include "filetype_prg.h"
#include "x00_wrapper.h"
#include "directory.h"
#include "filemanager.h"
#include "c1541.h"
#include "c64.h"
#include "configio.h"
#include <ctype.h>

/* Drives to mount on */
extern C1541 *c1541_A;

// tester instance
FactoryRegistrator<BrowsableDirEntry *, FileType *> tester_prg(FileType :: getFileTypeFactory(), FileTypePRG :: test_type);

/*********************************************************************/
/* PRG File Browser Handling                                         */
/*********************************************************************/
#define PRGFILE_RUN       0x2201
#define PRGFILE_LOAD      0x2202
#define PRGFILE_DMAONLY   0x2205
#define PRGFILE_MOUNT_RUN 0x2203
#define PRGFILE_MOUNT_REAL_RUN 0x2204

FileTypePRG :: FileTypePRG(BrowsableDirEntry *n)
{
    node = n;
}

FileTypePRG :: ~FileTypePRG()
{
}

int FileTypePRG::fetch_context_items(IndexedList<Action *> &list)
{
    int count = 0;
    C64 *machine = C64::getMachine();
    if (!machine->exists()) {
        return 0;
    }

    list.append(new Action("Run", FileTypePRG::execute_st, PRGFILE_RUN, 0));
    list.append(new Action("Load", FileTypePRG::execute_st, PRGFILE_LOAD, 0));
    list.append(new Action("DMA", FileTypePRG::execute_st, PRGFILE_DMAONLY, 0));
    count += 3;

    if (!c1541_A)
        return count;

    BrowsableDirEntry *parentEntry = (BrowsableDirEntry *)(node->getParent());
    FileInfo *parentInfo = parentEntry->getInfo();

    int image = 0;
    if (strcasecmp("D64", parentInfo->extension) == 0) {
        image = 1541;
    } else if (strcasecmp("D71", parentInfo->extension) == 0) {
        image = 1571;
    } else if (strcasecmp("D81", parentInfo->extension) == 0) {
        image = 1581;
    }

    if (image) {
        // This file is inside a disk image, and the mode carries the image type.
        list.append(new Action("Mount & Run", FileTypePRG::execute_st, PRGFILE_MOUNT_RUN, image));
        count++;
        list.append(new Action("Real Run", FileTypePRG::execute_st, PRGFILE_MOUNT_REAL_RUN, image));
        count++;
    }
    return count;
}

// static member
FileType *FileTypePRG :: test_type(BrowsableDirEntry *obj)
{
	FileInfo *inf = obj->getInfo();
    if(strcmp(inf->extension, "PRG")==0)
        return new FileTypePRG(obj);
    // A P00 file and its kin hold a CBM program behind a header, which the loader
    // moves past, so the browser offers the same actions for them (SI-144).
    char type_letter = 0;
    if (x00_extension(inf->extension, &type_letter) && (type_letter == 'P')) {
        return new FileTypePRG(obj);
    }
    return NULL;
}

SubsysResultCode_e FileTypePRG :: execute_st(SubsysCommand *cmd)
{
	printf("PRG Select: %4x\n", cmd->functionID);
	File *file = 0;
	SubsysCommand *drive_command;
	SubsysCommand *c64_command;
	SubsysResultCode_t result = { SSRET_OK };
	
    int run_code = -1;
    int menu_action = MENU_HIDE;

	switch(cmd->functionID) {
	case PRGFILE_RUN:
        run_code = RUNCODE_DMALOAD_RUN;
        break;
    case PRGFILE_LOAD:
        run_code = RUNCODE_DMALOAD;
        break;
    case PRGFILE_MOUNT_RUN:
        run_code = RUNCODE_MOUNT_DMALOAD_RUN;
        break;
    case PRGFILE_MOUNT_REAL_RUN:
        run_code = RUNCODE_MOUNT_LOAD_RUN;
        break;
    case PRGFILE_DMAONLY:
    	run_code = 0;
        menu_action = MENU_NOP;
    	break;
    default:
        return SSRET_UNDEFINED_COMMAND;
    }

    const char *name = cmd->filename.c_str();
    printf("DMA Load.. %s\n", name);
    FileManager *fm = FileManager :: getFileManager();
    // Opened only to tell a missing file from a load that will run. The C64 subsystem opens it
    // again for the DMA load and skips an x00 header itself (SI-144).
    FRESULT fres = fm->fopen(cmd->path.c_str(), name, FA_READ, &file);
    if (file) {
        fm->fclose(file);
        file = NULL;

        if (run_code & RUNCODE_MOUNT_BIT) {
            printf("Runcode mount bit set. trying to find mount point '%s' resulted: ", cmd->path.c_str());
            FileInfo info(32);
            fres = fm->fstat(cmd->path.c_str(), info);
            printf("%s\n", FileSystem::get_error_string(fres));

            printf("Mounting %s to drive A\n", cmd->path.c_str());
            // The path is that of the disk image: "/Usb0/disk.d64/". The drive gets its folder and its name
            // apart, because a changed disk that is in the drive can be saved first, into that folder.
            const char *image = cmd->path.c_str();
            int end = strlen(image);
            if (end && (image[end - 1] == '/')) {
                end--;
            }
            int start = end;
            while (start && (image[start - 1] != '/')) {
                start--;
            }
            mstring image_folder(image, 0, start - 1); // the last index is included
            mstring image_name(image, start, end - 1);
            drive_command = new SubsysCommand(cmd->user_interface, SUBSYSID_DRIVE_A, MENU_1541_MOUNT_D64, cmd->mode,
                                              image_folder.c_str(), image_name.c_str());
            result = drive_command->execute();
            if (result.status != SSRET_OK) {
                // Drive A still holds another disk, or none. Don't start a program from that.
                C1541 :: report_mount_failure(cmd->user_interface, result.status);
                return result.status;
            }
            c64_command = new SubsysCommand(cmd->user_interface, SUBSYSID_C64, C64_DMA_LOAD_MNT, run_code, cmd->path.c_str(), cmd->filename.c_str());
        } else if (run_code) {
            SubsysResultCode_e ret = ConfigIO :: S_load_associated_config(cmd);
            if (ret == SSRET_CANNOT_OPEN_FILE) {
                ret = ConfigIO :: S_load_associated_config_usr(cmd);
            };
            c64_command = new SubsysCommand(cmd->user_interface, SUBSYSID_C64, C64_DMA_LOAD, run_code, cmd->path.c_str(), cmd->filename.c_str());
        } else {
            c64_command = new SubsysCommand(cmd->user_interface, SUBSYSID_C64, C64_DMA_LOAD_RAW, run_code, cmd->path.c_str(), cmd->filename.c_str());
        }
        c64_command->browser_path = cmd->path;
        result = c64_command->execute();
        if (cmd->user_interface) {
            cmd->user_interface->menu_response_to_action = menu_action;
        }
    } else {
        printf("Error opening file. %s\n", FileSystem::get_error_string(fres));
        return SSRET_CANNOT_OPEN_FILE;
    }
    return result.status;
}

SubsysResultCode_t FileTypePRG :: start_prg(const char *filename, bool run)
{
    int func = run ? RUNCODE_DMALOAD_RUN : RUNCODE_DMALOAD;
    SubsysCommand *c64_command = new SubsysCommand(NULL, SUBSYSID_C64, C64_DMA_LOAD, func, "", filename);
    if (ConfigIO :: S_load_associated_config(c64_command) == SSRET_CANNOT_OPEN_FILE) {
        ConfigIO :: S_load_associated_config_usr(c64_command);
    };
    return c64_command->execute(); 
}
