/*
 * app_registry.h
 *
 * App loader: the list of registered apps. It is kept in a JSON file, so that it survives a reboot.
 */

#ifndef APP_LOADER_APP_REGISTRY_H_
#define APP_LOADER_APP_REGISTRY_H_

#include "app_manifest.h"
#include "indexed_list.h"
#include "mystring.h"

#define APP_REGISTRY_DIR "/Flash/config"
#define APP_REGISTRY_FILE APP_REGISTRY_DIR "/apps.json"
#define APP_REGISTRY_MAX_APPS 32

struct AppEntry
{
    AppManifest manifest;
    mstring path; // of the .u2a file
};

class AppRegistry
{
    IndexedList<AppEntry *> entries;
    bool save(void);

  public:
    AppRegistry();
    ~AppRegistry();

    void load(void);
    int count(void) { return entries.get_elements(); }
    AppEntry *get(int i) { return entries[i]; }
    AppEntry *find(const char *id);

    // Adds an app, or replaces the one with the same id, and saves the list. False when the list is full or cannot
    // be written.
    bool add(const AppManifest &manifest, const char *path);

    // Removes an app and saves the list.
    void remove(const char *id);
};

#endif /* APP_LOADER_APP_REGISTRY_H_ */
