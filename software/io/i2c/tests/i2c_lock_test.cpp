// Every caller of I2C_Driver::i2c_lock() is run twice: with the bus free, and with the mutex held
// by another task for longer than the lock timeout. In the second case it must not touch the bus
// and must not give the mutex: on the target a give by a task that does not hold it stops the CPU
// in configASSERT.
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <string>
#include "host_test/host_test.h"
#include "i2c_drv.h"

// ------------------------------------------------------------------ the mutex
enum Owner { FREE, CALLER, OTHER_TASK };
static Owner owner;
static int foreign_gives;

SemaphoreHandle_t xSemaphoreCreateMutex(void) { static int m; return &m; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t)
{
    if (owner != FREE) return pdFALSE; // the wait runs out
    owner = CALLER;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t)
{
    if (owner != CALLER) { foreign_gives++; return pdFALSE; }
    owner = FREE;
    return pdTRUE;
}

// ------------------------------------------------------------------ the bus
volatile uint8_t test_scl, test_sda, test_boardrev;
static int transfers, channel_changes;
static int nak; // what the device answers to every byte sent

class RecordingI2C : public I2C_Driver
{
public:
    void set_channel(int) { channel_changes++; }
    void i2c_start() { transfers++; }
    void i2c_restart() { }
    void i2c_stop() { }
    int i2c_send_byte(const uint8_t) { return nak; }
    uint8_t i2c_receive_byte(int) { return 0; }
};

static void start_with(Owner o)
{
    static RecordingI2C bus;
    i2c = &bus;
    owner = o;
    foreign_gives = transfers = channel_changes = 0;
    nak = 0;
}

#define EXPECT_BUS_LEFT_ALONE() do { \
    EXPECT_EQ(foreign_gives, 0); \
    EXPECT_EQ(transfers, 0); \
    EXPECT_EQ(channel_changes, 0); \
    EXPECT_EQ((int)owner, (int)OTHER_TASK); \
} while (0)

#define EXPECT_USED_AND_RELEASED() do { \
    EXPECT_EQ(foreign_gives, 0); \
    EXPECT_TRUE(transfers > 0); \
    EXPECT_EQ((int)owner, (int)FREE); \
} while (0)

// ------------------------------------------------------------------ what the callers refer to
#define NAU8822_I2C_ADDRESS 0x34
#define PLL1 0xC8
typedef int t_video_mode;
struct t_video_color_timing { int m; uint32_t frac; };
static const t_video_color_timing timing = { 16, 0 };
static const t_video_color_timing *color_timings[] = { &timing };
static void calc_pll(float, float, uint8_t *bytes) { memset(bytes, 0, 16); }

#define U64_HDMI_HPD_RESET   0x01
#define U64_HDMI_DDC_ENABLE  0x02
#define U64_HDMI_DDC_DISABLE 0x04
#define U64_HDMI_HPD_CURRENT 0x08
struct HdmiReg {
    bool ddc;
    void operator=(int v) { if (v == U64_HDMI_DDC_ENABLE) ddc = true; if (v == U64_HDMI_DDC_DISABLE) ddc = false; }
    bool unplugged;
    operator int() const { return unplugged ? 0 : U64_HDMI_HPD_CURRENT; }
};
static HdmiReg U64_HDMI_REG;

#define CAPAB_ULTIMATE64 1
static int getFpgaCapabilities() { return CAPAB_ULTIMATE64; }

#define BUTTON_OK 1
#define FA_WRITE 2
#define FA_CREATE_NEW 4
#define FA_CREATE_ALWAYS 8
typedef int FRESULT;
#define FR_OK 0
static int dialogs, files_opened;
static std::string popup_text;
// The mutex and the DDC switch as they were when the person was asked for a file name.
static Owner owner_at_name_box;
static bool ddc_at_name_box;
struct File { FRESULT write(const void *, uint32_t, uint32_t *) { return FR_OK; } };
struct FileManager {
    FRESULT fopen(const char *, const char *, int, File **f) { static File file; *f = &file; files_opened++; return FR_OK; }
    void fclose(File *) { }
};
struct UserInterface {
    int string_box(const char *, char *name, int)
    {
        dialogs++;
        owner_at_name_box = owner;
        ddc_at_name_box = U64_HDMI_REG.ddc;
        strcpy(name, "edid");
        return 4;
    }
    void popup(const char *text, int) { dialogs++; popup_text = text; }
};
struct SubsysCommand { int functionID; UserInterface *user_interface; std::string path; };
static void set_extension(char *, const char *, int) { }

#define MENU_U64_SAVEEDID 1

struct U64Config {
    uint8_t edid[1024];
    int edid_size;
    bool read_edid();
};

// ------------------------------------------------------------------ the callers, cut from the tree
#include "nau8822.inc"
#include "video_pll.inc"
#include "external_pll.inc"
#include "read_edid.inc"

static void save_edid(void)
{
    UserInterface ui;
    SubsysCommand command = { MENU_U64_SAVEEDID, &ui, "/Usb0" };
    SubsysCommand *cmd = &command;
    FileManager filemanager, *fm = &filemanager;
    File *f = 0;
    uint8_t edid[256];
    char name[32] = "";
    FRESULT fres;
    uint32_t trans;
    switch (cmd->functionID) {
#include "save_edid.inc"
    }
}

static void sid_config(void)
{
    uint8_t sid_ctrl_value = 0x5A;
#include "sid_config.inc"
}

#include "config_socket.inc"

static void result_message(int, const char *) { }
#include "test_keyboard.inc"

