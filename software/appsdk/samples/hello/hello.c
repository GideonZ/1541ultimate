/*
 * hello.c
 *
 * The smallest useful app: a window, a dialog, and back to the menu.
 */

#include "u2p_app.h"

int app_main(const u2p_api_t *api, const u2p_app_context_t *ctx)
{
    const u2p_ui_api_t *ui = api->ui;

    void *win = ui->screen_open("Hello", 0, 0);
    ui->win_set_color(win, ui->color(U2P_COLOR_TEXT));
    ui->win_move_cursor(win, 1, 1);
    ui->win_puts(win, "Running on firmware ");
    ui->win_puts(win, api->firmware_version);

    ui->popup("Hello World", BUTTON_OK);

    ui->screen_close(win);
    api->sys->log("hello: started from %s\n", ctx->app_path);
    return 0;
}
