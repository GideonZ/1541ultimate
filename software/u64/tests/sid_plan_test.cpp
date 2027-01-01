/*
 * Host test of the SID player auto configuration of the Ultimate 64 (u64_config.cc), cut out
 * as it is (see the Makefile).
 *
 * The rules of the mapping (planSidMapping):
 * - the UltiSIDs are only used when "Allow Autoconfig uses UltiSid" is Yes (or the user
 *   chose them for the tune); without them the sockets play the tune, whatever their model
 * - a SID chip in a socket with the requested model comes first; a smart replacement chip,
 *   which is set to the model, is preferred to an UltiSID; without a match, an UltiSID that is
 *   set to the model
 * - a dual-SID chip plays both SIDs of an address pair, or one SID when there is no pair
 * - the SIDs the sockets can't play go to the UltiSIDs, up to 4 each with the range split
 * - the panning of a SID file format V5 tune decides between mappings that are otherwise equal
 */
#include "sid_plan_env.h"

uint8_t mixer_regs[20];
uint8_t speaker_regs[20];
uint8_t C64_SID1_BASE_BAK, C64_SID1_MASK_BAK, C64_SID2_BASE_BAK, C64_SID2_MASK_BAK;
uint8_t C64_EMUSID1_BASE_BAK, C64_EMUSID1_MASK_BAK, C64_EMUSID2_BASE_BAK, C64_EMUSID2_MASK_BAK;
uint8_t C64_SID1_BASE, C64_SID1_MASK, C64_SID2_BASE, C64_SID2_MASK;
uint8_t C64_EMUSID1_BASE, C64_EMUSID1_MASK, C64_EMUSID2_BASE, C64_EMUSID2_MASK;
uint8_t C64_EMUSID_SPLIT, C64_EMUSID_SPLIT_BAK, C64_SID1_EN_BAK, C64_SID2_EN_BAK;
uint8_t C64_STEREO_ADDRSEL_BAK;
const char *en_dis[] = { "Disabled", "Enabled" };

#include "sid_plan_code.inc"

#include <vector>

namespace {

const uint8_t L = SID_PAN_LEFT, C = SID_PAN_CENTER, R = SID_PAN_RIGHT, N = SID_PAN_NONE;

t_sid_definition sid(uint8_t address, uint8_t type = 3, uint8_t panning = SID_PAN_NONE)
{
    t_sid_definition s;
    s.baseAddress = address;
    s.sidType = type;
    s.panning = panning;
    return s;
}

// socket types: 0 = no SID, 1 = 6581, 2 = 8580, 3 = either (a smart replacement chip)
t_sid_resources resources(uint8_t socket1, uint8_t socket2, bool ultiSids, uint8_t pair1 = 0, uint8_t pair2 = 0)
{
    t_sid_resources r;
    r.socketType[0] = socket1;
    r.socketType[1] = socket2;
    r.socketPairBit[0] = pair1;
    r.socketPairBit[1] = pair2;
    r.ultiSids = ultiSids;
    return r;
}

struct Plan {
    t_sid_plan p;
    int mapped;
    std::string units; // the unit that plays each SID: S1, S2 (sockets), U1, U2 (UltiSIDs) or -
};

Plan plan(const t_sid_resources &res, const std::vector<t_sid_definition> &req)
{
    static const char *names[SID_UNITS] = { "S1", "S2", "U1", "U2" };
    Plan r;
    r.mapped = planSidMapping(req.size(), req.data(), &res, &r.p);
    planLedMirror(req.size(), req.data(), &res, &r.p);
    for (size_t i = 0; i < req.size(); i++) {
        r.units += i ? " " : "";
        r.units += (r.p.unit[i] < 0) ? "-" : names[r.p.unit[i]];
    }
    return r;
}

std::vector<t_sid_definition> sids(int count, uint8_t first = 0x40, uint8_t step = 0x02, uint8_t type = 3)
{
    std::vector<t_sid_definition> v;
    for (int i = 0; i < count; i++) {
        v.push_back(sid(uint8_t(first + i * step), type));
    }
    return v;
}

} // namespace

// ==== one SID ==============================================================================

TEST(SidPlan, one_sid_plays_on_the_socket_with_its_model)
{
    Plan r = plan(resources(2, 1, false), { sid(0x40, 1) });
    EXPECT_EQ(r.mapped, 1);
    EXPECT_EQ(r.units, std::string("S2"));
    // mirrored over $D400-$D7FF
    EXPECT_EQ((int)r.p.base[1], 0x40);
    EXPECT_EQ((int)r.p.mask[1], 0xC0);
}

TEST(SidPlan, one_sid_of_any_model_plays_on_socket_1)
{
    EXPECT_EQ(plan(resources(1, 2, true), { sid(0x40, 3) }).units, std::string("S1"));
}

TEST(SidPlan, without_ultisids_the_sockets_play_also_another_model)
{
    Plan r = plan(resources(2, 2, false), { sid(0x40, 1) });
    EXPECT_EQ(r.mapped, 1);
    EXPECT_EQ(r.units, std::string("S1"));
}

TEST(SidPlan, an_ultisid_with_the_model_comes_before_a_socket_without_it)
{
    Plan r = plan(resources(2, 2, true), { sid(0x40, 1) });
    EXPECT_EQ(r.units, std::string("U1"));
    EXPECT_EQ((int)r.p.sidType[2], 1);
}

TEST(SidPlan, a_smart_chip_comes_before_an_ultisid)
{
    EXPECT_EQ(plan(resources(3, 0, true), { sid(0x40, 1) }).units, std::string("S1"));
}

TEST(SidPlan, nothing_plays_without_sockets_and_ultisids)
{
    Plan r = plan(resources(0, 0, false), { sid(0x40, 2) });
    EXPECT_EQ(r.mapped, 0);
    EXPECT_EQ(r.units, std::string("-"));
}

// ==== more SIDs ============================================================================

TEST(SidPlan, two_sids_play_on_two_smart_chips_not_on_the_ultisids)
{
    EXPECT_EQ(plan(resources(3, 3, true), { sid(0x40, 2), sid(0x42, 2) }).units, std::string("S1 S2"));
}

TEST(SidPlan, a_dual_sid_chip_plays_both_sids_of_a_pair)
{
    Plan r = plan(resources(3, 0, true, 0x02), { sid(0x40, 2), sid(0x42, 2) });
    EXPECT_EQ(r.units, std::string("S1 S1"));
    EXPECT_EQ((int)r.p.base[0], 0x40);
    EXPECT_EQ((int)r.p.mask[0], 0xFC);
    EXPECT_FALSE(r.p.used[2]);
    EXPECT_FALSE(r.p.used[3]);
}

