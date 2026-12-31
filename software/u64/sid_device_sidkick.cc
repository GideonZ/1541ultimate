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


SidDeviceSidKick::SidDeviceSidKick(int socket, volatile uint8_t *base, int subtype) : SidDevice(socket)
{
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

void SidDeviceSidKick :: SetSidType(int type)
{
    volatile uint8_t *base = pre();
    pre_mode = C64_MODE;
    C64_MODE = MODE_ULTIMAX; // force I/O range on

    base[0x1f] = 0xFF; // enter config mode
    base[0x1e] = 0x00; // choose profile to update
//     base[0x1d] = 0xFC; // update and afterwards leave config mode

    type--; // receive 1 = 6581, 2 = 8580 => map to 0 and 1

    // Set sid#2 to none for now
    if (type) { // 8580
        base[0x1d] = SID_TYPE_8580_BOOST;
    } else {
        base[0x1d] = SID_TYPE_6581;
    }
    base[0x1f] = 0xfd; // leave config mode
    wait_ms(5);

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

    base[0x1f] = 0xFF; // enter config mode
    base[0x1e] = 0x00; // choose profile to update
    base[0x1d] = i->getValue() & 3;
    base[0x1f] = 0xfd; // leave config mode

    wait_ms(5);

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

    base[0x1f] = 0xFF; // enter config mode
    base[0x1e] = CFG_SID2_TYPE; // the configuration byte to update
    base[0x1d] = (type != 1) ? SID_TYPE_8580_BOOST : SID_TYPE_6581; // same as SID1, see SetSidType
    base[0x1f] = 0xfd; // leave config mode
    wait_ms(5);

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
        base[0x1f] = 0xFF; // enter config mode
        base[0x1e] = 0x00; // choose profile to update
        for(int i=0; i<64; i++) {
            config[i] = base[0x1d];
        }
        for (int n = 0; n < 32; n++) { // the version string, as read by detect()
            base[0x1e] = 224 + n;
            version[n] = base[0x1d];
        }
        base[0x1f] = 0xFD; // Leave config mode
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

    // leave config mode
    base[0x1f] = 0xfd;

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
        return 2;
    }
    return 0;
}
