#include "userinterface.h"
#include <stdio.h>

#if !defined(RUNS_ON_PC) && !defined(RECOVERYAPP)
#include "c64.h"
#endif

#ifndef NO_FILE_ACCESS
#include "FreeRTOS.h"
#include "task.h"
#include "tree_browser.h"
#include "tree_browser_state.h"
#include "path.h"
#include "keyboard_usb.h"
#include "filemanager.h"
#ifndef UPDATER
#ifndef RECOVERYAPP
#include "c1541.h"
#endif // RECOVERYAPP
#endif // UPDATER
#endif // NO_FILE_ACCESS

#ifndef portENTER_CRITICAL
#define portENTER_CRITICAL()
#define portEXIT_CRITICAL()
#endif

namespace {

IndexedList<UserInterface *> *get_user_interfaces(void)
{
    static IndexedList<UserInterface *> interfaces(4, NULL);
    return &interfaces;
}

volatile int active_user_interface_count = 0;

}

int swap_interface_type(UserInterface *ui)
{
    if (!ui || !ui->cfg) {
        return MENU_NOP;
    }

    ConfigItem *item = ui->cfg->find_item(CFG_USERIF_ITYPE);
    if (!item) {
        return MENU_NOP;
    }

    item->setValue(1 - item->getValue());
    ui->cfg->write();
    return MENU_HIDE;
}

extern "C" void u64_dispatch_usb_hid_status_refresh(void) __attribute__((weak));

/* Help */
static const char *helptext =
        "WASD:       Up/Left/Down/Right\n"
        "Cursor Keys:Up/Left/Down/Right\n"
        "  (Up/Down) Selection up/down\n"
        "  (Left)    Go one level up\n"
        "            leave directory or disk\n"
        "  (Right)   Go one level down\n"
        "            enter directory or disk\n"
        "RETURN:     Selection context menu\n"
        "RUN/STOP:   Leave menu / Back\n"
        "\n"
        "USB Mouse:\n"
        "  Wheel:    Move selection\n"
        "  Left:     Activate\n"
        "  Right:    Leave menu / Back\n"
        "\n"
        "F1:         Page up\n"
        "F3:         Help\n"
        "F5:         Action Menu\n"
        "F7:         Page down\n"
        "\n"
        "F2:         Enter Advanced Settings\n"
    #ifndef RECOVERYAPP
        "F4:         Show System Information\n"
        "F6:         Search Assembly64\n"
    #endif
        "\n"
        "SPACE:      Select file / directory\n"
        "C= A:       Select all\n"
        "C= N:       Deselect all\n"
        "C= C:       Copy current selection\n"
        "C= V:       Paste selection here\n"
        "\n"
        "HOME:       Enter home directory\n"
        "C= HOME:    Set current dir as home\n"
        "INST:       Delete selected files\n"
        "C= P:       Toggle PETSCII names\n"
        "Stored names: filesystem spelling\n"
        "PETSCII names: readable PETSCII text\n"
        "Letters use lower/upper case\n"
        "Name markers in PETSCII view:\n"
        "D: Decoded from stored filename\n"
        "N: Disk directory or x00 header\n"
        "S: Stored filename shown as-is\n"
        "Markers are not part of filenames\n"
        "Rename keeps alternate bytes as {XX}\n"
        "\n"  
		"Quick seek: Use the keyboard to type\n"
		"            the name to search for:\n"
		"            You can use ? as a\n"
		"            wildcard. When WASD\n"
        "            cursors are enabled,\n"
        "            type with SHIFT pressed.\n"
        "\n"  
    #ifndef RECOVERYAPP
    #endif
        "C= L:       Show Debug Log\n"
#if U64 == 2
        "\nOutside menus the machine can be\n"
        "reset by holding the switch up\n"
        "for 1 second.\n"
#endif
		"\nRUN/STOP to close this window.";

/* Configuration */
static const char *colors[] = { "Standard Blue", "Ultimate Black", "C128 Style"  };
                          
