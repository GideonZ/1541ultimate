// Host test of the cartridge app. The app runs as a whole, from app_main to its return. The firmware functions that
// it gets work on a simulated cartridge, on files in memory and on a list of keys.

#include "host_test/host_test.h"
#include "u2p_app.h"

#include <map>
#include <set>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

extern "C" int app_main(const u2p_api_t *api, const u2p_app_context_t *ctx);

/* Cartridges */

struct Cartridge
{
    uint8_t lines; // GAME in bit 0, EXROM in bit 1
    Cartridge(uint8_t l) : lines(l) {}
    virtual ~Cartridge() {}
    virtual uint8_t read(uint16_t addr) = 0;
    virtual void write(uint16_t addr, uint8_t value) = 0;
};

struct NoCartridge : Cartridge
{
    NoCartridge() : Cartridge(3) {}
    uint8_t read(uint16_t) { return 0xFF; }
    void write(uint16_t, uint8_t) {}
};

// 8K banks at $8000, selected with $DE00. Unused bank bits are ignored.
struct MagicDesk : Cartridge
{
    std::vector<uint8_t> rom;
    int bank;
    MagicDesk(int banks) : Cartridge(1), rom(banks * 0x2000), bank(0) {}
    uint8_t read(uint16_t addr)
    {
        return ((addr >= 0x8000) && (addr < 0xA000)) ? rom[bank * 0x2000 + (addr & 0x1FFF)] : 0xFF;
    }
    void write(uint16_t addr, uint8_t value)
    {
        if (addr == 0xDE00) {
            bank = value % (rom.size() / 0x2000);
        }
    }
};

// Flash chip with the command set of an AM29F040. It decodes 11 bits of a command address.
struct Flash
{
    std::vector<uint8_t> data;
    int state;
    int erases;
    Flash() : data(64 * 0x2000, 0xFF), state(0), erases(0) {}
    void write(uint32_t addr, uint8_t value)
    {
        uint16_t cmd = addr & 0x7FF;
        if (state == 3) { // program: bits only go from 1 to 0
            data[addr] &= value;
            state = 0;
        } else if ((state == 0 || state == 4) && (cmd == 0x555) && (value == 0xAA)) {
            state++;
        } else if ((state == 1 || state == 5) && (cmd == 0x2AA) && (value == 0x55)) {
            state++;
        } else if ((state == 2) && (cmd == 0x555) && (value == 0xA0)) {
            state = 3;
        } else if ((state == 2) && (cmd == 0x555) && (value == 0x80)) {
            state = 4;
        } else if ((state == 6) && (cmd == 0x555) && (value == 0x10)) {
            data.assign(data.size(), 0xFF);
            erases++;
            state = 0;
        } else {
            state = 0;
        }
    }
};

struct EasyFlash : Cartridge
{
    Flash roml;
    Flash romh;
    uint8_t ram[256];
    int bank;
    uint8_t control;
    EasyFlash() : Cartridge(2), bank(0), control(0) { memset(ram, 0, sizeof(ram)); }
    bool ultimax() { return (control & 7) == 5; }
    uint8_t read(uint16_t addr)
    {
        uint32_t offset = bank * 0x2000 + (addr & 0x1FFF);
        if ((addr >= 0x8000) && (addr < 0xA000)) {
            return roml.data[offset];
        }
        if ((addr >= 0xE000) && ultimax()) {
            return romh.data[offset];
        }
        return ((addr >> 8) == 0xDF) ? ram[addr & 0xFF] : 0xFF;
    }
    void write(uint16_t addr, uint8_t value)
    {
        uint32_t offset = bank * 0x2000 + (addr & 0x1FFF);
        if ((addr >= 0x8000) && (addr < 0xA000) && ultimax()) {
            roml.write(offset, value);
        } else if ((addr >= 0xE000) && ultimax()) {
            romh.write(offset, value);
        } else if ((addr >> 8) == 0xDF) {
            ram[addr & 0xFF] = value;
        } else if ((addr >> 8) == 0xDE) {
            if (addr & 2) {
                control = value;
            } else {
                bank = value & 0x3F;
            }
        }
    }
};