TEST(SidPlan, a_dual_sid_chip_plays_both_sids_also_next_to_another_chip)
{
    EXPECT_EQ(plan(resources(3, 3, true, 0x02), sids(2, 0x40, 0x02, 2)).units, std::string("S1 S1"));
}

TEST(SidPlan, the_lower_sids_play_when_not_all_can)
{
    // SID 2 has the model of the socket, but SID 1 comes first
    Plan r = plan(resources(1, 0, false), { sid(0x40, 2), sid(0x42, 1) });
    EXPECT_EQ(r.mapped, 1);
    EXPECT_EQ(r.units, std::string("S1 -"));
}

TEST(SidPlan, a_dual_sid_chip_plays_one_sid_without_a_pair)
{
    Plan r = plan(resources(3, 3, true, 0x02, 0x02), { sid(0x40, 2), sid(0x44, 2), sid(0x48, 2) });
    EXPECT_EQ(r.units, std::string("S1 S2 U1"));
    EXPECT_EQ((int)r.p.mask[0], 0xFE);
    EXPECT_EQ((int)r.p.mask[1], 0xFE);
}

TEST(SidPlan, two_dual_sid_chips_play_four_sids)
{
    Plan r = plan(resources(3, 3, true, 0x02, 0x02), sids(4));
    EXPECT_EQ(r.mapped, 4);
    EXPECT_EQ(r.units, std::string("S1 S1 S2 S2"));
}

TEST(SidPlan, the_ultisids_play_what_the_sockets_cannot)
{
    EXPECT_EQ(plan(resources(2, 2, true), sids(3, 0x40, 0x02, 2)).units, std::string("S1 S2 U1"));
}

TEST(SidPlan, without_ultisids_two_of_three_sids_play)
{
    Plan r = plan(resources(2, 2, false), sids(3));
    EXPECT_EQ(r.mapped, 2);
    EXPECT_EQ(r.units, std::string("S1 S2 -"));
}

TEST(SidPlan, the_range_split_gives_eight_ultisids)
{
    Plan r = plan(resources(0, 0, true), sids(8));
    EXPECT_EQ(r.mapped, 8);
    EXPECT_EQ(r.units, std::string("U1 U1 U1 U1 U2 U2 U2 U2"));
    EXPECT_EQ((int)r.p.splitMode, 5); // 1/4 (A5,A6)
    EXPECT_EQ((int)r.p.base[2], 0x40);
    EXPECT_EQ((int)r.p.base[3], 0x48);
    EXPECT_EQ((int)r.p.mask[2], 0xF8);
}

TEST(SidPlan, at_most_twelve_sids_play)
{
    Plan r = plan(resources(3, 3, true, 0x02, 0x02), sids(15));
    EXPECT_EQ(r.mapped, 12);
}

TEST(SidPlan, each_ultisid_gets_the_model_most_of_its_sids_need)
{
    uint8_t type;
    std::vector<t_sid_definition> req = { sid(0x40, 1), sid(0x42, 1), sid(0x44, 2) };
    EXPECT_EQ(getUltiSidType(3, req.data(), SID_BIT(0) | SID_BIT(1) | SID_BIT(2), &type), 2);
    EXPECT_EQ((int)type, 1);
    // a tie: the model of the first SID that needs one
    req = { sid(0x40, 3), sid(0x42, 2), sid(0x44, 1) };
    EXPECT_EQ(getUltiSidType(3, req.data(), SID_BIT(0) | SID_BIT(1) | SID_BIT(2), &type), 2);
    EXPECT_EQ((int)type, 2);
    // no model needed: the UltiSID keeps its settings
    req = { sid(0x40, 3), sid(0x42, 3) };
    EXPECT_EQ(getUltiSidType(2, req.data(), SID_BIT(0) | SID_BIT(1), &type), 2);
    EXPECT_EQ((int)type, 3);
}

TEST(SidPlan, the_v5_panning_chooses_the_range_split)
{
    // SIDs 1 and 3 at the left, 2 and 4 at the right: split at A6, so each UltiSID plays one side
    std::vector<t_sid_definition> req = { sid(0x40, 3, L), sid(0x42, 3, R), sid(0x44, 3, L), sid(0x46, 3, R) };
    Plan r = plan(resources(0, 0, true), req);
    EXPECT_EQ(r.units, std::string("U1 U2 U1 U2"));
    EXPECT_EQ((int)r.p.splitMode, 2); // 1/2 (A6)

    // without a panning, the lower UltiSID plays the lower SIDs
    r = plan(resources(0, 0, true), sids(4));
    EXPECT_EQ(r.units, std::string("U1 U1 U2 U2"));
    EXPECT_EQ((int)r.p.splitMode, 1); // 1/2 (A5)
}

TEST(SidPlan, maps_nothing_for_no_sids)
{
    Plan r = plan(resources(2, 2, true), {});
    EXPECT_EQ(r.mapped, 0);
}

// ==== the UltiSIDs follow the sockets for the case LEDs ====================================

TEST(SidLedMirror, an_ultisid_follows_the_socket_of_sid_1)
{
    Plan r = plan(resources(2, 1, false), { sid(0x40, 1) });
    EXPECT_TRUE(r.p.ledMirror[2]);
    EXPECT_FALSE(r.p.ledMirror[3]);
    EXPECT_FALSE(r.p.used[2]);
    EXPECT_EQ((int)r.p.base[2], 0x40);
    EXPECT_EQ((int)r.p.mask[2], 0xC0);
}

TEST(SidLedMirror, ultisid_1_follows_sid_1_and_ultisid_2_the_other_socket)
{
    Plan r = plan(resources(2, 1, false), { sid(0x40, 1), sid(0x42, 2) }); // SID 1 on socket 2
    EXPECT_EQ(r.units, std::string("S2 S1"));
    EXPECT_TRUE(r.p.ledMirror[2] && r.p.ledMirror[3]);
    EXPECT_EQ((int)r.p.base[2], 0x40);
    EXPECT_EQ((int)r.p.base[3], 0x42);
    EXPECT_EQ((int)r.p.splitMode, 0);
}

TEST(SidLedMirror, a_dual_sid_chip_is_followed_with_the_range_split)
{
    Plan r = plan(resources(3, 0, false, 0x02), { sid(0x40), sid(0x42) });
    EXPECT_TRUE(r.p.ledMirror[2]);
    EXPECT_EQ((int)r.p.splitMode, 1); // 1/2 (A5), the first SID on A and the second on B
    EXPECT_EQ((int)r.p.base[2], 0x40);
    EXPECT_EQ((int)r.p.mask[2], 0xFC);
}