static const char *filename_overflow_squeeze[] = { "None", "Beginning", "Middle", "End" };
static const char *itype[]      = { "Freeze", "Overlay on HDMI" };
static const char *cfg_save[]   = { "No", "Ask", "Yes" };
static const char *navstyles[] = { "Quick Search", "WASD Cursors" };
static const char *filename_views[] = { "Stored names", "PETSCII names" };
// The order is LINE_DRAWING_VT100, _UTF8, _ASCII, _CP437 in screen.h.
static const char *line_drawings[] = { "VT100", "UTF-8", "ASCII", "CP437 (Win telnet)" };

struct t_cfg_definition user_if_config[] = {
#if U64
    { CFG_USERIF_ITYPE,      CFG_TYPE_ENUM,   "Interface Type",       "%s", itype,   0,  1, 0 },
#endif
    { CFG_USERIF_NAVIGATION, CFG_TYPE_ENUM,   "Navigation Style",     "%s", navstyles, 0,  1, 0 },
    { CFG_USERIF_COLORSCHEME,CFG_TYPE_ENUM,   "Color Scheme",         "%s", colors,  0,  2, 1 },
//    { CFG_USERIF_WORDWRAP,   CFG_TYPE_ENUM,   "Wordwrap text viewer", "%s", en_dis,  0,  1, 1 },

    { CFG_USERIF_START_HOME, CFG_TYPE_ENUM,   "Enter Home on Startup", "%s", en_dis, 0,  1, 0 },
    { CFG_USERIF_HOME_DIR,   CFG_TYPE_STRING, "Home Directory",        "%s", NULL, 0, 31, (int)"" },

    { CFG_USERIF_CFG_SAVE,   CFG_TYPE_ENUM,   "Auto Save Config",      "%s", cfg_save, 0, 2, 1 },
    { CFG_USERIF_ULTICOPY_NAME, CFG_TYPE_ENUM, "Ulticopy Uses disk name", "%s", en_dis, 0, 1, 1 },
    { CFG_USERIF_FILENAME_OVERFLOW_SQUEEZE, CFG_TYPE_ENUM, "Filename overflow squeeze", "%s", filename_overflow_squeeze, 0, 3, 0 },
    { CFG_USERIF_CBM_NAMES, CFG_TYPE_ENUM, "Filename view", "%s", filename_views, 0, 1, 0 },
    { CFG_USERIF_LINE_DRAWING, CFG_TYPE_ENUM, "Telnet Line Drawing", "%s", line_drawings, 0, 3, 0 },
    { 0xFE, CFG_TYPE_SEP, "", "", NULL, 0, 0, 0 },
    { 0xFE, CFG_TYPE_SEP, "Temp Folder", "", NULL, 0, 0, 0 },
    { CFG_USERIF_TEMP_AUTO_CLEANUP, CFG_TYPE_ENUM, "Temp Auto Cleanup", "%s", en_dis, 0, 1, 1 },
    { CFG_USERIF_TEMP_USE_CACHE_SUBFOLDER, CFG_TYPE_ENUM, "Temp Subfolders", "%s", en_dis, 0, 1, 1 },
    { CFG_TYPE_END,           CFG_TYPE_END,    "", "", NULL, 0, 0, 0 }         
};

UserInterface :: UserInterface(const char *title, bool use_logo) : title(title)
{
    get_user_interfaces()->append(this);
    initialized = false;
    focus = -1;
    host = NULL;
    keyboard = NULL;
    screen = NULL;
    status_box = NULL;
    doBreak = false;
    ownerTask = NULL;
    releaseState = 0;
    available = false;
    remote = false;
    color_sel_bg = 0;
    filename_overflow_squeeze = 0;
    cbm_names = false;
    menu_response_to_action = MENU_NOP;
    logo = use_logo;
    register_store(CFG_USERIF_STORE_ID, "User Interface Settings", user_if_config);
    cfg->set_sort_order(SORT_ORDER_CFG_USERIF);
    effectuate_registered_settings();
}