// An EasyFlash 3 reads its slot register back. Everything that it has is lost when it gets a chip erase.
struct EasyFlash3 : EasyFlash
{
    uint8_t slot;
    EasyFlash3() : slot(1) {}
    uint8_t read(uint16_t addr) { return (addr == 0xDE01) ? slot : EasyFlash::read(addr); }
    void write(uint16_t addr, uint8_t value)
    {
        if (addr == 0xDE01) {
            slot = value & 7;
        } else {
            EasyFlash::write(addr, value);
        }
    }
};

/* The firmware */

struct OpenFile
{
    std::string name;
    size_t pos;
};

static Cartridge *cart;
static int preference;
static int bus_setups;
static std::map<std::string, std::string> disk;
static std::set<void *> memory;
static std::set<void *> files;
static std::vector<int> keys;
static std::string shown;  // all text that the app wrote to its window
static std::string popups; // all text of the popups
static int windows;
static uint32_t now;

static int sys_log(const char *, ...) { return 0; }
static void sys_delay(uint32_t ms) { now += ms; }
static uint32_t sys_tick(void) { return now++; }

static void *mem_malloc(size_t size)
{
    void *p = malloc(size);
    memory.insert(p);
    return p;
}
static void mem_free(void *p)
{
    memory.erase(p);
    free(p);
}
static void *mem_realloc(void *p, size_t size)
{
    memory.erase(p);
    p = realloc(p, size);
    memory.insert(p);
    return p;
}

static void *fs_open(const char *path, const char *mode)
{
    if (mode[0] == 'w') {
        disk[path] = "";
    } else if (!disk.count(path)) {
        return NULL;
    }
    OpenFile *f = new OpenFile;
    f->name = path;
    f->pos = 0;
    files.insert(f);
    return f;
}
static int fs_read(void *file, void *buf, int len)
{
    OpenFile *f = (OpenFile *)file;
    size_t n = disk[f->name].copy((char *)buf, len, f->pos);
    f->pos += n;
    return n;
}
static int fs_write(void *file, const void *buf, int len)
{
    disk[((OpenFile *)file)->name].append((const char *)buf, len);
    return len;
}
static int fs_seek(void *file, uint32_t pos)
{
    ((OpenFile *)file)->pos = pos;
    return U2P_OK;
}
static int fs_close(void *file)
{
    files.erase(file);
    delete (OpenFile *)file;
    return U2P_OK;
}
static int fs_exists(const char *path) { return disk.count(path); }

static int ui_popup(const char *msg, uint8_t buttons)
{
    popups += msg;
    return (buttons & BUTTON_YES) ? BUTTON_YES : BUTTON_OK;
}
static int ui_menu(const char *, const char **, int) { return 0; }
static int ui_string_input(const char *, char *buf, int) { return strlen(buf); }
static int ui_path_input(char *buf, int size)
{
    strncpy(buf, "/Usb0/", size);
    return 1;
}
static int ui_getch(void)
{
    if (keys.empty()) {
        return -2; // the user interface is gone
    }
    int key = keys.front();
    keys.erase(keys.begin());
    return key;
}
static int ui_fkey(int n) { return 0x100 + n; }
static int ui_color(int) { return 1; }
static void *ui_open(const char *, int, int)
{
    windows++;
    return &windows;
}
static void *ui_open_full(void) { return ui_open("", 40, 23); }
static void ui_close(void *) { windows--; }
static void ui_ignore(void *) {}
static void ui_ignore_int(void *, int) {}
static void ui_ignore_xy(void *, int, int) {}
static void ui_ignore_char(void *, char) {}
static void ui_puts(void *, const char *s) { shown += s; }
static int ui_size_y(void *) { return 23; }

static uint8_t c64_peek(uint16_t addr) { return cart->read(addr); }
static void c64_poke(uint16_t addr, uint8_t value) { cart->write(addr, value); }
static int c64_read(uint16_t addr, void *dest, int len)
{
    for (int i = 0; i < len; i++) {
        ((uint8_t *)dest)[i] = cart->read(addr + i);
    }
    return len;
}
static uint8_t c64_detect(void) { return cart->lines; }
static int c64_preference(void) { return preference; }
static void c64_setup(void) { bus_setups++; }
static void c64_restore(void) { bus_setups--; }
static void c64_mode(uint8_t) {}

