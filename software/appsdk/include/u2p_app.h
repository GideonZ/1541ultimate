/*
 * u2p_app.h
 *
 * The header for an app: the firmware functions, and the values of the firmware that go with them.
 */

#ifndef U2P_APP_H_
#define U2P_APP_H_

#include "app_api.h"

/* Buttons of ui->popup, as in userinterface/ui_elements.h */
#define BUTTON_OK 0x01
#define BUTTON_YES 0x02
#define BUTTON_NO 0x04
#define BUTTON_ALL 0x08
#define BUTTON_CANCEL 0x10

/* Keys from ui->getch, as in io/c64/keyboard.h. A function key arrives as the code that ui->fkey gives. */
#define KEY_BACK 0x08
#define KEY_RETURN 0x0D
#define KEY_BREAK 0x11
#define KEY_DOWN 0x12
#define KEY_ESCAPE 0x1B
#define KEY_RIGHT 0x1D
#define KEY_SPACE 0x20
#define KEY_UP 0x91
#define KEY_LEFT 0x9D

#endif /* U2P_APP_H_ */