TEST(SidLedMirror, without_a_split_mode_for_the_pin_only_the_first_sid_is_followed)
{
    Plan r = plan(resources(3, 0, false, 0x20), { sid(0x40), sid(0x60) }); // A9
    EXPECT_EQ(r.units, std::string("S1 S1"));
    EXPECT_TRUE(r.p.ledMirror[2]);
    EXPECT_EQ((int)r.p.splitMode, 0);
    EXPECT_EQ((int)r.p.base[2], 0x40);
    EXPECT_EQ((int)r.p.mask[2], 0xFE);
}

TEST(SidLedMirror, not_when_the_ultisids_play)
{
    Plan r = plan(resources(2, 2, true), sids(3, 0x40, 0x02, 2));
    EXPECT_FALSE(r.p.ledMirror[2] || r.p.ledMirror[3]);
}

// ==== the mixer ============================================================================

namespace {

ConfigStore player_settings, mixer_settings, socket_settings, ultisid_settings, address_settings;

U64Config &config()
{
    static U64Config c;
    u64_configurator = &c;
    c.cfg = &player_settings;
    c.mixercfg.cfg = &mixer_settings;
    c.sockets.cfg = &socket_settings;
    c.ultisids.cfg = &ultisid_settings;
    c.sidaddressing.cfg = &address_settings;
    return c;
}

const int VOLUME_0DB = 24; // volume_ctrl[24] = $80
const int VOLUME = 0x80;   // with the master volume at 0 dB as well

// opens the mixer for a tune: per SID the unit that plays it
void mix(const std::vector<int> &units, const std::vector<uint8_t> &panning = {}, uint8_t fmSockets = 0)
{
    mixer_settings.clear();
    mixer_settings.set(CFG_MIXER_MASTER_VOL, VOLUME_0DB);
    mixer_settings.set(CFG_MIXER0_VOL, VOLUME_0DB);
    mixer_settings.set(CFG_MIXER1_VOL, VOLUME_0DB);
    mixer_settings.set(CFG_MIXER2_VOL, VOLUME_0DB);
    mixer_settings.set(CFG_MIXER3_VOL, VOLUME_0DB);
    memset(mixer_regs, 0xEE, sizeof(mixer_regs));
    U64Config &c = config();
    c.tuneMixer.count = units.size();
    for (size_t i = 0; i < units.size(); i++) {
        c.tuneMixer.unit[i] = units[i];
        c.tuneMixer.requested[i] = sid(uint8_t(0x40 + 2 * i), 3, (i < panning.size()) ? panning[i] : N);
    }
    c.tuneMixer.fmSockets = fmSockets;
    c.applyTuneMixer();
}

// the left and right level of a unit: 0 = socket 1, 1 = socket 2, 2 = UltiSID 1, 3 = UltiSID 2
std::string levels(int unit)
{
    static const int channel[SID_UNITS] = { 4, 6, 0, 2 };
    char b[16];
    snprintf(b, sizeof(b), "%d/%d", mixer_regs[channel[unit]], mixer_regs[channel[unit] + 1]);
    return b;
}

std::string pan(int setting) // the levels of a pan setting, index in pannings
{
    char b[16];
    snprintf(b, sizeof(b), "%d/%d", (pan_ctrl[10 - setting] * VOLUME) >> 8, (pan_ctrl[setting] * VOLUME) >> 8);
    return b;
}

const std::string CLOSED = "0/0";

} // namespace

TEST(SidMixer, one_unit_plays_at_the_center)
{
    mix({ 0 });
    EXPECT_EQ(levels(0), pan(5));
    EXPECT_EQ(levels(1), CLOSED);
    EXPECT_EQ(levels(2), CLOSED);
    EXPECT_EQ(levels(3), CLOSED);
}

TEST(SidMixer, two_units_play_left_and_right_in_the_order_of_their_sids)
{
    mix({ 2, 0 });
    EXPECT_EQ(levels(2), pan(3)); // Left 2: SID 1
    EXPECT_EQ(levels(0), pan(7)); // Right 2
    EXPECT_EQ(levels(1), CLOSED);
}

TEST(SidMixer, a_unit_with_more_sids_has_one_channel)
{
    mix({ 0, 0, 1, -1 });
    EXPECT_EQ(levels(0), pan(3));
    EXPECT_EQ(levels(1), pan(7));
    EXPECT_EQ(levels(2), CLOSED);
}

TEST(SidMixer, three_units_play_center_left_and_right)
{
    mix({ 0, 1, 2 });
    EXPECT_EQ(levels(0), pan(5));
    EXPECT_EQ(levels(1), pan(2));
    EXPECT_EQ(levels(2), pan(8));
}

TEST(SidMixer, follows_the_v5_panning)
{
    mix({ 0, 1, 2, 3 }, { R, C, L, L });
    EXPECT_EQ(levels(0), pan(PAN_V5_RIGHT));
    EXPECT_EQ(levels(1), pan(PAN_V5_CENTER));
    EXPECT_EQ(levels(2), pan(PAN_V5_LEFT));
    EXPECT_EQ(levels(3), pan(PAN_V5_LEFT));
}

TEST(SidMixer, a_unit_with_sids_at_both_sides_plays_at_the_center)
{
    mix({ 2, 2, 3, 3 }, { L, R, L, L });
    EXPECT_EQ(levels(2), pan(PAN_V5_CENTER));
    EXPECT_EQ(levels(3), pan(PAN_V5_LEFT));
}

TEST(SidMixer, opens_the_fm_opl_socket_at_the_center)
{
    mix({ 2 }, {}, 0x02);
    EXPECT_EQ(levels(2), pan(5));
    EXPECT_EQ(levels(1), pan(5));
    EXPECT_EQ(levels(0), CLOSED);
}

TEST(SidMixer, an_fm_opl_socket_that_plays_sids_keeps_its_panning)
{
    mix({ 2, 1 }, {}, 0x02);
    EXPECT_EQ(levels(2), pan(3));
    EXPECT_EQ(levels(1), pan(7));
}

// ==== the FM OPL chip ======================================================================

namespace {

int offset_of(uint8_t address) // the setting of a SID address, index in u64_sid_offsets
{
    for (size_t i = 0; i < sizeof(u64_sid_offsets); i++) {
        if (u64_sid_offsets[i] == address) {
            return i;
        }
    }
    return -1;
}

void addresses(uint8_t socket1, uint8_t socket2, int stereoDiff = 0)
{
    address_settings.clear();
    address_settings.set(CFG_SID1_ADDRESS, (socket1 == UNMAPPED_BASE) ? 0 : offset_of(socket1));
    address_settings.set(CFG_SID2_ADDRESS, (socket2 == UNMAPPED_BASE) ? 0 : offset_of(socket2));
    address_settings.set(CFG_STEREO_DIFF, stereoDiff);
}

} // namespace