UserInterface :: ~UserInterface()
{
	printf("Destructing user interface..\n");
    set_available(false);
    // Not a C64 client, and not inside run_once(), when it is deleted: only menus on
    // a stream (Telnet, socket_gui.cc) are, and they use run_remote(), which never
    // takes ownerTask. Nothing to clear.
    get_user_interfaces()->remove(this);
    do {
        if (ui_objects[focus]) {
            ui_objects[focus]->deinit();
            delete ui_objects[focus];
        }
        focus--;
    } while(focus>=0);
    printf(" bye UI!\n");
}

void UserInterface :: set_available(bool enable)
{
    if (available == enable) {
        return;
    }
    available = enable;
    if (remote) {
        return;
    }
    portENTER_CRITICAL();
    if (enable) {
        active_user_interface_count++;
    } else if (active_user_interface_count > 0) {
        active_user_interface_count--;
    }
    portEXIT_CRITICAL();
}

typedef struct {
    int border;
    int background;
    int foreground;
    int selected;
    int selected_bg;
    int selected_rev;
    int status;
    int inactive;
    int config;
} t_scheme_colors;

const t_scheme_colors schemes[] = {
    { 14, 6, 14, 1, 6,  0, 12, 12, 7 },
    { 0,  0, 12, 1, 6,  0,  6,  6, 7 },
    { 13,11, 15,13, 0,  0, 15, 12, 7 },
    { 0,  0, 15,13, 0,  0, 15, 12, 7 }, // telnet
};

void UserInterface :: effectuate_settings(void)
{
    const t_scheme_colors *scheme = logo ? &schemes[cfg->get_value(CFG_USERIF_COLORSCHEME)] : &schemes[3]; // for telnet always use something useful
    color_border = scheme->border;
    color_fg     = scheme->foreground;
    color_bg     = scheme->background;
    color_sel    = scheme->selected;
    color_status = scheme->status;
    color_inactive = scheme->inactive;
    color_configitem = scheme->config;

    reverse_sel  = scheme->selected_rev;

#if U64
    color_sel_bg = scheme->selected_bg;
#endif
    config_save  = cfg->get_value(CFG_USERIF_CFG_SAVE);
    filename_overflow_squeeze = cfg->get_value(CFG_USERIF_FILENAME_OVERFLOW_SQUEEZE);
    cbm_names   = cfg->get_value(CFG_USERIF_CBM_NAMES) == 1;
    navmode      = cfg->get_value(CFG_USERIF_NAVIGATION);
    if (screen) {
        // This can be another task than the one drawing: run_remote() applies it.
        screen->set_line_drawing(cfg->get_value(CFG_USERIF_LINE_DRAWING));
    }

#ifndef NO_FILE_ACCESS
    FileManager *fm = FileManager::getFileManager();
    if (fm) {
        fm->set_temp_auto_cleanup_enabled(cfg->get_value(CFG_USERIF_TEMP_AUTO_CLEANUP) != 0);
        fm->set_temp_use_cache_subfolder_enabled(cfg->get_value(CFG_USERIF_TEMP_USE_CACHE_SUBFOLDER) != 0);
    }
#endif

    if(host && host->is_accessible())
        host->set_colors(color_bg, color_border);

    // push_event(e_refresh_browser); TODO
}
    
void UserInterface :: init(GenericHost *h)
{
    host = h;
    keyboard = h->getKeyboard();
	screen = h->getScreen();
    // Only a Telnet screen draws lines with a character set; the C64's ignores it.
    screen->set_line_drawing(cfg->get_value(CFG_USERIF_LINE_DRAWING));
    screen->apply_line_drawing();
    initialized = true;
    if (host->is_permanent()) {
    	appear();
    }
}

int UserInterface :: getPreferredType(void)
{
    return cfg->get_value(CFG_USERIF_ITYPE);
}

void UserInterface :: set_screen(Screen *s)
{
    screen = s;
}

void UserInterface :: run_remote(void)
{
    remote = true;
    host->take_ownership(this);
    appear();
    set_available(true);
    while(host->exists()) {
        screen->apply_line_drawing(); // a changed setting, before anything is redrawn
        if (pollFocussed() == MENU_EXIT) {
            set_available(false);
            break;
        }
        vTaskDelay(3);
    }
    set_available(false);
    host->release_ownership();
}

