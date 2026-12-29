/*
 * Decides when a load has to be turned off to protect it, and when it can come back. The thresholds are in loadSensor.h.
 * No hardware or RTOS calls in here, so it can be tested on a PC (pdu/Test/loadProtectionTest.c).
 */
#ifndef LOAD_PROTECTION_H_
#define LOAD_PROTECTION_H_

#include <stdbool.h>
#include <stdint.h>
#include "loadSensor.h"

// What is remembered about each load between scans
typedef struct {
    LoadProtState_t state;
    LoadFault_t lastFault;
    uint8_t trips;              // trips so far, locked out after LOAD_TRIP_MAX_RETRIES retries
    uint8_t faultScans;         // scans in a row with the sense line at the fault level
    uint8_t openLoadScans;      // scans in a row on, but drawing almost nothing
    uint16_t healthyScans;      // scans without a fault since the last trip
    uint32_t tripMs;            // when it last tripped
    float heat;                 // estimated wire heating, trips at LOAD_I2T_TRIP_LEVEL
    bool openLoad;              // on, but nothing seems to be connected
    bool offStateHigh;          // off, but something else is powering the output
} LpChannel_t;

typedef struct {
    uint32_t nowMs;
    float dtS;                  // seconds since the last step of this load
    bool trusted;               // false = don't trip on this reading
    bool driven;                // the switch is on
    bool requested;             // something wants the load on
    bool heldByProtection;      // already held off by an earlier trip
    float raw;                  // ADC counts of the sense line
    float amps;
    float limitAmps;            // what the wire can carry
    float openLoadAmps;         // below this an "on" load counts as open
} LpInputs_t;

typedef struct {
    bool hold;                  // turn the load off
    bool release;               // let the load come back on
    LoadFault_t fault;          // why, only valid with hold
    bool lockedOut;             // with hold: out of retries, stays off until commanded off then on
} LpOutputs_t;

void lpInit(LpChannel_t *channel);
void lpStep(LpChannel_t *channel, const LpInputs_t *in, LpOutputs_t *out);  // call once per load per scan

#endif /* LOAD_PROTECTION_H_ */