TEST(SidFmOpl, the_socket_at_df40_plays_the_fm_opl_chip)
{
    addresses(0x40, 0xF4);
    EXPECT_FALSE(config().IsFmSocket(0));
    EXPECT_TRUE(config().IsFmSocket(1));
    EXPECT_FALSE(config().IsFmSocket(2));
}

TEST(SidFmOpl, also_when_the_extra_address_pin_splits_the_socket)
{
    addresses(0x40, 0xF4, 1); // A5
    EXPECT_TRUE(config().IsFmSocket(1));
    addresses(0x40, 0xF0, 2); // $DF00 with A6: $DF00 and $DF40
    EXPECT_TRUE(config().IsFmSocket(1));
}

TEST(SidFmOpl, not_at_another_address)
{
    addresses(UNMAPPED_BASE, 0xF6);
    EXPECT_FALSE(config().IsFmSocket(0));
    EXPECT_FALSE(config().IsFmSocket(1));
    addresses(0x40, 0xF0); // $DF00 without a split
    EXPECT_FALSE(config().IsFmSocket(1));
}

TEST(SidFmOpl, the_mixer_mutes_the_fm_opl_chip_during_a_pause)
{
    addresses(0x40, 0xF4);
    EXPECT_EQ((int)config().SidPauseMode(true), SID_PAUSE_MIXER | SID_PAUSE_FM);
    EXPECT_EQ((int)config().SidPauseMode(false), SID_PAUSE_MIXER);
    addresses(0x40, 0x42);
    EXPECT_EQ((int)config().SidPauseMode(true), SID_PAUSE_MIXER);
}

namespace {
// "Pause Mutes Via" on Sound Chips, for the SID TAP output, with the tune that the
// auto configuration put on these units
void sound_chips_mute(std::initializer_list<int> units)
{
    player_settings.set(CFG_PAUSE_MUTE, 1);
    U64Config &c = config();
    c.tuneMixer.active = true;
    c.tuneMixer.count = 0;
    for (int u : units) {
        c.tuneMixer.unit[c.tuneMixer.count++] = u;
    }
}
} // namespace

TEST(SidFmOpl, sound_chips_the_player_mutes_a_tune_on_a_socket)
{
    addresses(0x40, 0xF4); // the FM OPL chip on socket 2
    sound_chips_mute({ 2, 0 });
    EXPECT_EQ((int)config().SidPauseMode(true), 0);
    EXPECT_EQ((int)config().SidPauseMode(false), 0);
    sound_chips_mute({ -1, 1 });
    EXPECT_EQ((int)config().SidPauseMode(false), 0);
    player_settings.set(CFG_PAUSE_MUTE, 0);
    config().tuneMixer.active = false;
}

TEST(SidFmOpl, sound_chips_the_mixer_mutes_a_tune_on_the_ultisids_without_fm)
{
    addresses(0x40, 0x42); // no FM OPL chip on a socket
    sound_chips_mute({ 2, 3, -1 });
    EXPECT_EQ((int)config().SidPauseMode(false), SID_PAUSE_MIXER);
    player_settings.set(CFG_PAUSE_MUTE, 0);
    config().tuneMixer.active = false;
}

TEST(SidFmOpl, sound_chips_the_player_mutes_a_tune_with_fm_also_on_the_ultisids)
{
    // the FM OPL chip may be a cartridge with its own audio output, e.g. an FM-YAM
    addresses(0x40, 0x42);
    sound_chips_mute({ 2, 3 });
    EXPECT_EQ((int)config().SidPauseMode(true), 0);
    addresses(0x40, 0xF4);
    EXPECT_EQ((int)config().SidPauseMode(true), 0);
    player_settings.set(CFG_PAUSE_MUTE, 0);
    config().tuneMixer.active = false;
}

TEST(SidFmOpl, sound_chips_without_the_auto_configuration_an_enabled_socket_may_play)
{
    sound_chips_mute({});
    config().tuneMixer.active = false;
    C64_SID1_EN_BAK = 0;
    C64_SID2_EN_BAK = 1;
    EXPECT_EQ((int)config().SidPauseMode(false), 0);
    C64_SID2_EN_BAK = 0;
    EXPECT_EQ((int)config().SidPauseMode(false), SID_PAUSE_MIXER);
    EXPECT_EQ((int)config().SidPauseMode(true), 0);
    player_settings.set(CFG_PAUSE_MUTE, 0);
}

// ==== the names of the SID chips ===========================================================

namespace {

void decode(int unit, uint8_t base, uint8_t mask)
{
    uint8_t *b[SID_UNITS] = { &C64_SID1_BASE_BAK, &C64_SID2_BASE_BAK, &C64_EMUSID1_BASE_BAK, &C64_EMUSID2_BASE_BAK };
    uint8_t *m[SID_UNITS] = { &C64_SID1_MASK_BAK, &C64_SID2_MASK_BAK, &C64_EMUSID1_MASK_BAK, &C64_EMUSID2_MASK_BAK };
    *b[unit] = base;
    *m[unit] = mask;
}

void no_chips()
{
    for (int u = 0; u < SID_UNITS; u++) {
        decode(u, UNMAPPED_BASE, UNMAPPED_MASK);
    }
    socket_settings.clear();
    ultisid_settings.clear();
    U64Config &c = config();
    memset(c.autoSocketModel, 0, sizeof(c.autoSocketModel));
    memset(c.autoUltiSidModel, 0, sizeof(c.autoUltiSidModel));
    memset(c.autoLedMirror, 0, sizeof(c.autoLedMirror));
    c.units.second[0] = c.units.second[1] = false;
    C64_STEREO_ADDRSEL_BAK = 1; // A5: the second SID of a dual-SID chip is at +$20
}

void socket(int s, uint8_t type, bool enabled = true)
{
    socket_settings.set(s ? CFG_SID2_TYPE : CFG_SID1_TYPE, type);
    socket_settings.set(s ? CFG_SOCKET2_ENABLE : CFG_SOCKET1_ENABLE, enabled);
}

std::string names(const std::vector<uint8_t> &addresses)
{
    std::vector<t_sid_definition> req;
    for (size_t i = 0; i < addresses.size(); i++) {
        req.push_back(sid(addresses[i]));
    }
    char n[MAX_REQUESTED_SIDS][SID_CHIP_NAME_LENGTH + 1];
    config().SidChipNames(req.size(), req.data(), n);
    std::string s;
    for (size_t i = 0; i < req.size(); i++) {
        s += (i ? ", " : "");
        s += n[i];
    }
    return s;
}

} // namespace

TEST(SidChipNames, name_the_chip_and_its_model)
{
    no_chips();
    socket(0, SID_TYPE_6581);
    decode(0, 0x40, 0xFE);
    decode(2, 0x42, 0xFE);
    ultisid_settings.set(CFG_EMUSID1_WAVES, 1);
    EXPECT_EQ(names({ 0x40, 0x42, 0x44 }), std::string("MOS 6581, ULTISID 8580, NONE"));
}

