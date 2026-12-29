#ifndef LAUNCH_PATH_POLICY_H
#define LAUNCH_PATH_POLICY_H

// What each C64 subsystem command does to the browser's launch directory
// (launch_path.h). C64_Subsys::executeCommand calls both with the subsystem mutex
// held, which is what keeps another launch from coming between a browser launch
// and its capture.

#include "launch_path.h"
#include "c64.h"
#include <filemanager.h>

// Before the command runs: everything that starts a program or loads a whole one
// ends the previous capture, as does taking the power off. Resets do not need
// listing, the reset counter ends the capture. Plain memory writes (C64_DMA_RAW_WRITE:
// REST writemem, socket DMAWRITE, keyboard injection) are no launch and leave it alone;
// a program put into memory that way is not noticed, like one LOADed in BASIC.
inline void launch_path_before_command(int function_id)
{
    switch (function_id) {
    case C64_START_CART:
    case C64_DMA_LOAD:
    case C64_DMA_LOAD_MNT:
    case C64_DMA_LOAD_RAW:
    case C64_DRIVE_LOAD:
    case C64_DMA_BUFFER:
    case MENU_C64_POWEROFF:
        launch_path_clear();
        break;
    default:
        break;
    }
}

// The directory COPY_UI_PATH reports for a browser path. A program started from inside
// a disk image, or from a directory inside an image format, has the browser in the
// image; the answer is then the directory that holds the outermost image. An image is
// the first component of the path that the file system reports as a file: a real
// directory is never trimmed, whatever its name (FileManager::fstat does not enter
// an image for the last component, find_pathentry(..., false), filemanager.cc:921-935,
// and a file entry has no AM_DIR). The lookups run in the file browser's task, in
// executeCommand, never in the UCI task. out gets the path as it is when a component
// cannot be looked up; false when there is nothing to report (too long for the buffer).
inline bool launch_path_holding_dir(const char *path, char *out, size_t size)
{
    size_t length = strlen(path);
    if ((length == 0) || (length >= size)) {
        return false;
    }
    strcpy(out, path);
    FileManager *fm = FileManager::getFileManager();
    FileInfo info(32);
    char prefix[LAUNCH_PATH_MAX];
    size_t i = 0;
    while (path[i]) {
        while (path[i] == '/') {
            i++;
        }
        if (!path[i]) {
            break;
        }
        size_t start = i;
        while (path[i] && (path[i] != '/')) {
            i++;
        }
        memcpy(prefix, path, i);
        prefix[i] = 0;
        if (fm->fstat(prefix, info) != FR_OK) {
            return true;
        }
        if (!(info.attrib & AM_DIR)) {
            size_t end = start;
            while ((end > 1) && (path[end - 1] == '/')) {
                end--;
            }
            if (end == 0) { // an image as the first component: the root
                strcpy(out, "/");
            } else {
                memcpy(out, path, end);
                out[end] = 0;
            }
            return true;
        }
    }
    return true;
}

// After the command ran, its reset (if any) is counted: a launch the file browser
// made, and that succeeded, is captured. The browser names its directory in the
// command; from_browser is whether the command has a user interface at all.
inline void launch_path_after_command(int function_id, bool from_browser,
                                      const char *browser_path, bool succeeded)
{
    if (!succeeded || !from_browser || !browser_path || !*browser_path) {
        return;
    }
    switch (function_id) {
    case C64_DMA_LOAD:
    case C64_DMA_LOAD_MNT:
    case C64_DMA_LOAD_RAW:
    case C64_DRIVE_LOAD:
        char holding[LAUNCH_PATH_MAX];
        if (launch_path_holding_dir(browser_path, holding, sizeof(holding))) {
            launch_path_set(holding);
        }
        break;
    default:
        break;
    }
}

#endif
