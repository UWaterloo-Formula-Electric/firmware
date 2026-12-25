/*
 * On/off control of the 23 load switches (MCU_IN_HCx / MCx / LCx). This is the only code that writes those pins.
 *
 * Callers only request a load. It is on while it is requested and nothing is holding it off:
 *      requested && no inhibit && not shed && no cutoff
 * When whatever was holding it off goes away, the load comes back by itself.
 */
#ifndef LOAD_CHANNELS_H_
#define LOAD_CHANNELS_H_

#include <stdint.h>
#include <stdbool.h>
#include "loadSensor.h"     // PDU_Channels_t

// Reasons a requested load is held off (bitmask, one per channel)
typedef enum {
    LOAD_INHIBIT_TRIPPED     = (1 << 0),   // switch tripped
    LOAD_INHIBIT_OVERCURRENT = (1 << 1),   // firmware current limit (I2t) tripped
    LOAD_INHIBIT_NOT_ALLOWED = (1 << 2),   // ACC_FANS_ALLOWED is 0
    LOAD_INHIBIT_CYCLING     = (1 << 3),   // short inverter power cycle, still reported as on
} LoadInhibit_t;

// Turning a load off clears these, so off then on re-arms a tripped load
#define LOAD_INHIBIT_CLEARED_BY_OFF (LOAD_INHIBIT_TRIPPED | LOAD_INHIBIT_OVERCURRENT)

#define LOAD_SHED_MAX_LEVEL 3

void loadChannelsInit(void);
void loadChannelsService(void);     // call every 20 ms: turns on one waiting load, sends PDU_ChannelStatus on change

void loadChannelSet(PDU_Channels_t channel, bool on);   // safe to call from an ISR
void loadChannelSetInhibit(PDU_Channels_t channel, uint8_t reasons, bool active);
void loadChannelsSetShedLevel(uint8_t level);           // 0 = nothing shed
void loadChannelsSetCutoff(bool active);                // true = every load off

bool loadChannelIsRequested(PDU_Channels_t channel);
bool loadChannelIsAllowed(PDU_Channels_t channel);      // requested and nothing holding it off
bool loadChannelIsDriven(PDU_Channels_t channel);       // IN pin is high right now
uint8_t loadChannelGetInhibits(PDU_Channels_t channel);
uint8_t loadChannelsGetShedLevel(void);
bool loadChannelsGetCutoff(void);
bool loadChannelsInverterOnSent(void);                  // VCU was told the inverter is on since it was last turned off
uint32_t loadChannelsDrivenMask(void);                  // bit n = PDU_Channels_t n

#endif /* LOAD_CHANNELS_H_ */
