// The emulation mode of a SIDKick, against a model of the chip's configuration registers.
//
// The model follows the handling of $1D-$1F in the chips' own firmware: SIDKick pico (github.com/frntc/SIDKick-pico, Source/SKpico.c) and
// SIDKick for the Teensy (github.com/frntc/SIDKick, Source/SIDKick/SIDKick.ino).
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct Chip {
    bool pico;
    uint8_t flash[704], config[704];    // the Teensy version: ten profiles of 64 bytes, then the number of the active one. The pico: one of 64.
    int playing;                        // the type the emulation runs with
    bool config_mode, write_only;
    int config_ms;                      // time left in config mode; each access to $1D and $1E starts it again
    int index;

    void power_on(bool is_pico, uint8_t type, int profile = 0) {
        pico = is_pico;
        memset(flash, 0, sizeof(flash));
        for (int i = 0; i < 10; i++) {
            flash[i * 64] = 3;          // no profile but the active one may be touched or shown
        }
        flash[profile * 64] = type;
        if (!pico) {
            flash[640] = profile;
        }
        memcpy(config, flash, sizeof(config));
        playing = type;
        config_mode = write_only = false;
        config_ms = 0;
        index = 0;
    }
    void stay(void) {
        config_mode = true;
        config_ms = 26;                 // 25000 cycles
    }
    void elapse(int ms) {
        config_ms -= ms;
        if (config_ms <= 0) {
            config_mode = false;
        }
    }
    uint8_t version(int i) {
        static const unsigned char p[] = { 0x53, 0x4b, 0x10, 0x09, 0x03, 0x0f }, t[] = { 0x53, 0x49, 0x44, 0x4b, 0x09, 0x03, 0x0b };
        return pico ? (i < 6 ? p[i] : 0) : (i < 7 ? t[i] : 0);
    }
    int active(void) { return pico ? 0 : config[640] * 64; }
    uint8_t &at(int i) { return config[pico ? (i & 63) : i]; }

    void write(int reg, uint8_t data) {
        if (write_only) {
            return;
        }
        if (reg == 0x1F) {
            if (pico && config_mode) {
                config_mode = false;    // any value, 0xFF too
            } else if (data == 0xFF) {
                stay();
            } else if (!pico && (data == 0xFD)) {
                write_only = true;
            }
        } else if (config_mode && (reg == 0x1E)) {
            index = (data >= 224) ? 65536 - 224 + data : data * 64;
            stay();
        } else if (config_mode && (reg == 0x1D)) {
            if (data >= 0xFE) {
                playing = config[active()];
                config_mode = false;
                if (data == 0xFF) {
                    memcpy(flash, config, sizeof(flash));
                }
            } else {
                at(index++) = data;
                stay();
            }
        }
    }
    uint8_t read(int reg) {
        if (write_only || !config_mode || (reg != 0x1D)) {
            return 0;
        }
        stay();
        return (index >= 65536) ? version(index++ - 65536) : (uint8_t)at(index++);
    }
};

static Chip chip;

// The driver reaches the chip through a volatile uint8_t *. Compiled with this class in place of uint8_t, each access to the register window
// goes to the model, in order.
class BusByte {
    uint8_t v;
    int reg(void) const volatile;
public:
    BusByte() = default;
    constexpr BusByte(int x) : v((uint8_t)x) { }
    BusByte(const BusByte &) = default;
    BusByte &operator=(const BusByte &) = default;
    BusByte &operator=(int x) { *(volatile BusByte *)this = x; return *this; }
    void operator=(int x) volatile {
        if (reg() >= 0) {
            chip.write(reg(), (uint8_t)x);
        } else {
            v = (uint8_t)x;
        }
    }
    operator int() const volatile { return reg() >= 0 ? chip.read(reg()) : v; }
};
static BusByte window[32];
int BusByte :: reg(void) const volatile
{
    return ((this >= window) && (this < window + 32)) ? (int)(this - window) : -1;
}

#define uint8_t BusByte
#include "../sid_device_sidkick.cc"
#undef uint8_t

int C64_MODE = 0;
void wait_ms(int ms) { chip.elapse(ms); }
SidDevice :: SidDevice(int socket) : socket(socket) { }
SidDevice :: ~SidDevice() { }
volatile BusByte *SidDevice :: pre(void) { return window; }
static int resumed_in_config_mode = 0;
void SidDevice :: post(void) { resumed_in_config_mode += chip.config_mode; }    // the C64 runs again

static int failures = 0;
static void check(const char *what, int got, int want)
{
    printf("%s %s: %d", got == want ? "ok  " : "FAIL", what, got);
    if (got != want) {
        printf(", expected %d", want);
        failures++;
    }
    printf("\n");
}

static void test_chip(const char *name, bool pico, int profile)
{
    printf("%s\n", name);
    chip.power_on(pico, 1, profile);
    resumed_in_config_mode = 0;
    check("detected", SidDeviceSidKick :: detect(window), pico ? 1 : 2);
    check("  and out of config mode after it", chip.config_mode, 0);
    SidDeviceSidKick *dev = new SidDeviceSidKick(0, window, pico ? 1 : 0);
    ConfigStore *store = ConfigManager :: getConfigManager()->added;
    check("the setting is the chip's own mode at the start", store->item.getValue(), 1);

    static const char *menu[] = { "menu: 6581", "menu: 8580", "menu: 8580 DigiBoost" };
    for (int type = 0; type < 3; type++) {
        store->at_open_config();
        store->item.change(type);
        check(menu[type], chip.playing, type);
        store->at_open_config();
        check("  the menu shows it when opened again", store->item.getValue(), type);
    }

    chip.power_on(pico, 1, profile);
    store->item.setValueQuietly(0);
    store->effectuate();
    check(".cfg file: 6581", chip.playing, 0);

    chip.power_on(pico, 1, profile);
    dev->SetSidType(1);
    check("SetSidType: 6581", chip.playing, 0);
    dev->SetSidType(2);
    check("SetSidType: 8580", chip.playing, 2);

    // the SID2 type is byte 8 of the active configuration
    chip.power_on(pico, 1, profile);
    store->at_open_config();
    check("a SID2 type of 6581 is a second SID", dev->HasSecondSid(), 1);
    chip.config[chip.active() + 8] = 3;
    store->at_open_config();
    check("  and none is not", dev->HasSecondSid(), 0);
    dev->SetSecondSidType(1);
    check("SetSecondSidType: 6581", chip.config[chip.active() + 8], 0);
    check("  and leaves the type of SID1", chip.config[chip.active()], 1);
    check("  and applies it", chip.config_mode + chip.write_only, 0);
    dev->SetSecondSidType(2);
    check("SetSecondSidType: 8580", chip.config[chip.active() + 8], 2);
    check("  and leaves the type of SID1", chip.playing, 1);
    dev->SetSidType(1);
    check("  and SetSidType still works after it", chip.playing, 0);

    check("the C64 never runs with the chip in config mode", resumed_in_config_mode, 0);
    check("the flash is unchanged", chip.flash[profile * 64], 1);
    check("the other profiles are unchanged", (profile == 0) || (chip.config[0] == 3), 1);
    delete dev;
}

int main(void)
{
    test_chip("SIDKick pico", true, 0);
    test_chip("SIDKick (Teensy), profile 0", false, 0);
    test_chip("SIDKick (Teensy), profile 4", false, 4);
    printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