// ------------------------------------------------------------------ tests
TEST(I2cLock, nau8822_free) { start_with(FREE); nau8822_set_input_level(1); EXPECT_USED_AND_RELEASED(); }
TEST(I2cLock, nau8822_busy) { start_with(OTHER_TASK); nau8822_set_input_level(1); EXPECT_BUS_LEFT_ALONE(); }

TEST(I2cLock, video_pll_free) { start_with(FREE); SetVideoPll(0, 0); EXPECT_USED_AND_RELEASED(); }
TEST(I2cLock, video_pll_busy) { start_with(OTHER_TASK); SetVideoPll(0, 0); EXPECT_BUS_LEFT_ALONE(); }

static const uint8_t blob[8] = { 0 };
TEST(I2cLock, external_pll_free) { start_with(FREE); SetExternalPLL(blob); EXPECT_USED_AND_RELEASED(); }
TEST(I2cLock, external_pll_busy) { start_with(OTHER_TASK); SetExternalPLL(blob); EXPECT_BUS_LEFT_ALONE(); }

TEST(I2cLock, read_edid_free)
{
    start_with(FREE);
    U64Config config;
    config.read_edid();
    EXPECT_USED_AND_RELEASED();
    EXPECT_FALSE(U64_HDMI_REG.ddc);
}
TEST(I2cLock, read_edid_busy)
{
    start_with(OTHER_TASK);
    U64Config config;
    config.edid_size = 128; // from an earlier read
    EXPECT_FALSE(config.read_edid());
    EXPECT_EQ(config.edid_size, 128); // nothing was read, so what was known still holds
    EXPECT_BUS_LEFT_ALONE();
    EXPECT_FALSE(U64_HDMI_REG.ddc);
}
TEST(I2cLock, read_edid_no_monitor_forgets_the_edid)
{
    start_with(FREE);
    U64Config config;
    config.edid_size = 128;
    U64_HDMI_REG.unplugged = true;
    EXPECT_FALSE(config.read_edid());
    U64_HDMI_REG.unplugged = false;
    EXPECT_EQ(config.edid_size, 0);
}
TEST(I2cLock, read_edid_failed_read_forgets_the_edid)
{
    start_with(FREE);
    U64Config config;
    config.edid_size = 128;
    nak = 1;
    EXPECT_FALSE(config.read_edid());
    EXPECT_EQ(config.edid_size, 0);
    EXPECT_EQ((int)owner, (int)FREE);
}

// The timeout message names the holder, also after others have failed to get the lock.
TEST(I2cLock, timeout_message_names_the_holder)
{
    start_with(FREE);
    EXPECT_TRUE(i2c->i2c_lock("the holder"));
    EXPECT_FALSE(i2c->i2c_lock("first waiter"));

    FILE *capture = tmpfile();
    fflush(stdout);
    int saved = dup(1);
    dup2(fileno(capture), 1);
    bool got = i2c->i2c_lock("second waiter");
    fflush(stdout);
    dup2(saved, 1);
    close(saved);

    char text[256] = "";
    rewind(capture);
    size_t n = fread(text, 1, sizeof(text) - 1, capture);
    text[n] = 0;
    fclose(capture);
    i2c->i2c_unlock();

    EXPECT_FALSE(got);
    EXPECT_TRUE(strstr(text, "Requester: second waiter, Current Lock: the holder") != NULL);
}

TEST(I2cLock, save_edid_free)
{
    start_with(FREE);
    dialogs = files_opened = 0;
    save_edid();
    EXPECT_USED_AND_RELEASED();
    EXPECT_EQ(files_opened, 1);
    EXPECT_FALSE(U64_HDMI_REG.ddc);
}
// A person may take any length of time to type the name: the bus must be free meanwhile.
TEST(I2cLock, save_edid_name_is_asked_with_the_bus_free)
{
    start_with(FREE);
    dialogs = files_opened = 0;
    owner_at_name_box = OTHER_TASK;
    ddc_at_name_box = true;
    save_edid();
    EXPECT_EQ(dialogs, 1);
    EXPECT_EQ((int)owner_at_name_box, (int)FREE);
    EXPECT_FALSE(ddc_at_name_box);
}

TEST(I2cLock, save_edid_busy)
{
    start_with(OTHER_TASK);
    dialogs = files_opened = 0;
    popup_text.clear();
    save_edid();
    EXPECT_BUS_LEFT_ALONE();
    EXPECT_EQ(dialogs, 1); // the person is told, as for a read that fails
    EXPECT_TRUE(popup_text == "Failed to read EDID");
    EXPECT_EQ(files_opened, 0);
    EXPECT_FALSE(U64_HDMI_REG.ddc);
}

TEST(I2cLock, sid_config_free) { start_with(FREE); sid_config(); EXPECT_USED_AND_RELEASED(); }
TEST(I2cLock, sid_config_busy) { start_with(OTHER_TASK); sid_config(); EXPECT_BUS_LEFT_ALONE(); }

TEST(I2cLock, config_socket_free) { start_with(FREE); config_socket(0, 1); EXPECT_USED_AND_RELEASED(); }
TEST(I2cLock, config_socket_busy) { start_with(OTHER_TASK); config_socket(0, 1); EXPECT_BUS_LEFT_ALONE(); }

TEST(I2cLock, test_keyboard_free) { start_with(FREE); U64TestKeyboard(); EXPECT_USED_AND_RELEASED(); }
TEST(I2cLock, test_keyboard_busy)
{
    start_with(OTHER_TASK);
    EXPECT_TRUE(U64TestKeyboard() != 0); // a test that did not run is a failed test
    EXPECT_BUS_LEFT_ALONE();
}
