/*
 * Stand-ins for what iec_printer.cc uses of the rest of the firmware, so that the printer's own
 * source runs on the host: the menu, the configuration, the IEC interface, the files and the
 * page emulation record what they are asked to do, and the test reads it back.
 */
#ifndef HOST_PRINTER_STUBS_H
#define HOST_PRINTER_STUBS_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <atomic>
#include <pthread.h>
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

/* The spool's big ring goes through these, so a test can tell what is still allocated (and, under ASan, who owns it). */
extern std::atomic<int> host_ring_live;
static inline void *host_ring_malloc(size_t n) { host_ring_live++; return malloc(n); }
static inline void host_ring_free(void *p) { host_ring_live--; free(p); }
#define PRINTER_SPOOL_MALLOC host_ring_malloc
#define PRINTER_SPOOL_FREE   host_ring_free

#define FS_ROOT "/"
#define SORT_ORDER_PRINTER 1
#define SORT_ORDER_CFG_PRINTER 2
#define SUBSYSID_PRINTER 7
#define CFG_TYPE_ENUM 0
#define CFG_TYPE_VALUE 1
#define CFG_TYPE_STRING 2
#define CFG_TYPE_END 3
#define SLAVE_CMD_ATN 0x100
#define SLAVE_CMD_EOI 0x101

enum SubsysResultCode_e { SSRET_OK = 0 };
typedef int FRESULT;
#define FA_WRITE 1
#define FA_OPEN_ALWAYS 2
#define FA_CREATE_NEW 4
#define FR_OK 0
#define FR_EXIST 8

struct JSON_Object;
struct StreamTextLog { };
struct Path { std::string dir; void cd(const char *d) { dir = d; } };
#define AM_DIR 0x10
struct FileInfo {
    char *lfname; uint8_t attrib;
    FileInfo(const char *n, uint8_t a) : lfname(strdup(n)), attrib(a) { }
    ~FileInfo() { free(lfname); }
};
template <class T> struct IndexedList {
    std::vector<T> v;
    IndexedList(int, T) { }
    int get_elements() { return (int)v.size(); }
    T operator[](int i) { return v[i]; }
};

struct t_cfg_definition {
    uint8_t id;
    int type;
    const char *item_text;
    const char *item_format;
    const char **item_strings;
    int min, max, def;
};
static const char *en_dis[] = { "Disabled", "Enabled" };

/* what the test sees */
struct Record {
    std::atomic<int> configure, readdress, form_feed, mps_reset, file_opens, file_closes, progress_shown, progress_hidden, popups;
    std::atomic<int> progress_steps, ui_violations;   /* steps drawn; screen use in a state or a task where it is not allowed */
    std::atomic<int> file_is_open, files_created;
    char popup_text[128];
    std::atomic<int> interpreted_bytes, written_bytes;
    char last_name[64];                     /* of the last file that was opened */
    Record() { reset(); }
    void reset()
    {
        configure = readdress = form_feed = mps_reset = file_opens = file_closes = 0;
        popups = 0; popup_text[0] = 0; progress_steps = ui_violations = 0;
        files_created = 0;
        progress_shown = progress_hidden = file_is_open = interpreted_bytes = written_bytes = 0;
        last_name[0] = 0;
    }
};
extern Record rec;
extern pthread_t gui_thread;            /* the task that runs the menu command */
extern void (*ui_popup_hook)(void);     /* what the printer task does while the popup is open */
extern void (*render_hook)(void);       /* what the printer task does while it renders a page (a form feed) */

struct ConfigStore;
struct ConfigItem { ConfigStore *store; };
typedef int (*t_change_hook)(ConfigItem *);
struct ConfigStore {
    std::map<int, bool> disabled;
    t_change_hook hook;
    int need_effectuate;
    ConfigStore() : hook(NULL), need_effectuate(0) { }
    void disable(uint8_t id) { disabled[id] = true; }
    void enable(uint8_t id) { disabled[id] = false; }
    void set_change_hook(uint8_t, t_change_hook h) { hook = h; }
    void set_need_effectuate() { need_effectuate++; }
    std::map<int, int> values;
    std::map<int, std::string> strings;
    int get_value(uint8_t id) { return values[id]; }
    const char *get_string(uint8_t id) { return strings[id].c_str(); }
    void set_value(uint8_t id, int v) { values[id] = v; }
    void set_sort_order(int) { }
};
extern ConfigStore *host_cfg;

class ConfigurableObject {
public:
    ConfigStore *cfg;
    ConfigurableObject() : cfg(host_cfg) { }
    virtual ~ConfigurableObject() { }
    virtual void effectuate_settings(void) { }
    void register_store(uint32_t, const char *, t_cfg_definition *) { }
    void effectuate_registered_settings(void) { effectuate_settings(); }
};

class SubSystem {
public:
    SubSystem(int) { }
    virtual ~SubSystem() { }
};

class ObjectWithMenu {
public:
    virtual ~ObjectWithMenu() { }
};

struct Action {
    Action(const char *, int, int) { }
    void show() { } void hide() { } void enable() { } void disable() { }
};
struct TaskCategory {
    void append(Action *) { }
};
struct TasksCollection {
    static TaskCategory *getCategory(const char *, int) { static TaskCategory c; return &c; }
};

