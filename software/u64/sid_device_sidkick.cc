/*
 * sid_device_pdsid.cc
 *
 *  Created on: Feb 22, 2026
 *      Author: gideon
 */

#include "sid_device_sidkick.h"
#include "config.h"
#include <stdio.h>
#include "c64.h"
#include "dump_hex.h"

#define CFG_KICKSID_TYPE 0x01

#define SID_TYPE_6581       0
#define SID_TYPE_8580       1
#define SID_TYPE_8580_BOOST 2
#define SID_TYPE_NONE       3

// 0 = 6581, 1 = 8580, 2 = 8580+digiboost
#define CFG_SID1_TYPE           0

// digiboost strength:  0 .. 15
#define CFG_SID1_DIGIBOOST      1

// volume: 0 .. 14
#define CFG_SID1_VOLUME         3

// 0 = 6581, 1 = 8580, 2 = 8580+digiboost, 3 = none, 4 = Sound Expander, 5 = Sound Expander passive (= write-only)
#define CFG_SID2_TYPE           8

// digiboost strength:  0 .. 15
#define CFG_SID2_DIGIBOOST      9


static const char *chips[] = { "6581", "8580", "8580 DigiBoost", "None" };

static struct t_cfg_definition sidkick_config[] = {
    { CFG_KICKSID_TYPE, CFG_TYPE_ENUM, "Emulation Mode",             "%s", chips,      0,  3, 0 },
    { CFG_TYPE_END,     CFG_TYPE_END,  "",                           "",   NULL,       0,  0, 0 } };


// On the Pico any write to $1F ends config mode once it is in it. The Teensy version leaves it by itself after
// 25000 cycles; 0xFD would make it deaf to further configuration until the next reset.
static void leave_config_mode(volatile uint8_t *base)
{
    base[0x1f] = 0x00;
}

// The time until the Teensy version has left config mode: 25000 cycles after the last access. Before that the C64
// must not run: what it writes to $D41D would go into the configuration, and 0xFF there writes the EEPROM.
#define TEENSY_CONFIG_TIMEOUT_MS 30

SidDeviceSidKick::SidDeviceSidKick(int socket, volatile uint8_t *base, int subtype) : SidDevice(socket)
{
    pico = (subtype == 1);
    char name[40];
    sprintf(name, "SID Socket %d: SidKick%s", socket + 1, subtype ? " Pico" : "");
    sid2Type = SID_TYPE_NONE;
    u64Build = false;

    config = new SidDeviceSidKick :: SidKickConfig(this, name, sidkick_config);
    ConfigManager::getConfigManager()->add_custom_store(config);
    config->set_sort_order(SORT_ORDER_CFG_SIDREP + socket);

    // Take the mode the device is actually in, rather than leaving the item at
    // its default. Saving a .cfg without having opened the SID menu first would
    // otherwise record 6581 for everyone. ArmSid reads its parameters at this
    // same point for the same reason.
    config->at_open_config();
    config->set_effectuated();
}

// Enters config mode at the first byte of the active configuration. The Teensy version has ten
// profiles, and the number of the active one is the first byte after them.
void SidDeviceSidKick :: select_config(volatile uint8_t *base)
{
    uint8_t profile = 0;
    base[0x1f] = 0xFF; // enter config mode
    if (!pico) {
        base[0x1e] = 10;
        profile = base[0x1d];
        if (profile > 9) {
            profile = 0;
        }
    }
    base[0x1e] = profile;
}

// Sets a byte of the active configuration until the chip restarts. A byte can't be selected on its
// own: $1E selects a profile (the Pico has only one), and each read of $1D steps to the next byte.
// 0xFE applies the configuration and leaves config mode; 0xFF would also write it to the chip's flash.
void SidDeviceSidKick :: write_config(volatile uint8_t *base, int index, uint8_t value)
{
    select_config(base);
    for (int n = 0; n < index; n++) {
        int skipped = base[0x1d];
        (void)skipped;
    }
    base[0x1d] = value;
    base[0x1d] = 0xFE;
    // The Pico applies it within the write, the Teensy version in its main loop.
    wait_ms(pico ? 5 : 20);
}

// Sets the type of the first SID until the chip restarts.
void SidDeviceSidKick :: write_mode(volatile uint8_t *base, uint8_t mode)
{
    write_config(base, CFG_SID1_TYPE, mode);
}

void SidDeviceSidKick :: SetSidType(int type)
{
    volatile uint8_t *base = pre();
    pre_mode = C64_MODE;
    C64_MODE = MODE_ULTIMAX; // force I/O range on

    type--; // receive 1 = 6581, 2 = 8580 => map to 0 and 1

    // Set sid#2 to none for now
    write_mode(base, type ? SID_TYPE_8580_BOOST : SID_TYPE_6581);

    // Restore C64 mode
    C64_MODE = pre_mode;
    post();
}

