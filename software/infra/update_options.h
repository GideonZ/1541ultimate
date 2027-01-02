/*
 * update_options.h
 *
 * How the application tells an updater what to do without asking.
 *
 * An updater that can run unattended carries one t_update_options, with the
 * marker below in front and no flags set. The application looks for the marker
 * in the update file. When it is there exactly once, the application sets the
 * flags in the image it has loaded, and then starts the updater. An update
 * file without the marker holds an updater that asks its questions on the
 * screen, so the application does not start it for an unattended update.
 *
 * An update file carries a copy of the application too, and the application
 * knows the marker. So the search counts the marker only where the flags behind
 * it are unset, which is how an updater is built and how the application's own
 * copy is not.
 */
#ifndef UPDATE_OPTIONS_H
#define UPDATE_OPTIONS_H

#include <stdint.h>

#define UPDATE_OPTIONS_MARKER_LEN 16

// "UPDATE-OPTIONS-1", without a terminator
#define UPDATE_OPTIONS_MARKER_INIT \
    { 'U', 'P', 'D', 'A', 'T', 'E', '-', 'O', 'P', 'T', 'I', 'O', 'N', 'S', '-', '1' }

// Ask nothing. The configuration and the Flash Disk are kept, unless
// UPDATE_RESET_CONFIG or UPDATE_REFORMAT_FLASH say otherwise.
#define UPDATE_UNATTENDED      0x00000001
// Unattended only: reformat the Flash Disk before the files are written.
#define UPDATE_REFORMAT_FLASH  0x00000002
// Unattended only: also flash the WiFi module, where the updater asks for it.
#define UPDATE_WIFI_MODULE     0x00000004
// Unattended only: reset the configuration to its defaults after the update.
#define UPDATE_RESET_CONFIG    0x00000010

typedef struct {
    char     marker[UPDATE_OPTIONS_MARKER_LEN];
    uint32_t flags;
    uint32_t flags_inverted; // ~flags; when it is not, the updater asks
} t_update_options;

// The flags an updater is built with: none.
#define UPDATE_OPTIONS_UNSET_INIT 0, 0xFFFFFFFF

// True when the two words are a valid pair, as the application writes them.
static inline int update_options_valid(uint32_t flags, uint32_t flags_inverted)
{
    return flags_inverted == ~flags;
}

#endif
