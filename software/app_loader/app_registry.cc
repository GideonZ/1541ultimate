/*
 * app_registry.cc
 *
 * App loader: the list of registered apps.
 */

#include <stdio.h>
#include <string.h>

#include "app_format.h"
#include "app_registry.h"
#include "filemanager.h"
#include "json.h"

#define APP_REGISTRY_MAX_SIZE (APP_REGISTRY_MAX_APPS * U2A_MANIFEST_MAX_SIZE)

AppRegistry::AppRegistry() : entries(8, NULL) {}

AppRegistry::~AppRegistry()
{
    for (int i = 0; i < count(); i++) {
        delete entries[i];
    }
}

AppEntry *AppRegistry::find(const char *id)
{
    for (int i = 0; i < count(); i++) {
        if (strcmp(entries[i]->manifest.id, id) == 0) {
            return entries[i];
        }
    }
    return NULL;
}

// Returns the text of the file with a terminating zero, or NULL. The caller deletes it.
static char *read_text(const char *path, uint32_t &size)
{
    FileManager *fm = FileManager::getFileManager();
    File *file = NULL;
    if ((fm->fopen(path, FA_READ, &file) != FR_OK) || !file) {
        return NULL;
    }
    char *text = NULL;
    size = file->get_size();
    if (size <= APP_REGISTRY_MAX_SIZE) {
        uint32_t done = 0;
        text = new char[size + 1];
        if ((file->read(text, size, &done) != FR_OK) || (done != size)) {
            delete[] text;
            text = NULL;
        } else {
            text[size] = 0;
        }
    }
    fm->fclose(file);
    return text;
}

void AppRegistry::load(void)
{
    uint32_t size = 0;
    char *text = read_text(APP_REGISTRY_FILE, size);
    if (!text) {
        return; // no app was registered yet
    }
    JSON *root = NULL;
    JSON *apps = NULL;
    int tokens = convert_text_to_json_objects(text, size, size / 2 + 1, &root); // a token has at least 2 characters
    if ((tokens > 0) && root && (root->type() == eObject)) {
        apps = ((JSON_Object *)root)->get("apps");
    }
    int listed = (apps && (apps->type() == eList)) ? ((JSON_List *)apps)->get_num_elements() : 0;
    for (int i = 0; (i < listed) && (count() < APP_REGISTRY_MAX_APPS); i++) {
        JSON *item = (*(JSON_List *)apps)[i];
        if (!item || (item->type() != eObject)) {
            continue;
        }
        AppEntry *entry = new AppEntry;
        JSON *path = ((JSON_Object *)item)->get("path");
        bool valid = !app_manifest_from_json((JSON_Object *)item, entry->manifest) && path &&
                     (path->type() == eString) && !find(entry->manifest.id);
        if (valid) {
            entry->path = ((JSON_String *)path)->get_string();
            entries.append(entry);
        } else {
            printf("App loader: entry %d of %s is not valid\n", i, APP_REGISTRY_FILE);
            delete entry;
        }
    }
    delete root;
    delete[] text;
}

static JSON_Object *entry_to_json(AppEntry *entry)
{
    AppManifest &m = entry->manifest;
    JSON_List *filetypes = JSON::List();
    for (int i = 0; i < m.num_filetypes; i++) {
        AppFileType &ft = m.filetypes[i];
        filetypes->add(JSON::Obj()->add("ext", ft.ext)->add("label", ft.label)->add("action", ft.action));
    }
    JSON_List *tasks = JSON::List();
    for (int i = 0; i < m.num_tasks; i++) {
        AppTask &task = m.tasks[i];
        tasks->add(JSON::Obj()->add("category", task.category)->add("label", task.label)->add("action", task.action));
    }
    return JSON::Obj()
        ->add("id", m.id)
        ->add("name", m.name)
        ->add("version", m.version)
        ->add("path", entry->path.c_str())
        ->add("filetypes", filetypes)
        ->add("tasks", tasks);
}

bool AppRegistry::save(void)
{
    JSON_List *apps = JSON::List();
    for (int i = 0; i < count(); i++) {
        apps->add(entry_to_json(entries[i]));
    }
    JSON_Object *root = JSON::Obj()->add("apps", apps);
    const char *text = root->render();
    uint32_t size = strlen(text);
    uint32_t done = 0;

    FileManager *fm = FileManager::getFileManager();
    fm->create_dir(APP_REGISTRY_DIR);
    File *file = NULL;
    bool success = false;
    if ((fm->fopen(APP_REGISTRY_FILE, FA_WRITE | FA_CREATE_ALWAYS, &file) == FR_OK) && file) {
        success = (file->write(text, size, &done) == FR_OK) && (done == size);
        fm->fclose(file);
    }
    delete root;
    if (!success) {
        printf("App loader: cannot write %s\n", APP_REGISTRY_FILE);
    }
    return success;
}

bool AppRegistry::add(const AppManifest &manifest, const char *path)
{
    AppEntry *entry = find(manifest.id);
    if (!entry) {
        if (count() >= APP_REGISTRY_MAX_APPS) {
            return false;
        }
        entry = new AppEntry;
        entries.append(entry);
    }
    entry->manifest = manifest;
    entry->path = path;
    return save();
}

void AppRegistry::remove(const char *id)
{
    AppEntry *entry = find(id);
    if (entry) {
        entries.remove(entry);
        delete entry;
        save();
    }
}
