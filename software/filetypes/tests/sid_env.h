/*
 * sid_env.h
 *
 * The world filetype_sid.cc runs in on the host (see the Makefile): files held in memory,
 * the C64's 64K and the cartridge ROM as arrays, a C64 whose cartridge answers the
 * handshake of FileTypeSID :: load, subsystem commands and popups that are recorded, and the
 * SID configuration functions of sid_config.h, which the test scripts (sid_world.cpp).
 *
 * Every header filetype_sid.cc and filetype_sid.h include that is not a plain C library
 * header is a stub in sid_stubs/ that includes this file.
 */
#ifndef SID_ENV_H_
#define SID_ENV_H_

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <map>
#include <string>
#include <vector>

#include "../../io/usb/tests/host_test/host_test.h"
#include "mystring.h"
#include "pattern.h"
#include "return_codes.h"
#include "sid_config.h"

// ---- file system -------------------------------------------------------------------------

typedef int FRESULT;
#define FR_OK      0
#define FR_NO_FILE 4
#define FA_READ    0x01

struct FileSystem {
    static const char *get_error_string(FRESULT) { return "file error"; }
};

struct File {
    const std::vector<uint8_t> *content;
    uint32_t pos;
    File(const std::vector<uint8_t> *c) : content(c), pos(0) { }
    FRESULT read(void *buffer, uint32_t len, uint32_t *transferred);
    FRESULT seek(uint32_t p);
    uint32_t get_size() { return content->size(); }
};

struct FileManager {
    static FileManager *getFileManager();
    FRESULT fopen(const char *path, const char *name, uint8_t flags, File **f);
    void fclose(File *f);
};

struct FileInfo {
    char extension[4];
};

// ---- browser and user interface ----------------------------------------------------------

class Path {
    std::string path;
public:
    Path(const char *p) : path(p ? p : "") { }
    const char *get_path() { return path.c_str(); }
    const char *getLastElement();
    void cd(const char *element);
};

struct BrowsableDirEntry {
    std::string name;
    Path path;
    FileInfo info;
    BrowsableDirEntry(const char *n, const char *ext) : name(n), path("") {
        strncpy(info.extension, ext, 3);
        info.extension[3] = 0;
    }
    const char *getName() { return name.c_str(); }
    Path *getPath() { return &path; }
    FileInfo *getInfo() { return &info; }
};

#define BUTTON_OK  0x01
#define BUTTON_YES 0x02
#define BUTTON_NO  0x04

struct UserInterface {
    int popup(const char *msg, uint8_t buttons);
    int run_editor(const char *text, int length);
};

struct Action;
class SubsysCommand {
public:
    UserInterface *user_interface;
    int subsysID;
    int functionID;
    int mode;
    SubsysCommand(UserInterface *ui, int subID, int funcID, int m, const char * = NULL, const char * = NULL)
        : user_interface(ui), subsysID(subID), functionID(funcID), mode(m) { }
    SubsysResultCode_e execute(void); // records the command and deletes it, as the firmware does
    // the messages of the error popups, cut out of software/infra/subsys.h (see the Makefile)
#include "subsys_error_string.inc"
};

struct Action {
    std::string name;
    int function;
    int mode;
    Action(const char *n, SubsysResultCode_e (*)(SubsysCommand *), int f, int m) : name(n), function(f), mode(m) { }
};

template <class T> class IndexedList {
public:
    std::vector<T> items;
    void append(T t) { items.push_back(t); }
};

class FileType {
public:
    virtual ~FileType() { }
    virtual int fetch_context_items(IndexedList<Action *> &list) { return 0; }
    static void *getFileTypeFactory() { return NULL; }
};

template <class A, class B> class FactoryRegistrator {
public:
    FactoryRegistrator(void *, B (*)(A)) { }
};

class InitFunction {
public:
    InitFunction(const char *, void (*)(void *, void *), void *, void *) { }
};

class StreamTextLog {
    std::string text;
public:
    StreamTextLog(int) { }
    void format(const char *fmt, ...);
    const char *getText() { return text.c_str(); }
    int getLength() { return (int)text.length(); }
};

// ---- the C64 -----------------------------------------------------------------------------

typedef struct {
    uint8_t id;
    const char *name;
    void *custom_addr;
    uint32_t length;
    uint16_t type;
    uint16_t require;
} cart_def;

#define CART_TYPE_16K 0x02
#define CART_RAM      0x80
#define CART_UCI_DFFC 0x01

#define SUBSYSID_C64     1
#define C64_STOP_COMMAND 0x01
#define C64_START_CART   0x02

struct SidWorld;
extern SidWorld world;
uint8_t *world_c64(void);

#define C64_MEMORY_BASE ((uintptr_t)world_c64())
#define C64_POKE(a, v)  (world_c64()[(a) & 0xFFFF] = (uint8_t)(v))
#define C64_PEEK(a)     (world_c64()[(a) & 0xFFFF])

class C64 {
public:
    static C64 *getMachine();
    bool exists();
    void stop(bool);
    void resume();         // the cartridge answers the handshake while the C64 runs
    void init_cartridge();
    static uint8_t *get_cartridge_rom_addr();
};

static inline void wait_ms(int) { }

// the host is little endian, like the firmware's CPU
static inline uint32_t cpu_to_32le(uint32_t v) { return v; }
static inline uint16_t le2cpu(uint16_t v) { return v; }

// ---- everything the test sets, and everything the code under test did --------------------

struct SidWorld {
    std::map<std::string, std::vector<uint8_t> > files; // by file name, the path is ignored
    uint8_t c64[65536];
    uint8_t cart_rom[16384];   // the cartridge that runs, C64 :: get_cartridge_rom_addr
    bool machine_exists;
    bool cart_answers;         // the cartridge answers the handshake of FileTypeSID :: load
    int popup_answer;

    std::vector<std::string> popups;
    std::string editor;        // what showInfo showed
    std::vector<std::string> commands; // "stop", "start", "init cartridge", and SidTuneState:
                                       // "tune starting", "tune playing", "tune stopped"
    std::vector<int> started_carts;    // the mode of each C64_START_CART: the cart_def, cut to an int
    int opens, closes;

    // the SID configuration functions of sid_config.h
    int check_available;       // what SidAutoConfigCheck returns, -1 = all requested SIDs
    int check_with_ultisids;   // what it returns in withUltiSids, -1 = all requested SIDs
    uint8_t pause_mode;        // what SidPauseMode returns
    std::vector<std::string> chip_names; // what SidChipNames names the SIDs, empty: nothing
    int autoconfig_calls;
    int autoconfig_count;
    bool autoconfig_force;
    bool autoconfig_fm;
    bool pause_mode_fm;
    t_sid_definition autoconfig_requests[16];
    int check_calls;
};
void reset_world();

#endif
