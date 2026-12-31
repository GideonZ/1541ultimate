/*
 * app_menu.h
 *
 * App loader: the entries of registered apps in the task menu and in the context menu of files.
 */

#ifndef APP_LOADER_APP_MENU_H_
#define APP_LOADER_APP_MENU_H_

#include "app_manifest.h"

class UserInterface;

// Registers the app at 'path', so that its entries appear in the menus. Offers to copy an app from another drive to
// the internal flash, or to update the copy that is there.
void app_menu_register(UserInterface *ui, const char *path, const AppManifest &manifest);

#endif /* APP_LOADER_APP_MENU_H_ */
