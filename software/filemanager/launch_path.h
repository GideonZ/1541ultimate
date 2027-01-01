#ifndef LAUNCH_PATH_H
#define LAUNCH_PATH_H

// The directory the file browser was in at its last launch of a program, for the
// UCI DOS command COPY_UI_PATH. One copy for the whole machine, because both DOS
// targets answer from it.
//
// What it reports is the directory of the last browser launch since the last C64
// reset or other launch. A capture is valid only while no C64 reset has been counted
// since it was made, and a launch that does not come from the browser, or a power
// off, clears it (launch_path_policy.h). For a program started from inside a disk
// image it is the directory that holds the (outermost) image, not a path inside it. It cannot see a program that returns to
// BASIC without a reset and a different program the user then loads by hand.
// The reset counter is bumped by the reset interrupt, which fires while the reset
// line is held, i.e. inside the very launch that reset the C64; so the capture is
// made at the end of that launch, with the subsystem mutex still held.
//
// Header only, so every target that links one of its users links the others.
// The UCI task reads it: nothing here may wait, only a short critical section
// around a copy.

#include <stdint.h>
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"

#define LAUNCH_PATH_MAX 256

struct LaunchPath {
    volatile uint32_t reset_count;   // written by the reset interrupt only
    uint32_t epoch;                  // reset_count when the path was captured
    bool valid;
    char path[LAUNCH_PATH_MAX];
};

inline LaunchPath &launch_path_state(void)
{
    static LaunchPath state;
    return state;
}

// Reset interrupt: the C64 was reset, whatever was launched before is gone.
inline void launch_path_note_reset(void)
{
    launch_path_state().reset_count++;
}

// A launch that did not come from the browser, or a power off.
inline void launch_path_clear(void)
{
    portENTER_CRITICAL();
    launch_path_state().valid = false;
    portEXIT_CRITICAL();
}

// The browser launched a program from this directory, and the launch is done.
inline void launch_path_set(const char *path)
{
    LaunchPath &s = launch_path_state();
    portENTER_CRITICAL();
    if (strlen(path) < LAUNCH_PATH_MAX) {
        strcpy(s.path, path);
        s.epoch = s.reset_count;
        s.valid = true;
    } else {
        s.valid = false; // never a cut-off path
    }
    portEXIT_CRITICAL();
}

// Copies the captured path to dest (size bytes); false when there is none.
inline bool launch_path_get(char *dest, size_t size)
{
    LaunchPath &s = launch_path_state();
    bool ok = false;
    portENTER_CRITICAL();
    if (s.valid && (s.epoch == s.reset_count) && (strlen(s.path) < size)) {
        strcpy(dest, s.path);
        ok = true;
    }
    portEXIT_CRITICAL();
    return ok;
}

#endif
