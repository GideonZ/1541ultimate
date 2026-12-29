/*
 * sid_config.h
 *
 *  Created on: Aug 30, 2018
 *      Author: gideon
 */

#ifndef SID_CONFIG_H_
#define SID_CONFIG_H_

typedef struct _t_sid_definition
{
    uint8_t baseAddress;
    uint8_t sidType; // 0 = any, 1 = 6581, 2 = 8580, 3 = both 6581 and 8580
} t_sid_definition;

// forceUltiSids: use the UltiSIDs for this tune, even when "Allow Autoconfig uses UltiSid" is No
bool SidAutoConfig(int count, t_sid_definition *requested, bool forceUltiSids);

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
