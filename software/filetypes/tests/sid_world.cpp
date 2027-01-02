/*
 * sid_world.cpp
 *
 * The stand-ins of sid_env.h, and the SID configuration functions of sid_config.h as the
 * test scripts them. filetype_sid.cc defines weak versions of these, for the platforms
 * without an audio configurator; the ones here replace them, as u64_config.cc does on the
 * Ultimate 64.
 */
#include "sid_env.h"

SidWorld world;

uint8_t *world_c64(void) { return world.c64; }

void reset_world()
{
    world.files.clear();
    memset(world.c64, 0x55, sizeof(world.c64)); // not cleared by the C64, the firmware clears it
    memset(world.cart_rom, 0xEE, sizeof(world.cart_rom));
    world.machine_exists = true;
    world.cart_answers = true;
    world.popup_answer = BUTTON_NO;
    world.popups.clear();
    world.editor.clear();
    world.commands.clear();
    world.started_carts.clear();
    world.opens = world.closes = 0;
    world.check_available = -1;
    world.check_with_ultisids = -1;
    world.pause_mode = 0;
    world.chip_names.clear();
    world.autoconfig_calls = 0;
    world.autoconfig_count = 0;
    world.autoconfig_force = false;
    world.autoconfig_fm = false;
    world.pause_mode_fm = false;
    memset(world.autoconfig_requests, 0, sizeof(world.autoconfig_requests));
    world.check_calls = 0;
}

// ---- file system -------------------------------------------------------------------------

FRESULT File::read(void *buffer, uint32_t len, uint32_t *transferred)
{
    uint32_t avail = (pos < content->size()) ? content->size() - pos : 0;
    uint32_t n = (len < avail) ? len : avail;
    if (n) {
        memcpy(buffer, content->data() + pos, n);
    }
    pos += n;
    *transferred = n;
    return FR_OK;
}

FRESULT File::seek(uint32_t p)
{
    pos = p;
    return FR_OK;
}

FileManager *FileManager::getFileManager()
{
    static FileManager fm;
    return &fm;
}

FRESULT FileManager::fopen(const char *, const char *name, uint8_t, File **f)
{
    std::map<std::string, std::vector<uint8_t> >::const_iterator it = world.files.find(name);
    if (it == world.files.end()) {
        *f = NULL;
        return FR_NO_FILE;
    }
    *f = new File(&it->second);
    world.opens++;
    return FR_OK;
}

void FileManager::fclose(File *f)
{
    world.closes++;
    delete f;
}

// ---- browser and user interface ----------------------------------------------------------

const char *Path::getLastElement()
{
    size_t slash = path.find_last_of('/');
    return path.c_str() + ((slash == std::string::npos) ? 0 : slash + 1);
}

void Path::cd(const char *element)
{
    if (!strcmp(element, "..")) {
        size_t slash = path.find_last_of('/');
        path = (slash == std::string::npos) ? "" : path.substr(0, slash);
    } else {
        path = path.empty() ? element : path + "/" + element;
    }
}

int UserInterface::popup(const char *msg, uint8_t)
{
    world.popups.push_back(msg);
    return world.popup_answer;
}

int UserInterface::run_editor(const char *text, int length)
{
    world.editor.assign(text, length);
    return 0;
}

SubsysResultCode_e SubsysCommand::execute(void)
{
    if (functionID == C64_STOP_COMMAND) {
        world.commands.push_back("stop");
    } else if (functionID == C64_START_CART) {
        world.commands.push_back("start");
        world.started_carts.push_back(mode); // the cart_def, cut to an int as the firmware does
    } else {
        world.commands.push_back("other");
    }
    delete this;
    return SSRET_OK;
}

void StreamTextLog::format(const char *fmt, ...)
{
    char buffer[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, ap);
    va_end(ap);
    text += buffer;
}

// ---- the C64 -----------------------------------------------------------------------------

C64 *C64::getMachine()
{
    static C64 machine;
    return &machine;
}

bool C64::exists() { return world.machine_exists; }
void C64::stop(bool) { }
void C64::init_cartridge() { world.commands.push_back("init cartridge"); }
uint8_t *C64::get_cartridge_rom_addr() { return world.cart_rom; }

void C64::resume()
{
    if (world.cart_answers && (world.c64[2] == 0xAA)) {
        world.c64[2] = 0x01; // the cartridge is ready for the SID file
    }
}

// ---- the SID configuration functions of sid_config.h -------------------------------------

bool SidAutoConfig(int count, t_sid_definition *requests, bool forceUltiSids, bool fmOpl)
{
    world.autoconfig_calls++;
    world.autoconfig_count = count;
    world.autoconfig_force = forceUltiSids;
    world.autoconfig_fm = fmOpl;
    for (int i = 0; (i < count) && (i < 16); i++) {
        world.autoconfig_requests[i] = requests[i];
    }
    return true;
}

// recorded among the commands, so that a test sees it next to the start of the player
void SidTuneState(int state)
{
    static const char *names[] = { "tune stopped", "tune starting", "tune playing" };
    world.commands.push_back(names[state]);
}

uint8_t SidPauseMode(bool fmOpl)
{
    world.pause_mode_fm = fmOpl;
    return world.pause_mode;
}

int SidAutoConfigCheck(int count, t_sid_definition *, int *withUltiSids)
{
    world.check_calls++;
    *withUltiSids = (world.check_with_ultisids < 0) ? count : world.check_with_ultisids;
    return (world.check_available < 0) ? count : world.check_available;
}

void SidChipNames(int count, const t_sid_definition *, char (*names)[SID_CHIP_NAME_LENGTH + 1])
{
    for (int i = 0; i < count; i++) {
        names[i][0] = 0;
        if (i < (int)world.chip_names.size()) {
            strncpy(names[i], world.chip_names[i].c_str(), SID_CHIP_NAME_LENGTH);
            names[i][SID_CHIP_NAME_LENGTH] = 0;
        }
    }
}