TEST(SidChipNames, the_model_of_a_replacement_chip_is_known_when_the_configuration_set_it)
{
    no_chips();
    socket(0, SID_TYPE_ARMSID);
    socket(1, SID_TYPE_SIDKICK_PICO);
    decode(0, 0x40, 0xFE);
    decode(1, 0x42, 0xFE);
    config().autoSocketModel[0][0] = 2;
    EXPECT_EQ(names({ 0x40, 0x42 }), std::string("ARMSID 8580, SKPICO ????"));
}

TEST(SidChipNames, the_second_sid_of_a_dual_sid_chip_has_its_own_model)
{
    no_chips();
    socket(0, SID_TYPE_FPGASID);
    decode(0, 0x40, 0xFC);
    config().units.second[0] = true;
    config().autoSocketModel[0][0] = 1;
    config().autoSocketModel[0][1] = 2;
    EXPECT_EQ(names({ 0x40, 0x42 }), std::string("FPGASID 6581, FPGASID 8580"));
}

TEST(SidChipNames, the_second_sid_of_an_arm2sid_has_the_model_of_the_first)
{
    no_chips();
    socket(0, SID_TYPE_ARM2SID);
    decode(0, 0x40, 0xFC);
    config().units.second[0] = true;
    config().autoSocketModel[0][0] = 2;
    EXPECT_EQ(names({ 0x40, 0x42 }), std::string("ARM2SID 8580, ARM2SID 8580"));
}

TEST(SidChipNames, a_socket_comes_before_an_ultisid_at_the_same_address)
{
    no_chips();
    socket(0, SID_TYPE_8580);
    decode(0, 0x40, 0xFE);
    decode(2, 0x40, 0xFE);
    EXPECT_EQ(names({ 0x40 }), std::string("MOS 8580"));
    socket(0, SID_TYPE_8580, false); // disabled
    EXPECT_EQ(names({ 0x40 }), std::string("ULTISID 6581"));
    socket(0, SID_TYPE_NONE);
    config().autoUltiSidModel[0] = 2; // set by the configuration, over the settings
    EXPECT_EQ(names({ 0x40 }), std::string("ULTISID 8580"));
}

TEST(SidChipNames, a_muted_ultisid_that_follows_a_socket_plays_nothing)
{
    no_chips();
    decode(2, 0x40, 0xFE);
    config().autoLedMirror[0] = true;
    EXPECT_EQ(names({ 0x40 }), std::string("NONE"));
}

// ==== applying the plan: the registers, the models and the mixer ===========================

namespace {

uint8_t *const base_regs[SID_UNITS] = { &C64_SID1_BASE, &C64_SID2_BASE, &C64_EMUSID1_BASE, &C64_EMUSID2_BASE };
uint8_t *const mask_regs[SID_UNITS] = { &C64_SID1_MASK, &C64_SID2_MASK, &C64_EMUSID1_MASK, &C64_EMUSID2_MASK };
uint8_t *const base_baks[SID_UNITS] = { &C64_SID1_BASE_BAK, &C64_SID2_BASE_BAK, &C64_EMUSID1_BASE_BAK, &C64_EMUSID2_BASE_BAK };
uint8_t *const mask_baks[SID_UNITS] = { &C64_SID1_MASK_BAK, &C64_SID2_MASK_BAK, &C64_EMUSID1_MASK_BAK, &C64_EMUSID2_MASK_BAK };

// The machine as the SID player finds it: the SID chips in the sockets as their drivers report
// them, "Allow Autoconfig uses UltiSid", every unit at $D400 as the user set it, no tune, the
// SID channels of the mixer at 0 dB in the center, and another channel (4), the drives (6 and 7)
// and the tape (8 and 9) at 0 dB in the center.
void machine(uint8_t socket1, uint8_t socket2, bool ultiSids, bool autoConfig = true)
{
    no_chips();
    U64Config &c = config();
    player_settings.clear();
    player_settings.set(CFG_PLAYER_AUTOCONFIG, autoConfig);
    c.units.type[0] = socket1;
    c.units.type[1] = socket2;
    c.units.type[2] = ultiSids;
    for (int s = 0; s < 2; s++) {
        c.units.setType[s] = c.units.setSecondType[s] = c.units.setUltiSidType[s] = -1;
    }
    c.units.mixerUpdates = 0;
    for (int u = 0; u < SID_UNITS; u++) {
        *base_regs[u] = *base_baks[u] = 0x40;
        *mask_regs[u] = *mask_baks[u] = 0xFE;
    }
    C64_EMUSID_SPLIT = C64_EMUSID_SPLIT_BAK = 0;
    addresses(0x40, 0x40);
    c.tuneMixer.active = false;
    u64_sids_muted = false;
    u64_tune_paused = false;
    u64_tune_state = SID_TUNE_STOPPED;
    mixer_settings.clear();
    mixer_settings.set(CFG_MIXER_MASTER_VOL, VOLUME_0DB);
    for (int i = 0; i < 10; i++) {
        if (i != 5) { // the SID channels, channel 4, the drives (6 and 7) and the tape (8 and 9)
            mixer_settings.set(CFG_MIXER0_VOL + i, VOLUME_0DB);
            mixer_settings.set(CFG_MIXER0_PAN + i, 5);
        }
    }
    memset(mixer_regs, 0xEE, sizeof(mixer_regs));
}

bool play(std::vector<t_sid_definition> req, bool forceUltiSids = false, bool fmOpl = false)
{
    return config().SidAutoConfig(req.size(), req.data(), forceUltiSids, fmOpl);
}

// the address decoding of a unit, as base/mask, from the registers and their copies
std::string decoding(int unit)
{
    char b[24];
    if ((*base_regs[unit] != *base_baks[unit]) || (*mask_regs[unit] != *mask_baks[unit])) {
        snprintf(b, sizeof(b), "%02X/%02X but %02X/%02X", *base_regs[unit], *mask_regs[unit], *base_baks[unit], *mask_baks[unit]);
    } else {
        snprintf(b, sizeof(b), "%02X/%02X", *base_regs[unit], *mask_regs[unit]);
    }
    return b;
}

std::string unmapped()
{
    char b[8];
    snprintf(b, sizeof(b), "%02X/%02X", UNMAPPED_BASE, UNMAPPED_MASK);
    return b;
}

} // namespace

