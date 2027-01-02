/*
 * app_loader.h
 *
 * App loader: loads an app from a .u2a file and runs it. See doc/app_loader.md.
 */

#ifndef APP_LOADER_APP_LOADER_H_
#define APP_LOADER_APP_LOADER_H_

#include "subsys.h"

class UserInterface;

// Loads the app at 'path', runs it and returns when it has returned. A failure is shown to the user. 'action' and
// 'selected_file' are passed to the app and may be NULL.
SubsysResultCode_e app_loader_run(UserInterface *ui, const char *path, const char *action, const char *selected_file);

#endif /* APP_LOADER_APP_LOADER_H_ */