#define BUTTON_OK 0x01   /* ui_elements.h */
/* The real UserInterface frees its progress box in hide_progress and the screen belongs to the GUI task:
 * a step drawn while the box is not shown, while a popup is open, or from another task is a violation. */
struct UserInterface {
    bool box_shown, popup_open;
    UserInterface() : box_shown(false), popup_open(false) { }
    void show_progress(const char *, int) { rec.progress_shown++; box_shown = true; }
    void hide_progress() { rec.progress_hidden++; box_shown = false; }
    void update_progress(const char *, int steps)
    {
        if (!box_shown || popup_open || !pthread_equal(pthread_self(), gui_thread))
            rec.ui_violations++;
        rec.progress_steps += steps;
    }
    int popup(const char *msg, uint8_t)
    {
        rec.popups++; strncpy(rec.popup_text, msg, sizeof(rec.popup_text) - 1);
        popup_open = true;
        if (ui_popup_hook)
            ui_popup_hook();
        popup_open = false;
        return 0;
    }
};
struct SubsysCommand {
    UserInterface *user_interface;
    int functionID;
};

class IecSlave {
public:
    virtual ~IecSlave() { }
    virtual void reset(void) { }
};
enum t_channel_retval { IEC_OK = 0, IEC_BYTE_LOST = -6 };

class IecInterface {
public:
    void configure(void) { rec.configure++; }
    void readdress(int) { rec.readdress++; }
    int register_slave(IecSlave *) { return 3; }
    static IecInterface *get_iec_interface(void) { static IecInterface i; return &i; }
};
extern IecInterface *iec_if;

struct File {
    uint32_t size;
    File() : size(0) { rec.file_is_open = 1; }
    uint32_t get_size() { return size; }
    int seek(uint32_t) { return 0; }
    int write(const void *, uint32_t n, uint32_t *w) { *w = n; rec.written_bytes += n; return 0; }
};
struct FileSystem {
    static const char *get_error_string(FRESULT) { return "error"; }
};
struct FileManager {
    static FileManager *getFileManager(void) { static FileManager f; return &f; }
    FRESULT fopen(const char *, const char *name, int, File **f)
    {
        rec.file_opens++;
        strncpy(rec.last_name, name, sizeof(rec.last_name) - 1);
        *f = new File;
        return 0;
    }
    std::set<std::string> host_files;       /* made with FA_CREATE_NEW; a test may delete them */
    std::set<std::string> host_dirs;
    Path *get_new_path(const char *) { return new Path; }
    FRESULT get_directory(Path *p, IndexedList<FileInfo *> &list, const char *)
    {
        for (int d = 0; d < 2; d++)
            for (const std::string &n : d ? host_dirs : host_files)
                if (n.rfind('/') == p->dir.size() && !n.compare(0, p->dir.size(), p->dir))
                    list.v.push_back(new FileInfo(n.c_str() + p->dir.size() + 1, d ? AM_DIR : 0));
        return 0;
    }
    FRESULT fopen(const char *name, int flags, File **f)
    {
        if (flags & FA_CREATE_NEW) {
            if (!host_files.insert(name).second) return FR_EXIST;
            rec.files_created++;
            strncpy(rec.last_name, name, sizeof(rec.last_name) - 1);
        }
        rec.file_opens++;
        *f = new File;
        return 0;
    }
    FRESULT fclose(File *f)
    {
        rec.file_closes++;
        rec.file_is_open = 0;
        delete f;
        return 0;
    }
};

#define MPS_PRINTER_INTERPRETER_CBM 0
#define MPS_PRINTER_INTERPRETER_EPSONFX80 1
#define MPS_PRINTER_INTERPRETER_IBMGP 2
#define MPS_PRINTER_INTERPRETER_IBMPP 3
struct MpsPrinter {
    static MpsPrinter *getMpsPrinter(void) { static MpsPrinter m; return &m; }
    void Reset() { rec.mps_reset++; }
    void FormFeed() { if (render_hook) render_hook(); rec.form_feed++; }
    void Interpreter(uint8_t *b, int n)
    {
        rec.interpreted_bytes += n;
        for (int i = 0; i < n; i++)
            if (b[i] == 12)             /* a form feed of the program ends the page: it is rendered now */
                FormFeed();
    }
    void setCharsetVariant(int) { }
    void setColorMode(bool) { }
    void setFilename(char *) { }
    void setTopMargin(int) { }
    void setPrintableHeight(int) { }
    void setInterpreter(int) { }
    void setDotSize(int) { }
    void setCBMCharset(int) { }
    void setEpsonCharset(int) { }
    void setIBMCharset(int) { }
};

struct InitFunction {
    InitFunction(const char *, void (*)(void *, void *), void *, void *, int) { }
};

/* The task the firmware creates: here a thread, unless the test keeps the printer task away. */
extern bool host_start_tasks;
extern TaskHandle_t host_dummy_handle;
BaseType_t xTaskCreate(TaskFunction_t fn, const char *, int, void *arg, int, TaskHandle_t *h);
static inline void vTaskDelete(TaskHandle_t) { }

#endif