TEST(SidAutoConfig, disabled_leaves_the_mapping_of_the_user)
{
    machine(1, 2, true, false);
    config().autoSocketModel[0][0] = 2; // of the previous tune
    EXPECT_TRUE(play({ sid(0x40, 1), sid(0x50, 2) }));
    for (int u = 0; u < SID_UNITS; u++) {
        EXPECT_EQ(decoding(u), std::string("40/FE"));
    }
    EXPECT_EQ((int)config().autoSocketModel[0][0], 0);
    EXPECT_FALSE(config().tuneMixer.active);
    EXPECT_EQ((int)mixer_regs[0], 0xEE); // the mixer is left alone
    EXPECT_EQ(config().units.setType[0], -1);
}

TEST(SidAutoConfig, maps_the_sid_on_the_socket_with_its_model_and_unmaps_the_rest)
{
    machine(2, 1, true);
    EXPECT_TRUE(play({ sid(0x40, 1) }));
    EXPECT_EQ(decoding(1), std::string("40/C0")); // mirrored over $D400-$D7FF
    EXPECT_EQ(decoding(0), unmapped());
    EXPECT_EQ(decoding(2), std::string("40/C0")); // follows socket 2 for the case LEDs
    EXPECT_TRUE(config().autoLedMirror[0]);
    EXPECT_EQ(decoding(3), unmapped());
    EXPECT_TRUE(config().tuneMixer.active);
    EXPECT_EQ(levels(1), pan(5));
    EXPECT_EQ(levels(0), CLOSED);
    EXPECT_EQ(levels(2), CLOSED);
    EXPECT_EQ(levels(3), CLOSED);
}

TEST(SidAutoConfig, the_registers_follow_the_plan)
{
    struct Case { uint8_t s1, s2; bool ultiSids; bool dual; std::vector<t_sid_definition> req; };
    const Case cases[] = {
        { 1, 2, false, false, { sid(0x40, 2), sid(0x42, 1) } },
        { 3, 0, true, true, { sid(0x40, 2), sid(0x42, 2) } },
        { 0, 0, true, false, sids(3) },
        { 2, 2, true, false, sids(5, 0x40, 0x02, 2) },
        { 1, 0, true, false, sids(8, 0x40, 0x10, 1) },
        { 3, 3, true, false, sids(10) },
    };
    for (const Case &k : cases) {
        machine(k.s1, k.s2, k.ultiSids);
        config().units.second[0] = k.dual;
        std::vector<t_sid_definition> req = k.req;
        t_sid_plan p;
        int mapped = config().planSids(req.size(), req.data(), &p, false);
        EXPECT_EQ(play(req), mapped == (int)req.size());
        for (int u = 0; u < SID_UNITS; u++) {
            char b[8];
            snprintf(b, sizeof(b), "%02X/%02X", p.base[u], p.mask[u]);
            EXPECT_EQ(decoding(u), (p.used[u] || p.ledMirror[u]) ? std::string(b) : unmapped());
        }
        EXPECT_EQ((int)C64_EMUSID_SPLIT, (int)p.splitMode);
        EXPECT_EQ((int)C64_EMUSID_SPLIT_BAK, (int)p.splitMode);
        for (size_t i = 0; i < req.size(); i++) {
            EXPECT_EQ((int)config().tuneMixer.unit[i], (int)p.unit[i]);
        }
        EXPECT_EQ((int)config().autoLedMirror[0], (int)p.ledMirror[2]);
        EXPECT_EQ((int)config().autoLedMirror[1], (int)p.ledMirror[3]);
    }
}

TEST(SidAutoConfig, sets_a_smart_chip_to_the_model_of_its_sid)
{
    machine(3, 0, false);
    socket(0, SID_TYPE_FPGASID);
    EXPECT_TRUE(play({ sid(0x40, 1) }));
    EXPECT_EQ(config().units.setType[0], 1);
    EXPECT_EQ((int)config().autoSocketModel[0][0], 1);

    machine(3, 0, false);
    socket(0, SID_TYPE_FPGASID);
    EXPECT_TRUE(play({ sid(0x40, 3) })); // either model
    EXPECT_EQ(config().units.setType[0], 3);
    EXPECT_EQ((int)config().autoSocketModel[0][0], 2); // which sets the chip to 8580
}

TEST(SidAutoConfig, a_real_chip_is_not_set_to_a_model)
{
    machine(1, 0, false);
    socket(0, SID_TYPE_6581);
    EXPECT_TRUE(play({ sid(0x40, 2) }));
    EXPECT_EQ(config().units.setType[0], -1);
    EXPECT_EQ((int)config().autoSocketModel[0][0], 0);
}

TEST(SidAutoConfig, sets_both_sids_of_a_dual_sid_chip)
{
    machine(3, 0, false);
    socket(0, SID_TYPE_FPGASID);
    config().units.second[0] = true;
    EXPECT_TRUE(play({ sid(0x40, 1), sid(0x42, 2) }));
    EXPECT_EQ(decoding(0), std::string("40/FC"));
    EXPECT_EQ(config().units.setType[0], 1);
    EXPECT_EQ(config().units.setSecondType[0], 2);
    EXPECT_EQ((int)config().autoSocketModel[0][0], 1);
    EXPECT_EQ((int)config().autoSocketModel[0][1], 2);
}

TEST(SidAutoConfig, the_second_sid_of_an_arm2sid_keeps_an_unknown_model)
{
    machine(3, 0, false);
    socket(0, SID_TYPE_ARM2SID);
    config().units.second[0] = true;
    EXPECT_TRUE(play({ sid(0x40, 1), sid(0x42, 2) }));
    EXPECT_EQ(config().units.setSecondType[0], 2);
    EXPECT_EQ((int)config().autoSocketModel[0][1], 0); // the model of its second SID can't be set
}

TEST(SidAutoConfig, sets_each_ultisid_to_the_model_of_its_sids)
{
    machine(0, 0, true);
    EXPECT_TRUE(play({ sid(0x40, 1), sid(0x50, 2) }));
    EXPECT_EQ(config().units.setUltiSidType[0], 1);
    EXPECT_EQ(config().units.setUltiSidType[1], 2);
    EXPECT_EQ((int)config().autoUltiSidModel[0], 1);
    EXPECT_EQ((int)config().autoUltiSidModel[1], 2);
}

TEST(SidAutoConfig, an_ultisid_for_either_model_keeps_an_unknown_model)
{
    machine(0, 0, true);
    EXPECT_TRUE(play({ sid(0x40, 3) }));
    EXPECT_EQ((int)config().autoUltiSidModel[0], 0);
}

TEST(SidAutoConfig, the_user_can_choose_the_ultisids_for_the_tune)
{
    machine(1, 1, false);
    EXPECT_TRUE(play({ sid(0x40, 2) }));
    EXPECT_EQ(decoding(0), std::string("40/C0")); // without them, the socket plays the tune
    EXPECT_EQ(config().units.setUltiSidType[0], -1);
    machine(1, 1, false);
    EXPECT_TRUE(play({ sid(0x40, 2) }, true));
    EXPECT_EQ(decoding(0), unmapped());
    EXPECT_EQ(decoding(2), std::string("40/C0"));
    EXPECT_EQ(config().units.setUltiSidType[0], 2);
}