void UserInterface :: run(void)
{
    while(1) {
        if (host->exists()) {
            host->checkButton();
            if (host->buttonPush()) {
                run_once();
                continue;
            }
            switch(system_usb_keyboard.getch()) {
            case KEY_SCRLOCK:
            case KEY_F10:
                run_once();
                continue;
            case 0x04: // CTRL-D
                swapDisk();
                break;
            }
        }
        vTaskDelay(3);
    }
}

void UserInterface :: run_once(void)
{
#ifndef NO_FILE_ACCESS

    if (!host->exists())
        return;

    if(buttonDownFor(1000)) {
        swapDisk();
        return;
    }

    // Set before take_ownership(): from then on another task may see the client.
    releaseState = 0;
    ownerTask = (void *)xTaskGetCurrentTaskHandle();
    host->take_ownership(this);
    // Whatever is on the keyboard or joystick port as the menu opens was not
    // meant for the menu; a single stale sample there moved the cursor (#935).
    if (keyboard) {
        keyboard->ignore_held_input();
    }
    if (!host->is_permanent()) {
        appear();
    }

    set_available(true);
    while(!doBreak) {
        service_release_request();
        if (doBreak) {
            break;
        }
        host->checkButton();
        if (!host->exists()) {
            break;
        } else if (host->buttonPush()) {
            if (!host->is_permanent()) {
                set_available(false);
                release_host();
            }
            host->release_ownership();
            break;
        } else {
            int ret = pollFocussed();
            if (ret != 0)
                printf("Poll Focussed returned %d. DoBreak = %d.\n", ret, doBreak);
            service_release_request();
            if (doBreak) {
                break; // served in this pass: do not tear down a second time below
            }
            switch(ret) {
            case MENU_NOP:
                break;
            case MENU_HIDE:
            case MENU_EXIT:
                set_available(false);
                doBreak = true;
                if (!host->is_permanent()) {
                    release_host();
                }
                host->release_ownership();
                break;
            default:
                break;
            }
        }
        vTaskDelay(3);
    }
    set_available(false);
    doBreak = false;
    // Nobody will service a request from here on; let a waiting caller go.
    ownerTask = NULL;
    releaseState = 0;
#endif
}


#ifndef RECOVERYAPP
bool UserInterface :: buttonDownFor(uint32_t ms)
{
    bool down = false;
#ifndef UPDATER
    uint8_t delay = 10;
    TickType_t ticks = delay / portTICK_PERIOD_MS;
    uint32_t elapsed = 0;
    
    while((ioRead8(ITU_BUTTON_REG) & ITU_BUTTONS) & ITU_BUTTON1) {
        vTaskDelay(ticks);
        elapsed+=delay;
    
        if(elapsed > ms) {
            down = true;
            break;
        }
    }
#endif
    return down;
}
#else
bool UserInterface :: buttonDownFor(uint32_t ms)
{
	return false;
}
#endif

void UserInterface :: swapDisk(void)
{
#ifndef RECOVERYAPP
#ifndef UPDATER                  
	C1541* drive = C1541::get_last_mounted_drive();

    if(drive != NULL) {
      SubsysCommand* swap =
        new SubsysCommand(this, drive->getID(), MENU_1541_SWAP, 0,
                          (const char*)NULL, (const char*)NULL);

      swap->execute();
    }
#endif
#endif                                                                
}

void UserInterface :: send_keystroke(int key)
{
    UIObject *obj = ui_objects[focus];
    if (obj) {
        obj->send_keystroke(key);
    }
}

int UserInterface :: pollInactive(void)
{
    return ui_objects[focus]->poll_inactive();
}