// Runs an action of the app with these keys and then ESC. The app has to give everything back.
static void run(Cartridge &cartridge, const char *action, const char *file, int fkey)
{
    static u2p_sys_api_t sys;
    static u2p_mem_api_t mem;
    static u2p_fs_api_t fs;
    static u2p_ui_api_t ui;
    static u2p_c64_api_t c64;
    sys.size = sizeof(sys), sys.log = sys_log, sys.delay_ms = sys_delay, sys.tick_ms = sys_tick;
    mem.size = sizeof(mem), mem.malloc = mem_malloc, mem.free = mem_free, mem.realloc = mem_realloc;
    fs.size = sizeof(fs), fs.fopen = fs_open, fs.fread = fs_read, fs.fwrite = fs_write, fs.fseek = fs_seek;
    fs.fclose = fs_close, fs.exists = fs_exists;
    ui.size = sizeof(ui), ui.popup = ui_popup, ui.menu = ui_menu, ui.string_input = ui_string_input;
    ui.path_input = ui_path_input, ui.getch = ui_getch, ui.fkey = ui_fkey, ui.color = ui_color;
    ui.screen_open = ui_open, ui.screen_open_full = ui_open_full, ui.screen_close = ui_close;
    ui.win_clear = ui_ignore, ui.win_set_color = ui_ignore_int, ui.win_reverse_mode = ui_ignore_int;
    ui.win_move_cursor = ui_ignore_xy, ui.win_putc = ui_ignore_char, ui.win_puts = ui_puts;
    ui.win_get_size_y = ui_size_y;
    c64.size = sizeof(c64), c64.peek = c64_peek, c64.poke = c64_poke, c64.read = c64_read;
    c64.cart_detect = c64_detect, c64.cart_preference = c64_preference, c64.cart_setup_bus = c64_setup;
    c64.cart_restore_bus = c64_restore, c64.cart_mode = c64_mode;

    u2p_api_t api;
    memset(&api, 0, sizeof(api));
    api.size = sizeof(api), api.abi_major = 1, api.firmware_version = "test";
    api.sys = &sys, api.mem = &mem, api.fs = &fs, api.ui = &ui, api.c64 = &c64;
    u2p_app_context_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.size = sizeof(ctx), ctx.app_path = "/Flash/apps/cartridge.u2a", ctx.action = action, ctx.selected_file = file;

    cart = &cartridge;
    shown.clear();
    popups.clear();
    keys.clear();
    if (fkey) {
        keys.push_back(0x100 + fkey);
    }
    keys.push_back(KEY_ESCAPE);

    EXPECT_EQ(0, app_main(&api, &ctx));
    EXPECT_TRUE(keys.empty());
    EXPECT_TRUE(memory.empty());
    EXPECT_TRUE(files.empty());
    EXPECT_EQ(0, windows);
    EXPECT_EQ(0, bus_setups);
}

static bool was_shown(const char *text) { return shown.find(text) != std::string::npos; }

static void fill(std::vector<uint8_t> &data, uint32_t seed)
{
    for (size_t i = 0; i < data.size(); i++) {
        seed = seed * 1103515245 + 12345;
        data[i] = seed >> 16;
    }
}

static uint32_t number(const std::string &s, size_t pos, int bytes)
{
    uint32_t value = 0;
    while (bytes--) {
        value = (value << 8) | (uint8_t)s[pos++];
    }
    return value;
}

// Checks one CHIP packet and moves past it
static void expect_chip(const std::string &crt, size_t &pos, int bank, int load, const uint8_t *data)
{
    ASSERT_TRUE(pos + 0x2010 <= crt.size());
    EXPECT_TRUE(crt.compare(pos, 4, "CHIP") == 0);
    EXPECT_EQ(0x2010, (int)number(crt, pos + 4, 4));
    EXPECT_EQ(bank, (int)number(crt, pos + 10, 2));
    EXPECT_EQ(load, (int)number(crt, pos + 12, 2));
    EXPECT_EQ(0x2000, (int)number(crt, pos + 14, 2));
    EXPECT_TRUE(!memcmp(crt.data() + pos + 0x10, data, 0x2000));
    pos += 0x2010;
}

static void expect_easyflash_crt(const std::string &crt, EasyFlash &ef)
{
    EXPECT_EQ(0x40 + 128 * 0x2010, (int)crt.size());
    EXPECT_TRUE(crt.compare(0, 16, "C64 CARTRIDGE   ") == 0);
    EXPECT_EQ(32, (int)number(crt, 0x16, 2));
    size_t pos = 0x40;
    for (int bank = 0; bank < 64; bank++) {
        expect_chip(crt, pos, bank, 0x8000, &ef.roml.data[bank * 0x2000]);
        expect_chip(crt, pos, bank, 0xA000, &ef.romh.data[bank * 0x2000]);
    }
}