TEST(SidAutoConfig, a_tune_with_more_sids_than_units_plays_what_fits)
{
    machine(1, 0, false);
    EXPECT_FALSE(play({ sid(0x40, 1), sid(0x50, 1) }));
    EXPECT_NE(decoding(0), unmapped());
    EXPECT_TRUE(config().tuneMixer.active);
    EXPECT_EQ((int)config().tuneMixer.unit[1], -1);
}

TEST(SidAutoConfig, without_any_unit_nothing_plays)
{
    machine(0, 0, false);
    EXPECT_FALSE(play({ sid(0x40, 1) }));
    for (int u = 0; u < SID_UNITS; u++) {
        EXPECT_EQ(decoding(u), unmapped());
    }
    EXPECT_FALSE(config().tuneMixer.active);
    EXPECT_EQ((int)mixer_regs[0], 0xEE);
}

TEST(SidAutoConfig, opens_the_socket_of_the_fm_opl_chip_for_an_fm_tune)
{
    machine(1, 0, false);
    addresses(0x40, 0xF4); // socket 2 at $DF40
    EXPECT_TRUE(play({ sid(0x40, 1) }, false, true));
    EXPECT_EQ((int)config().tuneMixer.fmSockets, 2);
    EXPECT_EQ(levels(1), pan(5));

    machine(1, 0, false);
    addresses(0x40, 0xF4);
    EXPECT_TRUE(play({ sid(0x40, 1) })); // the tune doesn't use the FM OPL chip
    EXPECT_EQ((int)config().tuneMixer.fmSockets, 0);
    EXPECT_EQ(levels(1), CLOSED);
}

TEST(SidAutoConfigCheck, counts_what_the_sockets_and_the_ultisids_can_play)
{
    std::vector<t_sid_definition> req = sids(3);
    int withUltiSids = -1;

    machine(1, 0, false);
    EXPECT_EQ(config().SidAutoConfigCheck(req.size(), req.data(), &withUltiSids), 1);
    EXPECT_EQ(withUltiSids, 3);

    machine(1, 1, true);
    EXPECT_EQ(config().SidAutoConfigCheck(req.size(), req.data(), &withUltiSids), 3);
    EXPECT_EQ(withUltiSids, 3);

    machine(0, 0, false, false); // disabled: the user configured the SIDs
    EXPECT_EQ(config().SidAutoConfigCheck(req.size(), req.data(), &withUltiSids), 3);
    EXPECT_EQ(withUltiSids, 3);
}

TEST(SidAutoConfigCheck, changes_nothing)
{
    machine(1, 0, true);
    std::vector<t_sid_definition> req = sids(2);
    int withUltiSids;
    config().SidAutoConfigCheck(req.size(), req.data(), &withUltiSids);
    EXPECT_EQ(decoding(0), std::string("40/FE"));
    EXPECT_EQ(config().units.setUltiSidType[0], -1);
    EXPECT_EQ((int)mixer_regs[0], 0xEE);
}

// ==== pausing the tune (CTRL_CMD_PAUSE_TUNE) and the mute of the freezer ===================

namespace {

// a tune of one SID that plays on socket 1
void tune()
{
    machine(1, 0, false);
    play({ sid(0x40, 1) });
}

const std::string OTHER = pan(5); // channel 4 at 0 dB in the center, as the settings say

std::string other_channel()
{
    char b[16];
    snprintf(b, sizeof(b), "%d/%d", mixer_regs[8], mixer_regs[9]);
    return b;
}

} // namespace

TEST(SidPause, closes_the_sid_channels_and_keeps_the_others)
{
    tune();
    EXPECT_EQ(levels(0), pan(5));
    config().PauseTune(true);
    for (int u = 0; u < SID_UNITS; u++) {
        EXPECT_EQ(levels(u), CLOSED);
    }
    EXPECT_EQ(other_channel(), OTHER);
}

TEST(SidPause, resume_opens_the_channels_of_the_tune_again)
{
    tune();
    config().PauseTune(true);
    config().PauseTune(false);
    EXPECT_EQ(levels(0), pan(5));
    EXPECT_EQ(levels(1), CLOSED); // the tune doesn't play on socket 2, the settings would open it
    EXPECT_EQ(other_channel(), OTHER);
}

TEST(SidPause, without_a_tune_resume_gives_the_channels_of_the_settings)
{
    machine(1, 0, false);
    config().PauseTune(true);
    EXPECT_EQ(levels(0), CLOSED);
    config().PauseTune(false);
    for (int u = 0; u < SID_UNITS; u++) {
        EXPECT_EQ(levels(u), pan(5));
    }
}

TEST(SidPause, the_freezer_does_not_open_a_paused_tune)
{
    tune();
    config().PauseTune(true);
    u64_mute_sids();   // the freezer opens
    u64_unmute_sids(); // and closes again
    EXPECT_EQ(levels(0), CLOSED);
    config().PauseTune(false);
    EXPECT_EQ(levels(0), pan(5));
}

TEST(SidPause, a_tune_resumed_in_the_freezer_plays_when_the_freezer_closes)
{
    tune();
    u64_mute_sids();
    int updates = config().units.mixerUpdates;
    config().PauseTune(true);
    config().PauseTune(false);
    EXPECT_EQ(config().units.mixerUpdates, updates); // the freezer keeps the mixer closed
    EXPECT_EQ(levels(0), CLOSED);
    u64_unmute_sids();
    EXPECT_EQ(levels(0), pan(5));
}

TEST(SidPause, the_mixer_settings_do_not_open_a_paused_tune)
{
    tune();
    config().PauseTune(true);
    config().restoreMixer(); // a mixer setting changed in the menu
    EXPECT_EQ(levels(0), CLOSED);
    EXPECT_EQ(other_channel(), OTHER);
}

// ==== the drives and the tape while the SID player starts and plays a tune (SidTuneState) ==