void UserInterface :: peel_off(void)
{
    // Peel off will always keep the first object
    if (!focus) {
        return;
    }
    // The underlying object gets focus. If the top object has the cleanup
    // flag set, we destoy it here and it can not be referenced in the
    // calling object.
    ui_objects[focus]->deinit();
    // Note that the object itself still exists, and needs to be cleaned up by the one who created
    // it, unless the auto cleanup flag is set
    if (ui_objects[focus]->needCleanup()) {
        delete ui_objects[focus];
    }
    ui_objects[focus] = NULL;
    focus--;
}

int UserInterface :: pollFocussed(void)
{
	int ret = 0;
    do {
        if (u64_dispatch_usb_hid_status_refresh) {
            u64_dispatch_usb_hid_status_refresh();
        }
        ret = ui_objects[focus]->poll(ret); // param pass chain

        // Stay in the current window configuration
        if(ret == 0)
            break;

        printf("Object level %d returned %d.\n", focus, (int)ret);

        // Pass non-root positive results to underlying object
        if ((ret > 0) && (focus)) {
            peel_off();
            continue; // pass result
        }

        switch (ret) {
        case MENU_CLOSE:
            // close single layer window and pass to caller (might be cancel code)
            peel_off();
            continue; //  pass to upper layer

        case MENU_HIDE:
        case MENU_EXIT:
            printf("MENU HIDE / EXIT.\n");
            // deinitialize everything, and roll back. Caller solves this, as what happens depends on type of UI.
            return ret;
            
        default:
            printf("ERROR: Return code %d not expected here.\n", ret); // could happen for root
            ret = 0;
            break;
        }

    } while(1);
    return ret;
}

// Detect a menu-button push (hardware or REST) while a nested blocking screen
// (machine monitor / help) owns the loop. The push is re-armed so that the
// outer run_once() loop also tears the menu down, closing both layers at once
// instead of leaving the nested screen open over a dismissed menu.
void UserInterface :: discardPendingMenuButton(void)
{
    // A press is latched until read. One made before the modal opened is not
    // meant for it, and would close it the instant it appeared.
    host->checkButton();
    host->buttonPush();
}

bool UserInterface :: pollMenuButtonPush(void)
{
    host->checkButton();
    if (host->buttonPush()) {
        host->setButtonPushed();
        return true;
    }
    return false;
}

void UserInterface :: appear(void)
{
	host->set_colors(color_bg, color_border);
	set_screen_title();
	for(int i=0;i<=focus;i++) {  // build up
		//printf("Going to (re)init objects %d.\n", i);
		ui_objects[i]->init();
		ui_objects[i]->redraw();
	}
}

// Runs in the task that owns the menu, between its draws.
void UserInterface :: service_release_request(void)
{
    bool serve = false;
    portENTER_CRITICAL();
    if (releaseState == 1) {
        releaseState = 2;
        serve = true;
    }
    portEXIT_CRITICAL();
    if (!serve) {
        return;
    }
    for(int i=focus;i>=0;i--) {  // tear down
        ui_objects[i]->deinit();
    }
    doBreak = true;
    releaseState = 0;
}

bool UserInterface :: release_host(void)
{
    // A task other than the menu's own (REST, UCI) must not delete the windows
    // the menu task is drawing on. Ask it to do that, and wait a bounded time.
    // False if it did not: the menu is then still up, and the caller must not
    // go on as if the host were free. The menu task serves the request between
    // polls of its menu. Of the nested loops only the read-only text viewer
    // (help, logs) closes on it. Known limit: a REST reset is refused while a
    // question or input dialog (popup, choice, string box, form, hex editor,
    // monitor) is open on the menu, because ending those loops would hand their
    // callers a result they read as an answer. Work in the menu task that does
    // not poll (a command's file I/O) also delays the service. The caller then
    // fails after the wait and nothing is changed.
    if (ownerTask && ownerTask != (void *)xTaskGetCurrentTaskHandle()) {
        bool queued = false;
        portENTER_CRITICAL();
        if (ownerTask && releaseState == 0) {
            releaseState = 1;
            queued = true;
        }
        portEXIT_CRITICAL();
        if (!queued) {
            // Another request is pending, or the menu closed meanwhile.
            return ownerTask == NULL;
        }
        const TickType_t start = xTaskGetTickCount();
        const TickType_t limit = 2000 / portTICK_PERIOD_MS;
        while (releaseState != 0 && ownerTask) {
            if (releaseState == 1 && (xTaskGetTickCount() - start) >= limit) {
                bool withdrawn = false;
                portENTER_CRITICAL();
                if (releaseState == 1) { // not taken up in the meantime
                    releaseState = 0;
                    withdrawn = true;
                }
                portEXIT_CRITICAL();
                if (withdrawn) {
                    printf("UI: menu task did not release the host in time\n");
                    return false;
                }
            }
            vTaskDelay(1);
        }
        return true; // served, or the menu was closed in the meantime
    }
    for(int i=focus;i>=0;i--) {  // tear down
        ui_objects[i]->deinit();
    }
    doBreak = true;
    // The windows are gone, so a caller waiting for that is done. This also lets it
    // go when this task goes on to wait for a lock that caller holds.
    releaseState = 0;
    return true;
}