static void reset()
{
    disk.clear();
    preference = 1;
}

TEST(Cartridge, DumpsMagicDesk)
{
    reset();
    MagicDesk md(8);
    fill(md.rom, 1);
    run(md, "dump", NULL, 3);
    const std::string &crt = disk["/Usb0/cartridge.crt"];
    EXPECT_EQ(0x40 + 8 * 0x2010, (int)crt.size());
    EXPECT_EQ(5, (int)number(crt, 0x16, 2));
    size_t pos = 0x40;
    for (int bank = 0; bank < 8; bank++) {
        expect_chip(crt, pos, bank, 0x8000, &md.rom[bank * 0x2000]);
    }
}

TEST(Cartridge, DumpsEasyFlash)
{
    reset();
    EasyFlash ef;
    fill(ef.roml.data, 2);
    fill(ef.romh.data, 3);
    std::vector<uint8_t> before = ef.roml.data;
    run(ef, "dump", NULL, 3);
    EXPECT_TRUE(before == ef.roml.data); // a dump must not change the cartridge
    expect_easyflash_crt(disk["/Usb0/cartridge.crt"], ef);
}

TEST(Cartridge, WritesWhatItDumped)
{
    reset();
    EasyFlash source;
    fill(source.roml.data, 4);
    fill(source.romh.data, 5);
    run(source, "dump", NULL, 3);

    EasyFlash target;
    fill(target.roml.data, 6); // it has other contents, and is not blank
    fill(target.romh.data, 7);
    run(target, "write", "/Usb0/cartridge.crt", 3);
    EXPECT_TRUE(was_shown("Write complete"));
    EXPECT_EQ(1, target.roml.erases);
    EXPECT_EQ(1, target.romh.erases);
    EXPECT_TRUE(source.roml.data == target.roml.data);
    EXPECT_TRUE(source.romh.data == target.romh.data);

    run(target, "write", "/Usb0/cartridge.crt", 5);
    EXPECT_TRUE(was_shown("All banks verified OK"));
    target.romh.data[12345] ^= 1;
    run(target, "write", "/Usb0/cartridge.crt", 5);
    EXPECT_FALSE(was_shown("All banks verified OK"));
}

TEST(Cartridge, DoesNotWriteAnEasyFlash3)
{
    reset();
    EasyFlash3 ef3;
    fill(ef3.roml.data, 9);
    fill(ef3.romh.data, 10);
    run(ef3, "dump", NULL, 3);
    expect_easyflash_crt(disk["/Usb0/cartridge.crt"], ef3);

    std::vector<uint8_t> roml = ef3.roml.data;
    std::vector<uint8_t> romh = ef3.romh.data;
    run(ef3, "write", "/Usb0/cartridge.crt", 3);
    EXPECT_TRUE(was_shown("No supported flash cart!"));
    EXPECT_EQ(0, ef3.roml.erases + ef3.romh.erases);
    EXPECT_TRUE(roml == ef3.roml.data);
    EXPECT_TRUE(romh == ef3.romh.data);
    EXPECT_EQ(1, (int)ef3.slot);
}

TEST(Cartridge, WritesNothingWithoutAFlashCartridge)
{
    reset();
    disk["/Usb0/a.crt"] = "x";
    MagicDesk md(8);
    fill(md.rom, 8);
    std::vector<uint8_t> before = md.rom;
    run(md, "write", "/Usb0/a.crt", 3);
    EXPECT_TRUE(was_shown("No supported flash cart!"));
    EXPECT_TRUE(before == md.rom);
}

TEST(Cartridge, ReportsAnEmptyPort)
{
    reset();
    NoCartridge none;
    run(none, "dump", NULL, 3);
    EXPECT_TRUE(was_shown("No cartridge detected"));
    EXPECT_TRUE(disk.empty());
    run(none, "inspect", NULL, 0);
    run(none, NULL, NULL, 0); // "Run App"
}

TEST(Cartridge, ExplainsThePreferenceThatBlocksAccess)
{
    reset();
    preference = 0;
    MagicDesk md(8);
    run(md, "dump", NULL, 0);
    EXPECT_TRUE(popups.find("Cartridge Preference") != std::string::npos);
}
