/**
 *******************************************************************************
 * @file    loadChannels.h
 * @date    Dec 2026
 * @brief   Single owner of the 23 load switch inputs (MCU_IN_HCx / MCx / LCx) on the 2027 PDU.
 *
 * Everything that wants a load on or off (state machine, cooling, brake light, CLI) makes a REQUEST here.
 * The pin is only driven high when the load is requested AND nothing is holding it off:
 *
 *      IN pin = requested && no inhibit && not shed && not in battery cut-off
 *
 * Switching a load ON can be delayed by a few milliseconds so that two loads never switch on together
 * (LOAD_TURN_ON_SPACING_MS). Switching OFF is always immediate.
 *
 * That gives the protection code (load shedding, tripped switch handling, firmware current limit, battery
 * cut-off) one place to hold a load off without having to know who asked for it, and the requester does not
 * need to know about the protection either: when the hold is released the load comes back by itself.
 *
 * The *_EN / *_DISABLE macros in bsp.h all end up in loadChannelSet().
 *******************************************************************************
 */
#ifndef LOAD_CHANNELS_H_
#define LOAD_CHANNELS_H_

#include <stdint.h>
#include <stdbool.h>
#include "loadSensor.h"     // PDU_Channels_t

/* Reasons a requested load can be held off. Stored per channel as a bitmask. */
typedef enum {
    LOAD_INHIBIT_TRIPPED     = (1U << 0),   // switch tripped: IN is held low while its latch resets / after too many trips
    LOAD_INHIBIT_OVERCURRENT = (1U << 1),   // firmware current limit (I2t) tripped
    LOAD_INHIBIT_NOT_ALLOWED = (1U << 2),   // compile time lock (ACC_FANS_ALLOWED == 0)
    LOAD_INHIBIT_CYCLING     = (1U << 3),   // deliberate short power cycle (inverter fault reset), still reported as ON
} LoadInhibit_t;

/* Lockouts that are cleared when the load is commanded off (so "off then on" re-arms a tripped load) */
#define LOAD_INHIBIT_CLEARED_BY_OFF    (LOAD_INHIBIT_TRIPPED | LOAD_INHIBIT_OVERCURRENT)

/*
 * Load shedding. Each load has a shed stage: 0 = never shed, 1 = shed first ... LOAD_SHED_MAX_LEVEL = shed last.
 * At shed level N every load with a stage from 1 to N is held off. The table is in loadChannels.c.
 */
#define LOAD_SHED_MAX_LEVEL     3U

/*
 * Turn-on spacing. Two loads are never switched on closer together than this, so their inrush currents do not add
 * up on the power path. Switching off is never delayed, and the brake light never waits.
 * A load that has to wait is switched on by loadChannelsService().
 */
#define LOAD_TURN_ON_SPACING_MS 10U

/* All pins low, nothing requested, start-up hold active. Safe to call before the scheduler starts. */
void loadChannelsInit(void);

/*
 * Switches on the next load that is waiting for the turn-on spacing (one per call) and publishes PDU_ChannelStatus
 * when it has changed. Call it periodically from a task: lvMeasure.c does every 20 ms and loadSensor.c every 100 ms
 * as a backup, so the seven loads released together at start-up come on over about 120 ms.
 */
void loadChannelsService(void);

/*
 * Request a load on/off. Safe from tasks and from interrupts (the brake light is driven from the CAN ISR).
 * Nothing is sent on CAN from here: loadChannelsService() / loadChannelsPublishStatus() do that from a task.
 */
void loadChannelSet(PDU_Channels_t channel, bool on);

bool loadChannelIsRequested(PDU_Channels_t channel);    // what the application asked for
bool loadChannelIsDriven(PDU_Channels_t channel);       // what the IN pin is actually being driven to
bool loadChannelIsWaiting(PDU_Channels_t channel);      // about to be switched on, waiting for the turn-on spacing
/*
 * On as far as the rest of the car is concerned, which is what PDU_ChannelStatus reports as ON: driven, or requested
 * with nothing holding it off apart from the turn-on spacing or a deliberate short power cycle.
 */
bool loadChannelReportsOn(PDU_Channels_t channel);
uint8_t loadChannelGetInhibits(PDU_Channels_t channel); // LoadInhibit_t bitmask
bool loadChannelIsShed(PDU_Channels_t channel);         // requested but currently held off by the shed level
uint8_t loadChannelShedStage(PDU_Channels_t channel);

/* Hold a load off / release it (protection code only). */
void loadChannelSetInhibit(PDU_Channels_t channel, uint8_t reasons, bool active);

/* Load shedding level 0..LOAD_SHED_MAX_LEVEL (power supervisor only). */
void loadChannelsSetShedLevel(uint8_t level);
uint8_t loadChannelsGetShedLevel(void);

/*
 * Everything off, including the boards (power supervisor only). Used for the start-up hold until the battery has
 * been checked, and for the low battery / pack over temperature cut-off.
 */
void loadChannelsSetCutoff(bool active);
bool loadChannelsGetCutoff(void);

/* Bit n = PDU_Channels_t n */
uint32_t loadChannelsDrivenMask(void);
uint32_t loadChannelsRequestedMask(void);

/*
 * Works out the 14 PDU_ChannelStatus signals from the real channel states and sends the message when it is due.
 * Task context only. loadChannelsService() calls it, call it directly after a change that should go out at once.
 * The rules for when it may be sent are in loadChannels.c (the VCU depends on them): do not send PDU_ChannelStatus
 * from anywhere else, and do not write the StatusPower* signals anywhere else.
 * Returns true when the bus is up to date (nothing was due, or it was sent), false when a message is still owed
 * (the CAN queue refused it): loadChannelsService() then sends it as soon as it can.
 */
bool loadChannelsPublishStatus(void);

#endif /* LOAD_CHANNELS_H_ */
