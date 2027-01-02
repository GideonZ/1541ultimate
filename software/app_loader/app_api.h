/*
 * app_api.h
 *
 * The functions the firmware offers to an app, ABI major version 1. See doc/app_loader.md.
 *
 * The firmware calls app_main(api, ctx). 'api' holds one pointer per area, each to a table of functions.
 *
 *  - A table starts with its own size and only grows at its end. Anything else needs a new major version.
 *  - U2P_HAS() tells whether a function exists in the running firmware. An app needs it only for functions that
 *    are newer than the oldest firmware it supports.
 *  - A function that returns an int returns a negative u2p_err_e when it fails, unless its comment says otherwise.
 *
 * The SDK in software/appsdk includes this file, so it has to compile as C.
 */

#ifndef APP_LOADER_APP_API_H_
#define APP_LOADER_APP_API_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define U2P_ABI_MAJOR 1

enum u2p_err_e {
    U2P_OK = 0,
    U2P_ERR_ARG = -1, /* an argument is missing or out of range */
    U2P_ERR_IO = -2,  /* the file could not be read or written */
};

/* Whether 'field' of the table 't' exists in this firmware */
#define U2P_HAS(t, field) ((t) && ((t)->size >= offsetof(__typeof__(*(t)), field) + sizeof((t)->field)) && (t)->field)

/* How the app was started */
typedef struct u2p_app_context_s
{
    uint32_t size;
    const char *app_path;      /* full path of the app file */
    const char *action;        /* action of the menu entry from the manifest, NULL for "Run App" */
    const char *selected_file; /* full path of the file whose context menu was used, else NULL */
} u2p_app_context_t;

typedef struct u2p_sys_api_s
{
    uint32_t size;
    int (*log)(const char *fmt, ...); /* printf to the firmware log, at most 255 characters */
    void (*delay_ms)(uint32_t ms);
    uint32_t (*tick_ms)(void);
} u2p_sys_api_t;

/* Memory that the app does not free is freed when it returns. */
typedef struct u2p_mem_api_s
{
    uint32_t size;
    void *(*malloc)(size_t size);
    void (*free)(void *ptr);
    void *(*realloc)(void *ptr, size_t size);
} u2p_mem_api_t;

/* Files by full path, such as "/Usb0/dir/file". A file that the app leaves open is closed when it returns. */
typedef struct u2p_fs_api_s
{
    uint32_t size;
    void *(*fopen)(const char *path, const char *mode);  /* "r", or "w" to create or replace; NULL on failure */
    int (*fread)(void *file, void *buf, int len);        /* bytes read, less than len at the end of the file */
    int (*fwrite)(void *file, const void *buf, int len); /* bytes written, less than len when the disk is full */
    int (*fseek)(void *file, uint32_t pos);              /* from the start of the file */
    int (*fclose)(void *file);
    int (*exists)(const char *path); /* 1 or 0 */
} u2p_fs_api_t;

/* Dialogs, keys and windows on the screen of the menu that started the app */
typedef struct u2p_ui_api_s
{
    uint32_t size;

    int (*popup)(const char *msg, uint8_t buttons);             /* the pressed one of 'buttons' (BUTTON_*) */
    int (*menu)(const char *title, const char **items, int n);  /* index, or negative when cancelled */
    int (*string_input)(const char *title, char *buf, int len); /* positive when confirmed; up to len characters */
    int (*path_input)(char *buf, int size);                     /* 1 when a directory was picked */

    /* The next key after the keymapper, -1 when there is none, -2 when the screen is gone. The app then has to
     * return. */
    int (*getch)(void);
    int (*fkey)(int n); /* the code that getch returns for function key n (1 to 8) */

    int (*color)(int which); /* U2P_COLOR_* */

    /* A window below the title. A width or height of 0 means all of the screen. screen_open_full has neither a
     * title nor a border. */
    void *(*screen_open)(const char *title, int width, int height);
    void *(*screen_open_full)(void);
    void (*screen_close)(void *win);

    void (*win_clear)(void *win);
    void (*win_set_color)(void *win, int color);
    void (*win_reverse_mode)(void *win, int on);
    void (*win_move_cursor)(void *win, int x, int y);
    void (*win_putc)(void *win, char c);
    void (*win_puts)(void *win, const char *s);
    int (*win_get_size_y)(void *win);
} u2p_ui_api_t;

enum u2p_color_e {
    U2P_COLOR_TEXT = 0,
    U2P_COLOR_BACKGROUND = 1,
    U2P_COLOR_SELECTED = 2,
    U2P_COLOR_BORDER = 3,
};

/* The bus of the stopped C64, and the cartridge in its port */
typedef struct u2p_c64_api_s
{
    uint32_t size;
    uint8_t (*peek)(uint16_t addr);
    void (*poke)(uint16_t addr, uint8_t value);
    int (*read)(uint16_t addr, void *dest, int len); /* len, or an error when the range passes $FFFF */

    uint8_t (*cart_detect)(void); /* the GAME (bit 0) and EXROM (bit 1) lines; 3 means no cartridge */
    int (*cart_preference)(void); /* Cartridge Preference: 0 Auto, 1 Internal, 2 External, 3 Manual */

    /* cart_setup_bus makes the cartridge visible to peek, poke and read: only the external bus is on, and the CPU
     * port selects the ROMs and I/O. cart_restore_bus puts everything back, as does the end of the app. */
    void (*cart_setup_bus)(void);
    void (*cart_restore_bus)(void);
    void (*cart_mode)(uint8_t mode); /* GAME and EXROM driven by the Ultimate: 0 none, 2 Ultimax */
} u2p_c64_api_t;

typedef struct u2p_api_s
{
    uint32_t size;
    uint32_t abi_major;
    const char *firmware_version;

    const u2p_sys_api_t *sys;
    const u2p_mem_api_t *mem;
    const u2p_fs_api_t *fs;
    const u2p_ui_api_t *ui;
    const u2p_c64_api_t *c64;
} u2p_api_t;

/* Every app implements this. It returns 0 on success. */
int app_main(const u2p_api_t *api, const u2p_app_context_t *ctx);

#ifdef __cplusplus
} // extern "C"
#endif

#endif /* APP_LOADER_APP_API_H_ */
