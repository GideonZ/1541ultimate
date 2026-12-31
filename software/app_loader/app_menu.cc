/*
 * app_menu.cc
 *
 * App loader: the entries of registered apps in the task menu and in the context menu of files.
 */

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "app_loader.h"
#include "app_menu.h"
#include "app_registry.h"
#include "browsable_root.h"
#include "filemanager.h"
#include "init_function.h"
#include "menu.h"
#include "pattern.h"
#include "subsys.h"
#include "tasks_collection.h"
#include "userinterface.h"

#define APP_FLASH_DIR "/Flash/apps"
#define SORT_ORDER_APPS 900
#define COMPARE_BLOCK_SIZE 2048

// What a menu entry starts. It names the app instead of pointing to it, because the app can be removed while a menu
// is open. These are never deleted, and there is one for each different entry.
struct AppMenuItem
{
    char id[APP_MANIFEST_ID_LEN + 1];
    char category[APP_MANIFEST_CATEGORY_LEN + 1]; // empty for a context menu
    char label[APP_MANIFEST_LABEL_LEN + 1];
    char action[APP_MANIFEST_ACTION_LEN + 1];
    Action *task; // NULL for a context menu
};

class AppMenu : public ObjectWithMenu
{
    IndexedList<AppMenuItem *> items;
    bool task_menu_exists;

    AppMenuItem *get_item(const char *id, const char *category, const char *label, const char *action);
    static SubsysResultCode_e start(SubsysCommand *cmd);

  public:
    AppRegistry registry;

    AppMenu() : items(8, NULL), task_menu_exists(false) {}
    void update_tasks(void);
    void add_context_items(FileInfo *info, IndexedList<Action *> &list);

    // from ObjectWithMenu, each time the task menu opens
    void update_task_items(bool writablePath);
};

static AppMenu *menu = NULL;

static void add_context_items(BrowsableDirEntry *entry, IndexedList<Action *> &list)
{
    menu->add_context_items(entry->getInfo(), list);
}

static void init_app_menu(void *obj, void *param)
{
    menu = new AppMenu();
    menu->registry.load();
    BrowsableDirEntry::extra_context_items() = add_context_items;
}

InitFunction app_menu_init("App Menu", init_app_menu, NULL, NULL, 32); // after the flash disk

AppMenuItem *AppMenu::get_item(const char *id, const char *category, const char *label, const char *action)
{
    for (int i = 0; i < items.get_elements(); i++) {
        AppMenuItem *item = items[i];
        if (!strcmp(item->id, id) && !strcmp(item->category, category) && !strcmp(item->label, label) &&
            !strcmp(item->action, action)) {
            return item;
        }
    }
    AppMenuItem *item = new AppMenuItem;
    strcpy(item->id, id);
    strcpy(item->category, category);
    strcpy(item->label, label);
    strcpy(item->action, action);
    item->task = NULL;
    items.append(item);
    return item;
}

void AppMenu::add_context_items(FileInfo *info, IndexedList<Action *> &list)
{
    if (!info || (info->attrib & (AM_DIR | AM_VOL))) {
        return;
    }
    for (int i = 0; i < registry.count(); i++) {
        AppManifest &m = registry.get(i)->manifest;
        for (int j = 0; j < m.num_filetypes; j++) {
            AppFileType &ft = m.filetypes[j];
            if (strcasecmp(ft.ext, info->extension) == 0) {
                list.append(new Action(ft.label, start, 0, 0, get_item(m.id, "", ft.label, ft.action)));
            }
        }
    }
}

// A task action stays in its category for good, so the ones without a registered app are hidden.
void AppMenu::update_tasks(void)
{
    if (!task_menu_exists) {
        return;
    }
    for (int i = 0; i < items.get_elements(); i++) {
        if (items[i]->task) {
            items[i]->task->hide();
        }
    }
    for (int i = 0; i < registry.count(); i++) {
        AppManifest &m = registry.get(i)->manifest;
        for (int j = 0; j < m.num_tasks; j++) {
            AppTask &task = m.tasks[j];
            AppMenuItem *item = get_item(m.id, task.category, task.label, task.action);
            if (!item->task) {
                item->task = new Action(task.label, start, 0, 0, item);
                item->task->setPersistent();
                TasksCollection::getCategory(task.category, SORT_ORDER_APPS)->append(item->task);
            }
            item->task->show();
        }
    }
    TasksCollection::sort();
}

