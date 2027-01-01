/*
 * sid_config.h
 *
 *  Created on: Aug 30, 2018
 *      Author: gideon
 */

#ifndef SID_CONFIG_H_
#define SID_CONFIG_H_

// the panning of a SID, given by SID file format V5 only
#define SID_PAN_NONE   0
#define SID_PAN_LEFT   1
#define SID_PAN_CENTER 2
#define SID_PAN_RIGHT  3

typedef struct _t_sid_definition
{
    uint8_t baseAddress;
    uint8_t sidType; // 0 = any, 1 = 6581, 2 = 8580, 3 = both 6581 and 8580
    uint8_t panning; // SID_PAN_xxx
} t_sid_definition;

// forceUltiSids: use the UltiSIDs for this tune, even when "Allow Autoconfig uses UltiSid" is No
// fmOpl: the tune also plays on an FM OPL chip at $DF00-$DFFF (SID file format V5 flags bit 11)
bool SidAutoConfig(int count, t_sid_definition *requested, bool forceUltiSids, bool fmOpl);

// How the firmware mutes a tune of the SID player in the mixer while the player pauses it
// (CTRL_CMD_PAUSE_TUNE): SID_PAUSE_MIXER when it does, with SID_PAUSE_FM when that includes
// the FM OPL sound of the tune (fmOpl). 0: the player mutes the chips itself.
#define SID_PAUSE_MIXER 0x80
#define SID_PAUSE_FM    0x40
uint8_t SidPauseMode(bool fmOpl);

// The SID player tells where it is with a tune: starting it (SID_TUNE_STARTING, before the
// reset that starts the player), playing it (SID_TUNE_PLAYING, after the handshake with the
// player, so that the next reset ends it) or not (SID_TUNE_STOPPED, when it doesn't start). On
// an Ultimate 64 the drive and tape channels of the mixers are closed from the start until the
// reset that ends the tune: the emulated drives and the tape react to the reset and are heard
// into the tune. The SID channels are closed from the start until the handshake: the SIDs click
// when the reset drops their volume.
#define SID_TUNE_STOPPED  0
#define SID_TUNE_STARTING 1
#define SID_TUNE_PLAYING  2
void SidTuneState(int state);

// returns the number of requested SIDs that SidAutoConfig can map, without configuring anything.
// withUltiSids returns the number it can map with forceUltiSids.
int SidAutoConfigCheck(int count, t_sid_definition *requested, int *withUltiSids);

// The name of the SID chip that plays each requested SID, for the SID player: upper case,
// at most SID_CHIP_NAME_LENGTH characters, the chip followed by a space and the SID model,
// e.g. "ARMSID 8580" or "ARMSID ????" when the model is unknown, or "NONE" when no chip
// plays it. An empty name means that the player detects the SID model.
#define SID_CHIP_NAME_LENGTH 13
void SidChipNames(int count, const t_sid_definition *requested, char (*names)[SID_CHIP_NAME_LENGTH + 1]);

#endif /* SID_CONFIG_H_ */