namespace {

ConfigStore speaker_settings;

// the left and right levels of Drive 1, Drive 2, Tape Read and Tape Write (channels 6 to 9)
std::string devices(const uint8_t *regs)
{
    std::string s;
    for (int channel = 6; channel <= 9; channel++) {
        char b[16];
        snprintf(b, sizeof(b), "%s%d/%d", s.empty() ? "" : " ", regs[2 * channel], regs[2 * channel + 1]);
        s += b;
    }
    return s;
}

std::string devices() { return devices(mixer_regs); }

// the same in the speaker mixer, programmed from its settings: every channel at 0 dB
std::string speaker_devices()
{
    speaker_settings.clear();
    speaker_settings.set(CFG_SPEAKER_EN, 1);
    for (int i = 0; i < 10; i++) {
        speaker_settings.set(CFG_MIXER0_VOL + i, VOLUME_0DB);
    }
    memset(speaker_regs, 0xEE, sizeof(speaker_regs));
    ConfigItem item;
    item.store = &speaker_settings;
    U64Config::setSpeakerMixer(&item);
    return devices(speaker_regs);
}

const std::string DEVICES_CLOSED = "0/0 0/0 0/0 0/0";
const std::string DEVICES = pan(5) + " " + pan(5) + " " + pan(5) + " " + pan(5); // as the settings say
const std::string SPEAKER_DEVICES = "128/128 128/128 128/128 128/128";

// the reset task: the reset ends the tune, then the mixer is programmed from the settings
void reset()
{
    config().tuneReset();
    config().restoreMixer();
}

} // namespace

TEST(SidDrives, starting_a_tune_closes_the_drives_and_the_tape_and_keeps_the_other_channels)
{
    machine(1, 0, false);
    config().restoreMixer();
    EXPECT_EQ(devices(), DEVICES);
    config().SidTuneState(SID_TUNE_STARTING);
    EXPECT_EQ(devices(), DEVICES_CLOSED);
    EXPECT_EQ(other_channel(), OTHER);
}

TEST(SidDrives, stay_closed_through_the_reset_that_starts_the_player_and_while_the_tune_plays)
{
    tune();
    config().SidTuneState(SID_TUNE_STARTING);
    reset();
    config().SidTuneState(SID_TUNE_PLAYING); // opens the SID channels
    EXPECT_EQ(devices(), DEVICES_CLOSED);
}

TEST(SidDrives, open_at_the_reset_that_ends_the_tune)
{
    machine(1, 0, false);
    config().SidTuneState(SID_TUNE_STARTING);
    reset();
    config().SidTuneState(SID_TUNE_PLAYING);
    reset();
    EXPECT_EQ(devices(), DEVICES);
}

TEST(SidDrives, open_when_the_tune_does_not_start)
{
    machine(1, 0, false);
    config().SidTuneState(SID_TUNE_STARTING);
    config().SidTuneState(SID_TUNE_STOPPED);
    EXPECT_EQ(devices(), DEVICES);
}

TEST(SidDrives, the_mixer_settings_the_freezer_and_a_pause_keep_them_closed)
{
    tune();
    config().SidTuneState(SID_TUNE_PLAYING);
    config().restoreMixer(); // a mixer setting changed in the menu
    EXPECT_EQ(devices(), DEVICES_CLOSED);
    u64_mute_sids();
    u64_unmute_sids();
    EXPECT_EQ(devices(), DEVICES_CLOSED);
    config().PauseTune(true);
    config().PauseTune(false);
    EXPECT_EQ(devices(), DEVICES_CLOSED);
    EXPECT_EQ(levels(0), pan(5));
}

TEST(SidDrives, are_closed_in_the_speaker_mixer_as_well)
{
    machine(1, 0, false);
    EXPECT_EQ(speaker_devices(), SPEAKER_DEVICES);
    config().SidTuneState(SID_TUNE_STARTING);
    EXPECT_EQ(speaker_devices(), DEVICES_CLOSED);
    EXPECT_EQ((int)speaker_regs[8], 0x80); // channel 4 plays as the settings say
    config().SidTuneState(SID_TUNE_PLAYING);
    reset();
    EXPECT_EQ(speaker_devices(), SPEAKER_DEVICES);
}

// ==== the SID channels while the SID player starts a tune ==================================

TEST(SidStart, closes_the_sid_channels_until_the_handshake)
{
    // the reset that starts the player drops the volume of the SIDs, which clicks
    machine(1, 0, false);
    config().restoreMixer();
    config().SidTuneState(SID_TUNE_STARTING);
    for (int u = 0; u < SID_UNITS; u++) {
        EXPECT_EQ(levels(u), CLOSED);
    }
    EXPECT_EQ(other_channel(), OTHER);
    reset(); // the reset that starts the player
    EXPECT_EQ(levels(0), CLOSED);
    config().SidTuneState(SID_TUNE_PLAYING);
    for (int u = 0; u < SID_UNITS; u++) {
        EXPECT_EQ(levels(u), pan(5)); // as the settings say, until the configuration of the tune
    }
    play({ sid(0x40, 1) });
    EXPECT_EQ(levels(0), pan(5));
    EXPECT_EQ(levels(1), CLOSED); // the tune doesn't play on socket 2
}

TEST(SidStart, closes_the_sid_channels_of_the_tune_that_plays_before)
{
    tune();
    EXPECT_EQ(levels(0), pan(5));
    config().SidTuneState(SID_TUNE_STARTING);
    EXPECT_EQ(levels(0), CLOSED);
}

TEST(SidStart, the_configuration_of_a_tune_does_not_open_them_before_the_handshake)
{
    machine(1, 0, false);
    config().SidTuneState(SID_TUNE_STARTING);
    play({ sid(0x40, 1) });
    EXPECT_EQ(levels(0), CLOSED);
    config().SidTuneState(SID_TUNE_PLAYING);
    EXPECT_EQ(levels(0), pan(5));
}

TEST(SidStart, the_freezer_and_the_mixer_settings_keep_them_closed)
{
    machine(1, 0, false);
    config().SidTuneState(SID_TUNE_STARTING);
    u64_mute_sids();
    u64_unmute_sids();
    EXPECT_EQ(levels(0), CLOSED);
    config().restoreMixer(); // a mixer setting changed in the menu
    EXPECT_EQ(levels(0), CLOSED);
}

TEST(SidStart, open_the_sid_channels_when_the_tune_does_not_start)
{
    machine(1, 0, false);
    config().SidTuneState(SID_TUNE_STARTING);
    config().SidTuneState(SID_TUNE_STOPPED);
    for (int u = 0; u < SID_UNITS; u++) {
        EXPECT_EQ(levels(u), pan(5));
    }
}

TEST(SidStart, closes_the_sid_channels_of_the_speaker_mixer_as_well)
{
    machine(1, 0, false);
    config().SidTuneState(SID_TUNE_STARTING);
    speaker_devices(); // programs the speaker mixer from its settings, every channel at 0 dB
    EXPECT_EQ((int)speaker_regs[0], 0);
    EXPECT_EQ((int)speaker_regs[7], 0);
    EXPECT_EQ((int)speaker_regs[8], 0x80); // channel 4 plays as the settings say
    config().SidTuneState(SID_TUNE_PLAYING);
    speaker_devices();
    EXPECT_EQ((int)speaker_regs[0], 0x80);
}