bool UserInterface :: is_available(void)
{
    return available;
}

bool UserInterface :: anyMenuActive(void)
{
    bool active;
    portENTER_CRITICAL();
    active = active_user_interface_count > 0;
    portEXIT_CRITICAL();
    return active;
}

static bool active_screen_read_safe(UserInterface *ui)
{
    if (!ui || !ui->screen) {
        return false;
    }
#if !defined(RUNS_ON_PC) && !defined(RECOVERYAPP)
    C64 *machine = C64::getMachine();
    if (machine && ui->host == (GenericHost *)machine && !machine->is_accessible()) {
        return false;
    }
#endif
    return true;
}

bool UserInterface :: is_live(UserInterface *ui)
{
    bool found = false;
    IndexedList<UserInterface *> *interfaces = get_user_interfaces();
    portENTER_CRITICAL();
    for (int i = 0; i < interfaces->get_elements(); i++) {
        if ((*interfaces)[i] == ui) {
            found = true;
            break;
        }
    }
    portEXIT_CRITICAL();
    return found;
}

bool UserInterface :: copy_active_screen_matrix(uint8_t *dest, int dest_len)
{
    bool copied = false;
    if (!dest || (dest_len < ACTIVE_SCREEN_MATRIX_BYTES)) {
        return false;
    }

    IndexedList<UserInterface *> *interfaces = get_user_interfaces();
    // Keep the UI pointer stable while walking the shared list and making the
    // bounded matrix copy; IndexedList mutations use the same critical section.
    portENTER_CRITICAL();
    for (int i = 0; i < interfaces->get_elements(); i++) {
        UserInterface *ui = (*interfaces)[i];
        if (!ui || !ui->is_available() || !active_screen_read_safe(ui)) {
            continue;
        }

        int screen_width = 0;
        int screen_height = 0;
        if (!ui->screen->copy_matrix(dest, dest + ACTIVE_SCREEN_MATRIX_CELLS,
                ACTIVE_SCREEN_MATRIX_CELLS, &screen_width, &screen_height)) {
            continue;
        }
        if ((screen_width != ACTIVE_SCREEN_MATRIX_WIDTH) ||
                (screen_height != ACTIVE_SCREEN_MATRIX_HEIGHT)) {
            continue;
        }
        copied = true;
        break;
    }
    portEXIT_CRITICAL();
    return copied;
}

extern "C" bool userinterface_any_menu_active(void)
{
    return UserInterface::anyMenuActive();
}

int UserInterface :: activate_uiobject(UIObject *obj)
{
    if(focus < (MAX_UI_OBJECTS-1)) {
        focus++;
        ui_objects[focus] = obj;
        return 0;
    }

    return -1;
}

int UserInterface :: uiobject_modal(UIObject *obj)
{
    int ret = 0;
    discardPendingMenuButton();
    while(!ret && host->exists()) {
        ret = obj->poll(0);
        if (!ret && pollMenuButtonPush()) {
            break;
        }
    }
    if (obj->needCleanup()) {
        obj->deinit();
        delete obj;
    }
    if (!host->exists()) {
        ret = MENU_CLOSE;
    }
    return ret;
}

