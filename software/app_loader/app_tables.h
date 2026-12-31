/*
 * app_tables.h
 *
 * App loader: the function tables handed to an app.
 */

#ifndef APP_LOADER_APP_TABLES_H_
#define APP_LOADER_APP_TABLES_H_

#include "app_api.h"

class UserInterface;

extern const u2p_api_t app_api;

// The user interface that the 'ui' functions act on. Set while an app runs.
void app_tables_set_ui(UserInterface *ui);

#endif /* APP_LOADER_APP_TABLES_H_ */
