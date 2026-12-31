/*
 * Host test of what the SID chip drivers tell the SID player auto configuration about a
 * dual-SID chip (HasSecondSid), how they set the model of its second SID (SetSecondSidType),
 * and how the SIDKick Pico driver recognizes the firmware for the Ultimate 64 adapter board
 * (isU64Build). The code is cut out of sid_device_sidkick.cc and sid_device_fpgasid.cc as it
 * is (see the Makefile).
 */
#include "sid_device_env.h"

uint8_t C64_MODE;
std::string chip_log;
bool SidDeviceFpgaSid :: FpgaSidConfig :: dukestah;

#include "sid_device_code.inc"

int FpgaSidSettings :: get_value(int id)
{
    return (id == CFG_FPGASID_MODE) ? mode : 0;
}

namespace {

const uint8_t C64_MODE_BEFORE = 0x00; // what the drivers find in C64_MODE and have to restore

// a version string as the SIDKick Pico reports it: "SK", "pico" in screen codes, then ASCII
std::string pico(const char *rest)
{
    return std::string("SK\x10\x09\x03\x0f") + rest;
}

bool u64_build(const std::string &version)
{
    uint8_t b[32];
    memset(b, 0, sizeof(b));
    memcpy(b, version.data(), (version.size() < sizeof(b)) ? version.size() : sizeof(b));
    return isU64Build(b, sizeof(b));
}

std::string set_second_sid(SidDevice &device, void (*set)(SidDevice &, int), int type)
{
    chip_log.clear();
    C64_MODE = C64_MODE_BEFORE;
    set(device, type);
    EXPECT_EQ((int)C64_MODE, (int)C64_MODE_BEFORE);
    return chip_log;
}

void sidkick_set(SidDevice &d, int type) { static_cast<SidDeviceSidKick &>(d).SetSecondSidType(type); }
void fpgasid_set(SidDevice &d, int type) { static_cast<SidDeviceFpgaSid &>(d).SetSecondSidType(type); }

} // namespace

// ==== SIDKick Pico: the firmware build =====================================================

TEST(SidKickVersion, a_u_after_the_slash_is_the_u64_build)
{
    EXPECT_TRUE(u64_build(pico("0.30/UDAC64")));
    EXPECT_TRUE(u64_build(pico("0.31/U")));
}

TEST(SidKickVersion, other_builds_are_the_standard_build)
{
    EXPECT_FALSE(u64_build(pico("0.30/DAC64")));
    EXPECT_FALSE(u64_build(pico("0.30/PWM")));
    EXPECT_FALSE(u64_build(pico("0.30")));            // no slash
    EXPECT_FALSE(u64_build(pico("0.30/DAC64/U")));    // only the first slash counts
    EXPECT_FALSE(u64_build(pico("0.30 UDAC64")));
}

TEST(SidKickVersion, the_slash_is_not_read_beyond_the_string)
{
    std::string v = pico("0.30");
    v.resize(31, ' ');
    v += "/"; // the last byte: no character after it
    EXPECT_FALSE(u64_build(v));
}

// ==== SIDKick Pico: the second SID =========================================================

TEST(SidKickSecondSid, the_standard_build_plays_sid2_for_a_sid_type)
{
    // SID2 type: 0 = 6581, 1 = 8580, 2 = 8580 DigiBoost, 3 = none, 4/5 = Sound Expander (FM)
    const bool expected[6] = { true, true, true, false, false, false };
    SidDeviceSidKick d;
    d.u64Build = false;
    for (int type = 0; type < 6; type++) {
        d.sid2Type = type;
        EXPECT_EQ(d.HasSecondSid(), expected[type]);
    }
}

TEST(SidKickSecondSid, the_u64_build_plays_sid2_unless_it_is_none)
{
    // the U64 build detects the FM sound by its address, so SID2 also plays with type 4 or 5
    const bool expected[6] = { true, true, true, false, true, true };
    SidDeviceSidKick d;
    d.u64Build = true;
    for (int type = 0; type < 6; type++) {
        d.sid2Type = type;
        EXPECT_EQ(d.HasSecondSid(), expected[type]);
    }
}

TEST(SidKickSecondSid, sets_the_model_of_sid2_in_the_configuration)
{
    SidDeviceSidKick d;
    // enter the configuration mode, select SID2 type (byte 8), write the model, leave it
    EXPECT_EQ(set_second_sid(d, sidkick_set, 1), std::string("pre 1f=ff 1e=08 1d=00 1f=fd wait 5 post"));
    EXPECT_EQ(set_second_sid(d, sidkick_set, 2), std::string("pre 1f=ff 1e=08 1d=02 1f=fd wait 5 post"));
    EXPECT_EQ(set_second_sid(d, sidkick_set, 3), std::string("pre 1f=ff 1e=08 1d=02 1f=fd wait 5 post"));
}

// ==== FPGASID ==============================================================================

TEST(FpgaSidSecondSid, plays_a_second_sid_in_stereo_mode)
{
    SidDeviceFpgaSid d;
    SidDeviceFpgaSid :: FpgaSidConfig :: dukestah = false;
    d.storage.settings.mode = 1;
    EXPECT_TRUE(d.HasSecondSid());
    d.storage.settings.mode = 0;
    EXPECT_FALSE(d.HasSecondSid());
}

TEST(FpgaSidSecondSid, not_with_the_dukestah_adapter)
{
    // the adapter puts the two SIDs in the two sockets, not behind the extra address pin
    SidDeviceFpgaSid d;
    SidDeviceFpgaSid :: FpgaSidConfig :: dukestah = true;
    d.storage.settings.mode = 1;
    EXPECT_FALSE(d.HasSecondSid());
    SidDeviceFpgaSid :: FpgaSidConfig :: dukestah = false;
}

TEST(FpgaSidSecondSid, sets_the_model_of_sid2_in_its_configuration_mode)
{
    SidDeviceFpgaSid d;
    // the swap mode $82/$65 configures SID2 ($80/$65 is SID1), then register 31 as for SID1
    EXPECT_EQ(set_second_sid(d, fpgasid_set, 1), std::string("pre 19=82 1a=65 1f=40 19=00 1a=00 post"));
    EXPECT_EQ(set_second_sid(d, fpgasid_set, 2), std::string("pre 19=82 1a=65 1f=ff 19=00 1a=00 post"));
}
