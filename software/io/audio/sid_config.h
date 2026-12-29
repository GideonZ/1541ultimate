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

#endif /* SID_CONFIG_H_ */
