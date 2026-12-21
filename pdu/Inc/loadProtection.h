/**
 *******************************************************************************
 * @file    loadProtection.h
 * @date    Dec 2026
 * @brief   Per channel protection logic of the load switches: tripped switch handling with retries and lockout,
 *          and the firmware wire protection (I2t).
 *
 * Plain C with no hardware or RTOS access, so it can be built and tested on a PC (pdu/Test/loadProtectionTest.c).
 * loadSensor.c measures, calls lpStep() once per channel per scan and does what comes back.
 * The thresholds and what they mean are in loadSensor.h.
 *******************************************************************************
 */
#ifndef LOAD_PROTECTION_H_
#define LOAD_PROTECTION_H_

#include <stdbool.h>
#include <stdint.h>
#include "loadSensor.h"

typedef struct {
    LoadProtState_t state;
    LoadFault_t lastFault;
    uint8_t trips;              // trips counted towards the lockout
    uint8_t faultScans;         // scans in a row with the sense line at the fault level
    uint8_t openLoadScans;
    uint16_t healthyScans;      // scans on without a fault since the last trip
    uint32_t tripMs;            // when it last tripped
    float heat;                 // wire protection model, trips at LOAD_I2T_TRIP_LEVEL
    bool openLoad;
    bool offStateHigh;
} LpChannel_t;

typedef struct {
    uint32_t nowMs;
    float dtS;                  // time since the previous step of this channel
    bool trusted;               // the reading can be used (ADC and zero reference fine, load did not switch meanwhile)
    bool driven;                // the IN pin of the switch is high
    bool requested;             // the owner of the load wants it on
    bool heldByProtection;      // LOAD_INHIBIT_TRIPPED or LOAD_INHIBIT_OVERCURRENT is set for this channel
    float raw;                  // ADC counts of the sense line
    float amps;                 // load current worked out from it
    float limitAmps;            // wire protection limit of this channel
    float openLoadAmps;         // below this an "on" load counts as open
} LpInputs_t;

typedef struct {
    bool hold;                  // hold the load off (fault says why): set the matching inhibit
    bool release;               // let the load come back: clear both inhibits
    LoadFault_t fault;          // valid with hold
    bool lockedOut;             // with hold: this trip used up the retries, it stays off until commanded off then on
} LpOutputs_t;

void lpInit(LpChannel_t *channel);
void lpStep(LpChannel_t *channel, const LpInputs_t *in, LpOutputs_t *out);

#endif /* LOAD_PROTECTION_H_ */