SidDeviceSidKick :: SidKickConfig :: SidKickConfig(SidDeviceSidKick *parent, const char *name, t_cfg_definition *defs)
    : ConfigStore(NULL, name, defs, NULL), parent(parent)
{
    set_hook_object(parent);
    // Make most settings 'hot' ;)
    set_change_hook(CFG_KICKSID_TYPE, S_cfg_pdsid_type);
}


SidDeviceSidKick::~SidDeviceSidKick()
{
    // TODO Auto-generated destructor stub
}

void SidDeviceSidKick::SidKickConfig :: effectuate(void)
{
    ConfigItem *i = find_item(CFG_KICKSID_TYPE);
    if (!i) {
        set_effectuated();
        return;
    }

    volatile uint8_t *base = parent->pre();
    parent->pre_mode = C64_MODE;
    C64_MODE = MODE_ULTIMAX; // force I/O range on

    parent->write_mode(base, i->getValue() & 3);

    // Restore C64 mode
    C64_MODE = parent->pre_mode;
    parent->post();
    set_effectuated();
}

// The version string, e.g. "SKpico0.30/UDAC64" with "pico" in screen codes: the U after the
// slash marks the firmware for the Ultimate 64 / C64 Ultimate adapter board (U64BOARD).
static bool isU64Build(const uint8_t *version, int length)
{
    for (int n = 6; n < length - 1; n++) {
        if (version[n] == '/') {
            return (version[n + 1] == 'U');
        }
    }
    return false;
}

// SID2 is a SID when its type is 6581, 8580 or 8580 DigiBoost (not none or Sound Expander).
// The U64 build detects the FM sound by its address, so there SID2 also plays with type 4 or 5,
// as an 8580, and only none disables it.
bool SidDeviceSidKick :: HasSecondSid(void)
{
    if (u64Build) {
        return (sid2Type != SID_TYPE_NONE);
    }
    return (sid2Type <= SID_TYPE_8580_BOOST);
}

void SidDeviceSidKick :: SetSecondSidType(int type)
{
    volatile uint8_t *base = pre();
    pre_mode = C64_MODE;
    C64_MODE = MODE_ULTIMAX; // force I/O range on

    write_config(base, CFG_SID2_TYPE, (type != 1) ? SID_TYPE_8580_BOOST : SID_TYPE_6581); // same as SID1, see SetSidType

    // Restore C64 mode
    C64_MODE = pre_mode;
    post();
}

int SidDeviceSidKick::SidKickConfig:: S_cfg_pdsid_type(ConfigItem *it)
{
    ((SidKickConfig *)it->store)->effectuate();
    return 0;
}

void SidDeviceSidKick::SidKickConfig :: at_open_config(void)
{
    volatile uint8_t *base = parent->pre();
    ConfigItem *i = find_item(CFG_KICKSID_TYPE);

    uint8_t config[64];
    uint8_t version[32];
    if (i) {
        parent->select_config(base);
        for(int i=0; i<64; i++) {
            config[i] = base[0x1d];
        }
        for (int n = 0; n < 32; n++) { // the version string, as read by detect()
            base[0x1e] = 224 + n;
            version[n] = base[0x1d];
        }
        leave_config_mode(base);
        if (!parent->pico) {
            wait_ms(TEENSY_CONFIG_TIMEOUT_MS);
        }
        i->setValueQuietly(config[CFG_SID1_TYPE] & 3);
        parent->sid2Type = config[CFG_SID2_TYPE];

        parent->u64Build = isU64Build(version, sizeof(version));

        printf("Current SidKick configuration:\n");
        dump_hex_relative(config, 64);
        printf("SidKick version (%s):\n", parent->u64Build ? "U64 build" : "standard build");
        dump_hex_relative(version, 32);
    }
    parent->post();
    wait_ms(5);
}

int SidDeviceSidKick::detect(volatile uint8_t *base)
{
    uint8_t SIDKickVersion[ 32 ] = {0};

    // enter config mode
    base[0x1f] = 0xff;

    // read version string
    for ( int i = 0; i < 32; i++ ) {
        base[0x1e] = 224 + i;
        SIDKickVersion[ i ] = base[0x1d];
    }

    leave_config_mode(base);

    dump_hex_relative(SIDKickVersion, 32);

    const uint8_t pico[] = { 0x53, 0x4b, 0x10, 0x09, 0x03, 0x0f };
    const uint8_t teen[] = { 0x53, 0x49, 0x44, 0x4b, 0x09, 0x03, 0x0b };

    if ( memcmp(SIDKickVersion, pico, 6) == 0 ) {
        printf( "DETECTED SIDKICK PICO.\n" );
        return 1;
    }
    if ( memcmp( SIDKickVersion, teen, 7) == 0) {
        // SIDKick (Teensy-based) detected
        printf( "DETECTED SIDKICK (TEENSY-BASED).\n" );
        wait_ms(TEENSY_CONFIG_TIMEOUT_MS);
        return 2;
    }
    return 0;
}