bool UserInterface :: has_focus(UIObject *obj)
{
    return (ui_objects[focus] == obj);
}

void UserInterface :: set_screen_title()
{
    int width = screen->get_size_x();
    int height = screen->get_size_y();

    int len = title.length();
    int hpos = (width - len) / 2;

    screen->clear();
    screen->move_cursor(hpos, 0);
    screen->output("\eA");
    screen->output(title.c_str());
    screen->output("\eO");
    screen->move_cursor(0, 1);
	screen->repeat('\002', width);
    screen->move_cursor(0, height-1);
	screen->scroll_mode(false);
	screen->repeat('\002', width);
}

/* Blocking variants of our simple objects follow: */
int  UserInterface :: popup(const char *msg, uint8_t flags)
{
    const char *c_button_names[] = { " Ok ", " Yes ", " No ", " All ", " Cancel " };
    const char c_button_keys[] = { 'o', 'y', 'n', 'a', 'c' };

    UIPopup *pop = new UIPopup(this, msg, flags, 5, c_button_names, c_button_keys);
    pop->init();
    int ret = 0;
    discardPendingMenuButton();
    while(!ret && host->exists()) {
        ret = pop->poll(0);
        if (!ret && pollMenuButtonPush()) {
            break;
        }
    }
    pop->deinit();
    if ((ret > 0) && keyboard) {
        keyboard->wait_free();
    }
    delete pop;
    return ret;
}
    
int  UserInterface :: popup(const char *msg, int count, const char **names, const char *keys)
{
    UIPopup *pop = new UIPopup(this, msg, (1 << (count + 1))-1, count, names, keys);
    pop->init();
    int ret = 0;
    discardPendingMenuButton();
    while(!ret && host->exists()) {
        ret = pop->poll(0);
        if (!ret && pollMenuButtonPush()) {
            break;
        }
    }
    pop->deinit();
    if ((ret > 0) && keyboard) {
        keyboard->wait_free();
    }
    delete pop;
    return ret;
}

int UserInterface :: string_box(const char *msg, char *buffer, int maxlen)
{
    return string_box(msg, buffer, maxlen, false);
}

int UserInterface :: string_box(const char *msg, char *buffer, int maxlen, bool template_mode)
{
    return string_box(msg, buffer, maxlen, template_mode, false);
}

int UserInterface :: string_box(const char *msg, char *buffer, int maxlen, bool template_mode, bool uppercase)
{
    return string_box(msg, buffer, maxlen, template_mode, uppercase, 0);
}

int UserInterface :: string_box(const char *msg, char *buffer, int maxlen, bool template_mode, bool uppercase,
                                const UIStringEditPolicy *policy)
{
    UIStringBox *box = new UIStringBox(this, msg, buffer, maxlen, template_mode);
    box->set_uppercase(uppercase);
    box->set_policy(policy);
    box->init();
    screen->cursor_visible(1);
    int ret = 0;
    discardPendingMenuButton();
    while(!ret && host->exists()) {
        ret = box->poll(0);
        if (!ret && pollMenuButtonPush()) {
            break;
        }
    }
    screen->cursor_visible(0);
    box->deinit();
    delete box;
    return ret;
}

int UserInterface :: string_edit(char *buffer, int maxlen, Window *w, int x, int y, int max_chars)
{
    UIStringEdit *edit = new UIStringEdit(buffer, maxlen);
    if (max_chars <= 0) {
        max_chars = w->get_size_x()-x;
    }
    edit->init(w, keyboard, x, y, max_chars); 
    screen->cursor_visible(1);
    int ret = 0;
    discardPendingMenuButton();
    while(!ret && host->exists()) {
        ret = edit->poll(0);
        if (!ret && pollMenuButtonPush()) {
            break;
        }
    }
    screen->cursor_visible(0);
    delete edit;
    return ret;
}

