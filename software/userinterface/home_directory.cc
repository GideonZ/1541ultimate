#include "home_directory.h"

static char home_directory[1024];

HomeDirectory::HomeDirectory(UserInterface *ui, TreeBrowser *browser)
{
#ifndef NO_FILE_ACCESS
    this->ui = ui;
    this->browser = browser;

    fm = FileManager :: getFileManager();
    path = fm->get_new_path("HomeDirectory");
    path->cd(ui->cfg->get_string(CFG_USERIF_HOME_DIR));

    observerQueue = new ObserverQueue("HomeDir");
    fm->registerObserver(observerQueue);

    xTaskCreate( HomeDirectory :: poll_home_directory, "Home Directory", configMINIMAL_STACK_SIZE, this, PRIO_BACKGROUND, NULL);
#endif
}

HomeDirectory::~HomeDirectory() 
{
    printf("-> HomeDirectory destruct.\n");
    if (observerQueue) {
        fm->deregisterObserver(observerQueue);
        delete observerQueue;
    }
    if(path) {
        fm->release_path(path);
    }
    vTaskDelete(NULL);
}

// Reads the setting each time, as it can change, and also applies when the home directory is not
// entered on startup and no HomeDirectory object is made.
const char* HomeDirectory::getHomeDirectory(void) {
    Path home;
    ConfigStore *cfg = ConfigManager :: getConfigManager()->find_store((uint32_t)CFG_USERIF_STORE_ID);
    if (cfg) {
        home.cd(cfg->get_string(CFG_USERIF_HOME_DIR));
    }
    strncpy(home_directory, home.get_path(), sizeof(home_directory) - 1);
    return home_directory;
}

void HomeDirectory::poll_home_directory(void *a)
{
    HomeDirectory *l = (HomeDirectory*)a;
    l->poll();
}

void HomeDirectory::poll(void)
{
    FileManagerEvent *event;
    bool available = false;
    bool done = false;
    int delay = 250 / portTICK_PERIOD_MS;
    int timeout = 10000 / portTICK_PERIOD_MS;

    /* Wait for the filesystem on which the home directory resides to
       appear. If it doesn't appear within 10 seconds, abort. This way
       the hone directory is only entered when the media is already present
       at power on, and not if media is inserted some time later.
    */
    if (FileManager::getFileManager()->is_path_valid(path)) {
        available = true;
    }

    while (!available && (timeout > 0)) {
        if ((event = (FileManagerEvent *)observerQueue->waitForEvent(0))) {
            // printf("HOME DIRECTORY: event->eventType = %d. PathName = %s\n", event->eventType, event->pathName.c_str());
            if (((event->eventType == eNodeUpdated) || (event->eventType == eNodeAdded)) && event->pathName == "/") {
                if (strcasecmp(path->getElement(0), event->newName.c_str()) == 0) {
                    // printf("HOME DIRECTORY: filesystem %s mounted\n", event->newName.c_str());
                    available = true;
                    break;
                }
            }
            delete event;
        }
        vTaskDelay(delay);
        timeout -= delay;
    }

    if(available) {
        vTaskDelay(25);
        printf("HOME DIRECTORY: Enter %s\n", path->get_path());
        browser->cd(path->get_path());
    }

    delete(this);
}

