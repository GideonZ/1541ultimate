/*
 * update_unattended.h
 *
 * Starting the updater in an update file without a menu and without
 * questions. Every product has one update file type, and that implements
 * update_start_unattended() for its file format.
 */
#ifndef UPDATE_UNATTENDED_H
#define UPDATE_UNATTENDED_H

#include <stdint.h>
#include <string.h>
#include "file.h"
#include "subsys.h"
#include "update_options.h"

// `flags` are those of update_options.h. On SSRET_OK the updater starts a
// second later, so that the caller can still answer whoever asked. Otherwise
// nothing has changed; `error` then says why, or is NULL when the result code
// says it all.
// Weak: a product whose update file type does not have it has no unattended
// update.
SubsysResultCode_e update_start_unattended(const char *pathname, uint32_t flags, const char **error) __attribute__((weak));

// The marker as the application knows it. The flags behind it are set, so the
// search below passes over this copy when it meets it in an update file.
static const t_update_options update_options_wanted =
    { UPDATE_OPTIONS_MARKER_INIT, UPDATE_UNATTENDED, ~(uint32_t)UPDATE_UNATTENDED };

// Whether `at` holds the options of an updater as it is built: the marker and
// behind it the unset pair of flags.
static inline bool update_options_unset(const uint8_t *at)
{
    uint32_t pair[2];
    const uint32_t unset[2] = { UPDATE_OPTIONS_UNSET_INIT };
    if (memcmp(at, update_options_wanted.marker, UPDATE_OPTIONS_MARKER_LEN) != 0) {
        return false;
    }
    memcpy(pair, at + UPDATE_OPTIONS_MARKER_LEN, sizeof(pair));
    return pair[0] == unset[0] && pair[1] == unset[1];
}

// Reads `length` bytes of an update file without loading them, and looks for
// the place where its updater takes its flags. `address` is where the first of
// these bytes goes when the file is loaded. Each place found adds one to
// `found` and leaves the address of the flags in `options`. False when the
// file could not be read.
static inline bool update_scan_options(File *file, uint32_t address, uint32_t length, int *found, uint32_t *options)
{
    const uint32_t chunk = 4096;
    const uint32_t overlap = sizeof(t_update_options) - 1;
    uint8_t *buffer = new uint8_t[chunk + overlap];
    uint32_t kept = 0; // bytes of the last chunk in front of the buffer
    bool ok = true;

    while (length) {
        uint32_t now = (length < chunk) ? length : chunk;
        uint32_t bytes_read = 0;
        file->read(buffer + kept, now, &bytes_read);
        if (bytes_read != now) {
            ok = false;
            break;
        }
        uint32_t have = kept + now;
        for (uint32_t i = 0; i + sizeof(t_update_options) <= have; i++) {
            if (buffer[i] == (uint8_t)update_options_wanted.marker[0] && update_options_unset(buffer + i)) {
                (*found)++;
                *options = address - kept + i + UPDATE_OPTIONS_MARKER_LEN;
            }
        }
        address += now;
        length -= now;
        kept = (have < overlap) ? have : overlap;
        memmove(buffer, buffer + have - kept, kept);
    }
    delete[] buffer;
    return ok;
}

// Whether the flags of the updater that is now in memory are at `options`. The
// place was found in the file before it was loaded; what was loaded is what
// counts, should the file have changed in between.
static inline bool update_options_in_place(const void *options)
{
    return update_options_unset((const uint8_t *)options - UPDATE_OPTIONS_MARKER_LEN);
}

// Writes the flags where the loaded updater reads them.
static inline void update_write_options(void *options, uint32_t flags)
{
    uint32_t pair[2] = { flags, ~flags };
    memcpy(options, pair, sizeof(pair));
}

#endif
