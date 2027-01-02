/*
 * ui_shim.h
 *
 *  A thin C layer over the app ABI for the cartridge tools: a window, a key
 *  loop that calls a poll function, dialogs, snprintf-style formatting, hex
 *  input and file helpers.
 */

#ifndef UI_SHIM_H
#define UI_SHIM_H

#include "u2p_app.h"
#include <stdarg.h>
#include <stdbool.h>
#include <string.h>

// Set by app_main before anything else runs
extern const u2p_api_t *g_api;

// Debug output to the firmware console, like printf in the firmware tools
#define LOG g_api->sys->log

// The physical function keys, as ui_run() hands them to a poll function
#define KEY_F1 0x85
#define KEY_F3 0x86
#define KEY_F5 0x87
#define KEY_F7 0x88
#define KEY_F2 0x89
#define KEY_F4 0x8A
#define KEY_F6 0x8B
#define KEY_F8 0x8C

// Poll results, identical to the firmware UIObject codes
#define MENU_CLOSE -1
#define MENU_EXIT -3

// FatFs result codes used by the tools, same values as the firmware
typedef enum {
    FR_OK = 0,
    FR_DISK_ERR = 1,
    FR_DENIED = 7,
    FR_EXIST = 8,
    FR_NOT_ENOUGH_CORE = 17,
    FR_INVALID_PARAMETER = 19
} FRESULT;

// The ABI window handle, used like the firmware Window class
typedef struct Window Window;

// A firmware dialog restores the screen that it found, which can be older than what the tool shows by then. So each
// dialog below calls the redraw function of the tool when it closes.
typedef void (*ui_redraw_fn)(void *ctx);
void ui_set_redraw(ui_redraw_fn redraw, void *ctx); // NULL while the tool has no window
int ui_popup(const char *msg, uint8_t buttons);
int ui_menu(const char *title, const char **items, int n);
int ui_string_input(const char *title, char *buf, int maxlen);
int ui_path_input(char *buf, int size);

// Borderless window at x=0, y=2, 40 x (screen height - 2), cleared
Window *window_open(void);
void window_close(Window *w);
void window_clear(Window *w);
void window_set_color(Window *w, int color);
void window_reverse_mode(Window *w, int on);
void window_move_cursor(Window *w, int x, int y);
void window_output(Window *w, const char *s);
void window_output_char(Window *w, char c);
int window_get_size_y(Window *w);

// Calls poll(obj, key) for every keymapped key until poll returns non-zero.
// Returns that value, or MENU_EXIT when the UI host is gone.
// Function keys arrive as KEY_F1..KEY_F8, whatever interface the machine presents.
typedef int (*ui_poll_fn)(void *obj, int key);
int ui_run(void *obj, ui_poll_fn poll);

// The physical function key behind a keymapped code, or the code unchanged
int ui_fkey_pressed(int c);

// Supports %d %u %x %X %s %c %%, a '0' flag, a width and a precision for %s
int ui_snprintf(char *buf, int size, const char *fmt, ...);
int ui_vsnprintf(char *buf, int size, const char *fmt, va_list ap);

// String box for up to max_digits hex digits; returns the value or -1
int ui_hex_input(const char *prompt, int max_digits);

// Files: path and name are joined with '/', like FileManager::fopen(path, name)
void *file_open(const char *path, const char *name, const char *mode);
int file_read(void *f, void *buf, int len);
int file_write(void *f, const void *buf, int len);
int file_seek(void *f, long offset);
void file_close(void *f);

// Asks for a file name (max 22 chars, buffer holds the default), fixes it,
// sets the extension and creates the file in path, asking before it
// overwrites an existing file. Same flow as the firmware create_user_file().
FRESULT create_user_file(const char *message, const char *ext, const char *path, void **f, char *buffer);

#endif