int UserInterface :: choice(const char *msg, const char **choices, int count)
{
    UIChoiceBox *box = new UIChoiceBox(this, msg, choices, count);
    box->init();
    screen->cursor_visible(0);
    int ret = 0;
    discardPendingMenuButton();
    while(!ret && host->exists()) {
        ret = box->poll(0);
        if (!ret && pollMenuButtonPush()) {
            break;
        }
    }
    delete box;
    // Return values are 1 based, unless it's an error
    if (!ret && !host->exists()) {
        return MENU_CLOSE;
    }
    return (ret > 0) ? (ret - 1) : ret;
}

void UserInterface :: show_progress(const char *msg, int steps)
{
    status_box = new UIStatusBox(this, msg, steps);
    status_box->init();
}

void UserInterface :: update_progress(const char *msg, int steps)
{
    if (status_box)
        status_box->update(msg, steps);
}

void UserInterface :: hide_progress(void)
{
    if (!status_box)
        return;
    status_box->deinit();
    delete status_box;
    status_box = NULL;
}

void UserInterface :: run_editor(Editor *editor, bool abortable)
{
    editor->init(screen, keyboard);
    int ret = 0;
    discardPendingMenuButton();
    while(!ret && host->exists()) {
        ret = editor->poll(0);
        if (!ret) {
            // A read-only viewer decides nothing and takes no input that anyone
            // acts on, so it can simply close when another task asks for the
            // teardown. Dialogs that ask or take input are not ended this way.
            const int state = releaseState;
            if (abortable && state == 1) {
                break;
            }
            if (pollMenuButtonPush()) {
                break;
            }
        }
    }
    editor->deinit();
    delete editor;
}

void UserInterface :: run_editor(const char *text_buf, int max_len)
{
    run_editor(new Editor(this, text_buf, max_len), true); // read-only text
}

void UserInterface :: run_hex_editor(const char *text_buf, int max_len)
{
    run_editor(new HexEditor(this, text_buf, max_len));
}

QueueHandle_t userMessageQueue = 0;

void UserInterface :: postMessage(const char *msg)
{
    if (!userMessageQueue) {
        userMessageQueue = xQueueCreate(4, sizeof(void *));
    }
    if (!userMessageQueue) {
        return;
    }
    // Message handler becomes owner of object
    mstring *message = new mstring(msg);

    if (xQueueSend(userMessageQueue, &message, 0) != pdTRUE) {
        delete message; // the queue is full: nobody else owns it
    }
}

mstring *UserInterface :: getMessage(void)
{
    mstring *msg = NULL;

    if (!userMessageQueue) {
        userMessageQueue = xQueueCreate(4, sizeof(void *));
    }
    if (userMessageQueue) {
        xQueueReceive(userMessageQueue, &msg, 0);
    }
    return msg;
}

int UserInterface :: keymapper(int c, keymap_options_t map)
{
    if ((navmode == 1) && (map != e_keymap_monitor)) { // WASD cursors enabled
        if (c >= 'A' && c <= 'Z') {
            c |= 0x20; // make uppercase lowercase
        } else {
            switch(c) {
            case 'w': c = KEY_UP; break;
            case 'a': c = KEY_LEFT; break;
            case 's': c = KEY_DOWN; break;
            case 'd': c = KEY_RIGHT; break;
            }
        }
    }
    switch(c) {
    case KEY_F1: c = KEY_PAGEUP; break;
    case KEY_F3: c = KEY_HELP; break;
    case KEY_F5: c = KEY_TASKS; break;
    case KEY_F7: c = KEY_PAGEDOWN; break;
    case KEY_F2: c = KEY_CONFIG; break;
    case KEY_F4: c = KEY_SYSINFO; break;
    case KEY_F6: c = KEY_SEARCH; break;
    }
    return c;
}

const char *UserInterface :: function_key_for(int action) const
{
    static const int keys[] = { KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8 };
    static const char *const names[] = { "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8" };

    for (unsigned int i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (const_cast<UserInterface *>(this)->keymapper(keys[i], e_keymap_default) == action) {
            return names[i];
        }
    }
    return "";
}

void UserInterface :: help()
{
    run_editor(helptext, strlen(helptext));
}
