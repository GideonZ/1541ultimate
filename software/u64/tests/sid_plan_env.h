/*
 * sid_plan_env.h
 *
 * The world the SID player auto configuration of u64_config.cc (cut out as it is, see the
 * Makefile) runs in on the host: a U64Config with only the members that code uses, where the
 * SID chip drivers are replaced by SidUnits, a ConfigStore that holds the settings the test
 * sets, and the mixer and the SID address registers as variables.
 */
#ifndef SID_PLAN_ENV_H_
#define SID_PLAN_ENV_H_

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>

#include "../../io/usb/tests/host_test/host_test.h"
#include "sid_config.h"
#include "sid_plan_types.inc" // SID_UNITS, MAX_REQUESTED_SIDS, t_sid_resources and t_sid_plan

class ConfigStore {
    std::map<int, int> values;
public:
    int get_value(int id) { return values[id]; }
    void set(int id, int value) { values[id] = value; }
    void clear() { values.clear(); }
};

struct ConfigPart {
    ConfigStore *cfg;
};

// the FPGA mixer: left and right of UltiSID 1, UltiSID 2, socket 1, socket 2 (the SID channels)
extern uint8_t mixer_regs[20]; // and after them the other channels, setMixer writes all 10
#define U64_AUDIO_MIXER ((uintptr_t)mixer_regs)
// the mixer of the speaker of the Ultimate 64 Elite II: one level per channel, set twice
extern uint8_t speaker_regs[20];
#define U64_SPEAKER_MIXER ((uintptr_t)speaker_regs)

struct ConfigItem {
    ConfigStore *store;
};

// the address decoding of the sockets and UltiSIDs, as the auto configuration or the user set
// it: the registers, and the copies (_BAK) that the firmware keeps of them
extern uint8_t C64_SID1_BASE_BAK, C64_SID1_MASK_BAK, C64_SID2_BASE_BAK, C64_SID2_MASK_BAK;
extern uint8_t C64_EMUSID1_BASE_BAK, C64_EMUSID1_MASK_BAK, C64_EMUSID2_BASE_BAK, C64_EMUSID2_MASK_BAK;
extern uint8_t C64_SID1_BASE, C64_SID1_MASK, C64_SID2_BASE, C64_SID2_MASK;
extern uint8_t C64_EMUSID1_BASE, C64_EMUSID1_MASK, C64_EMUSID2_BASE, C64_EMUSID2_MASK;
extern uint8_t C64_EMUSID_SPLIT, C64_EMUSID_SPLIT_BAK, C64_SID1_EN_BAK, C64_SID2_EN_BAK;
extern uint8_t C64_STEREO_ADDRSEL_BAK; // Ext DualSID Range Split: the index in stereo_bits
extern const char *en_dis[];

// what the SID chip drivers and the settings say about the sockets and the UltiSIDs, and what
// the auto configuration sets in them
struct SidUnits {
    uint8_t type[3];        // GetSidType: socket 1 and 2 (0 none, 1 6581, 2 8580, 3 smart chip),
                            // and at 2 "Allow Autoconfig uses UltiSid"
    bool second[2];         // HasSecondSid: a dual-SID chip in the socket
    int setType[2];         // SetSidType: the model the smart chip is set to, -1 = not set
    int setSecondType[2];   // SetSecondSidType: the same for its second SID
    int setUltiSidType[2];  // SetUltiSidType
    int mixerUpdates;       // restoreMixer
};

class U64Config {
public:
#include "sid_tune_members.inc" // autoSocketModel, autoUltiSidModel, autoLedMirror and tuneMixer

    ConfigStore *cfg;
    ConfigPart mixercfg, sockets, ultisids, sidaddressing;
    SidUnits units;
    ConfigItem mixerItem;

    uint8_t GetSidType(int slot) { return units.type[slot]; }
    bool HasSecondSid(int slot) { return units.second[slot]; }
    void SetSidType(int slot, uint8_t sidType) { units.setType[slot] = sidType; }
    void SetSecondSidType(int slot, uint8_t sidType) { units.setSecondType[slot] = sidType; }
    void SetUltiSidType(int unit, uint8_t sidType) { units.setUltiSidType[unit] = sidType; }
    // as in u64_config.h: the mixer part effectuates its settings, which calls setMixer
    void restoreMixer(void) { units.mixerUpdates++; mixerItem.store = mixercfg.cfg; setMixer(&mixerItem); }

    uint8_t getSocketPairBit(int slot);
    int planSids(int count, t_sid_definition *requested, t_sid_plan *plan, bool forceUltiSids);
    void SetMixerAutoSid(const int8_t *unitOfSid, int count, const t_sid_definition *requested, uint8_t fmSockets);
    static void unmapAllSids(void);
    static int setMixer(ConfigItem *it);
    static int setSpeakerMixer(ConfigItem *it);
    bool SidAutoConfig(int count, t_sid_definition *requested, bool forceUltiSids, bool fmOpl);
    int SidAutoConfigCheck(int count, t_sid_definition *requested, int *withUltiSids);
    void SidTuneState(int state);
    void tuneReset(void);
    void PauseTune(bool pause);
    static void get_sid_addresses(ConfigStore *cfg, uint8_t *base, uint8_t *mask, uint8_t *split);
    static void fix_splits(uint8_t *base, uint8_t *mask, uint8_t *split);
    bool IsFmSocket(int slot);
    void applyTuneMixer(void);
    uint8_t SidPauseMode(bool fmOpl);
    void SidChipNames(int count, const t_sid_definition *requested, char (*names)[SID_CHIP_NAME_LENGTH + 1]);
};

#endif
