/*
 * app_tables.cc
 *
 * App loader: the function tables handed to an app. Most entries only pass the call on to the firmware.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "app_c64.h"
#include "app_resources.h"
#include "app_tables.h"
#include "keyboard.h"
#include "screen.h"
#include "tree_browser.h"
#include "userinterface.h"
#include "versions.h"

static UserInterface *ui = NULL;

void app_tables_set_ui(UserInterface *user_interface) { ui = user_interface; }

/* sys */

static int sys_log(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    printf("%s", buf);
    return len;
}

static void sys_delay_ms(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

static uint32_t sys_tick_ms(void) { return xTaskGetTickCount() * portTICK_PERIOD_MS; }

/* ui */

static int ui_popup(const char *msg, uint8_t buttons) { return ui->popup(msg, buttons); }

static int ui_menu(const char *title, const char **items, int n) { return ui->choice(title, items, n); }

static int ui_string_input(const char *title, char *buf, int len) { return ui->string_box(title, buf, len); }

static int ui_path_input(char *buf, int size)
{
    mstring path;
    if (!buf || (size < 1) || !pick_path(ui, path) || (path.length() >= size)) {
        return 0;
    }
    strcpy(buf, path.c_str());
    return 1;
}

static int ui_getch(void)
{
    int key = ui->keyboard->getch();
    return (key < 0) ? key : ui->keymapper(key, e_keymap_default);
}

static int ui_fkey(int n)
{
    static const int keys[] = {KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8};
    return ((n < 1) || (n > 8)) ? U2P_ERR_ARG : ui->keymapper(keys[n - 1], e_keymap_default);
}

static int ui_color(int which)
{
    switch (which) {
    case U2P_COLOR_TEXT:
        return ui->color_fg;
    case U2P_COLOR_BACKGROUND:
        return ui->color_bg;
    case U2P_COLOR_SELECTED:
        return ui->color_sel;
    case U2P_COLOR_BORDER:
        return ui->color_border;
    default:
        return U2P_ERR_ARG;
    }
}

static void *ui_screen_open(const char *title, int width, int height)
{
    Screen *screen = ui->screen;
    int max_height = screen->get_size_y() - 2;
    screen->clear();
    if (title) {
        screen->move_cursor(0, 0);
        screen->output(title);
    }
    if ((width <= 0) || (width > screen->get_size_x())) {
        width = screen->get_size_x();
    }
    if ((height <= 0) || (height > max_height)) {
        height = max_height;
    }
    Window *win = new Window(screen, 0, 2, width, height);
    win->draw_border();
    return win;
}

static void *ui_screen_open_full(void)
{
    Window *win = new Window(ui->screen, 0, 2, 40, ui->screen->get_size_y() - 2);
    win->clear();
    return win;
}

static void ui_screen_close(void *win)
{
    delete (Window *)win;
    ui->screen->clear();
}

static void win_clear(void *win) { ((Window *)win)->clear(); }

static void win_set_color(void *win, int color) { ((Window *)win)->set_color(color); }

static void win_reverse_mode(void *win, int on) { ((Window *)win)->reverse_mode(on); }

static void win_move_cursor(void *win, int x, int y) { ((Window *)win)->move_cursor(x, y); }

static void win_putc(void *win, char c) { ((Window *)win)->output(c); }

static void win_puts(void *win, const char *s) { ((Window *)win)->output(s); }

static int win_get_size_y(void *win) { return ((Window *)win)->get_size_y(); }

/* Tables, in the order of app_api.h */

static const u2p_sys_api_t sys_table = {
    sizeof(u2p_sys_api_t),
    sys_log,
    sys_delay_ms,
    sys_tick_ms,
};

static const u2p_mem_api_t mem_table = {
    sizeof(u2p_mem_api_t),
    app_mem_malloc,
    app_mem_free,
    app_mem_realloc,
};

static const u2p_fs_api_t fs_table = {
    sizeof(u2p_fs_api_t), app_file_open, app_file_read, app_file_write, app_file_seek, app_file_close, app_file_exists,
};

static const u2p_ui_api_t ui_table = {
    sizeof(u2p_ui_api_t),
    ui_popup,
    ui_menu,
    ui_string_input,
    ui_path_input,
    ui_getch,
    ui_fkey,
    ui_color,
    ui_screen_open,
    ui_screen_open_full,
    ui_screen_close,
    win_clear,
    win_set_color,
    win_reverse_mode,
    win_move_cursor,
    win_putc,
    win_puts,
    win_get_size_y,
};

const u2p_api_t app_api = {
    sizeof(u2p_api_t), U2P_ABI_MAJOR, APPL_VERSION_ASCII, &sys_table, &mem_table, &fs_table, &ui_table, &app_c64_table,
};