void AppMenu::update_task_items(bool writablePath)
{
    // Not earlier, so that the categories of the firmware exist and keep their place in the menu
    if (!task_menu_exists) {
        task_menu_exists = true;
        update_tasks();
    }
}

SubsysResultCode_e AppMenu::start(SubsysCommand *cmd)
{
    const AppMenuItem *item = (const AppMenuItem *)cmd->direct_obj;
    AppEntry *entry = menu->registry.find(item->id);
    mstring path(entry ? entry->path.c_str() : "");
    FileInfo info(128);
    if (!entry || (FileManager::getFileManager()->fstat(path.c_str(), info) != FR_OK)) {
        menu->registry.remove(item->id);
        menu->update_tasks();
        cmd->user_interface->popup("App not found, entry removed.", BUTTON_OK);
        return SSRET_CANNOT_OPEN_FILE;
    }
    if (item->task) {
        return app_loader_run(cmd->user_interface, path.c_str(), item->action, NULL);
    }
    mstring selected = cmd->path;
    if (selected.length() && (selected.c_str()[selected.length() - 1] != '/')) {
        selected += "/";
    }
    selected += cmd->filename;
    return app_loader_run(cmd->user_interface, path.c_str(), item->action, selected.c_str());
}

/* Registration */

static bool is_on_flash(const char *path) { return strncasecmp(path, "/Flash/", 7) == 0; }

static bool is_same_file(const char *path_a, const char *path_b)
{
    FileManager *fm = FileManager::getFileManager();
    File *a = NULL;
    File *b = NULL;
    fm->fopen(path_a, FA_READ, &a);
    fm->fopen(path_b, FA_READ, &b);
    bool same = a && b && (a->get_size() == b->get_size());
    uint8_t *buffer = new uint8_t[2 * COMPARE_BLOCK_SIZE];
    for (uint32_t left = same ? a->get_size() : 0; same && (left > 0);) {
        uint32_t size = (left < COMPARE_BLOCK_SIZE) ? left : COMPARE_BLOCK_SIZE;
        uint32_t done_a = 0;
        uint32_t done_b = 0;
        same = (a->read(buffer, size, &done_a) == FR_OK) && (done_a == size) &&
               (b->read(buffer + COMPARE_BLOCK_SIZE, size, &done_b) == FR_OK) && (done_b == size) &&
               (memcmp(buffer, buffer + COMPARE_BLOCK_SIZE, size) == 0);
        left -= size;
    }
    delete[] buffer;
    if (a) {
        fm->fclose(a);
    }
    if (b) {
        fm->fclose(b);
    }
    return same;
}

static bool copy_file(const char *from, const char *to)
{
    FileManager *fm = FileManager::getFileManager();
    const char *from_name = get_filename(from);
    const char *to_name = get_filename(to);
    mstring from_dir(from, 0, from_name - from - 2); // the last index, before the slash
    mstring to_dir(to, 0, to_name - to - 2);
    fm->create_dir(to_dir.c_str());
    return fm->fcopy(from_dir.c_str(), from_name, to_dir.c_str(), to_name, true) == FR_OK;
}

void app_menu_register(UserInterface *ui, const char *path, const AppManifest &manifest)
{
    mstring registered(path);
    if (!is_on_flash(path)) {
        AppEntry *entry = menu->registry.find(manifest.id);
        FileInfo info(128);
        bool has_copy = entry && is_on_flash(entry->path.c_str()) &&
                        (FileManager::getFileManager()->fstat(entry->path.c_str(), info) == FR_OK);
        mstring copy(APP_FLASH_DIR "/");
        copy += get_filename(path);
        if (has_copy) {
            copy = entry->path;
        }
        if (has_copy && is_same_file(path, copy.c_str())) {
            registered = copy;
        } else {
            char msg[80];
            const char *question = has_copy ? "Update %s\nin the internal flash?" : "Copy %s\nto the internal flash?";
            snprintf(msg, sizeof(msg), question, manifest.name);
            if (ui->popup(msg, BUTTON_YES | BUTTON_NO) != BUTTON_YES) {
                registered = has_copy ? copy : registered;
            } else if (copy_file(path, copy.c_str())) {
                registered = copy;
            } else {
                ui->popup("Could not copy the app.", BUTTON_OK);
            }
        }
    }
    if (!menu->registry.add(manifest, registered.c_str())) {
        ui->popup("Could not register the app.", BUTTON_OK);
    }
    menu->update_tasks();
}
