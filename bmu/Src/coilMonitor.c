/**
 *****************************************************************************
 * @file    coilMonitor.c
 * @brief   Checks the contactor coil currents
 * @details Compares each coil's current with what its contactor was told to do:
 *
 *                    Told to close                              Told to open
 *    below 0.04 A    coil not powered  FATAL                    ok
 *    0.04 to 1.6 A   ok, or a warning if it's not normal        coil still on  FATAL
 *    above 1.6 A     shorted           FATAL                    coil still on  FATAL
 *
 * Normal is up to 0.3 A for an AEV250, and 0.7 to 1.5 A for an LEV200. An AEV250 whose economizer fails looks shorted,
 * as it keeps drawing its pull-in current of up to 3.8 A
 *
 * A fatal takes HV down until the BMU resets. A coil that's still on can't be switched off by its own driver, so that
 * also opens the AMS relay, which cuts the power to every contactor coil
 ******************************************************************************
 */

#include "coilMonitor.h"

#include <stdbool.h>

#include "FreeRTOS.h"
#include "bmu_can.h"
#include "bmu_dtc.h"
#include "bsp.h"
#include "contactorControl.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "faultMonitor.h"
#include "task.h"

// Set to 0 to only print the fatal coil faults, e.g. on a bench with no contactors connected
#define COIL_FAULTS_ENABLED (1)

// These two work for both contactors
#define COIL_ON_MIN_AMPS 0.04f  // The current sense can be off by 0.02 A
#define COIL_SHORT_AMPS 1.6f    // The current sense tops out at 1.63 A

// TODO: tune on car, current changes w/ 12V supply and coil temp
#if CONTACTORS_ARE_AEV250       // Holds with 0.13 A on average at 12 V, less at a higher voltage
#define COIL_LOW_AMPS COIL_ON_MIN_AMPS // No warning
#define COIL_HIGH_AMPS 0.3f
#else                           // LEV200: 11 ohm coil, about 1.1 A at 12 V
#define COIL_LOW_AMPS 0.7f
#define COIL_HIGH_AMPS 1.5f
#endif

// All in samples, CONTACTOR_SENSE_PERIOD (100 ms) apart
#define COIL_SETTLE_SAMPLES 2   // Ignored after the contactor or its power switches. An AEV250 pulls in for 100 ms
#define COIL_BAD_SAMPLES 3      // Bad samples in a row before reporting
#define COIL_GOOD_SAMPLES 10    // Good samples in a row before the same warning can be sent again

typedef enum {
    COIL_OK = 0,
    COIL_LOW,
    COIL_HIGH,
    COIL_NOT_POWERED,   // This one and the ones after it are fatal
    COIL_SHORTED,
    COIL_STUCK_ON,
} CoilStatus_t;

typedef struct {
    const char *name;
    bool closed;            ///< Command at the last sample
    bool powered;           ///< Coil power at the last sample
    int settleSamples;      ///< Samples left to ignore
    int badSamples;         ///< In a row
    int goodSamples;        ///< In a row
    CoilStatus_t fatalSeen; ///< The fatal status being counted
    int fatalSamples;       ///< fatalSeen in a row
    bool warned;
    bool faultReported;     ///< Only cleared by a reset
} Coil_t;

static Coil_t posCoil = { .name = "Positive", .settleSamples = COIL_SETTLE_SAMPLES };
static Coil_t negCoil = { .name = "Negative", .settleSamples = COIL_SETTLE_SAMPLES };

/// Since the last sample
static volatile bool powerDipped = false;

static CoilStatus_t getCoilStatus(bool closed, bool powered, float amps)
{
    if (!closed) { // Told to open, so any real current means the coil is still on
        return amps > COIL_ON_MIN_AMPS ? COIL_STUCK_ON : COIL_OK;
    }
    if (!powered) {
        return COIL_OK; // The shutdown loop is open, so no current is expected. The fault monitor handles that
    }
    if (amps < COIL_ON_MIN_AMPS) { // Told to close but no current: broken wire, coil or driver
        return COIL_NOT_POWERED;
    }
    if (amps > COIL_SHORT_AMPS) { // More than a healthy coil can draw
        return COIL_SHORTED;
    }
    if (amps < COIL_LOW_AMPS) { // On, but weak: low 12V, hot coil or bad connection
        return COIL_LOW;
    }
    return amps > COIL_HIGH_AMPS ? COIL_HIGH : COIL_OK; // High: 12V too high, or the coil is starting to short
}

static void sendCoilWarning(const Coil_t *coil, CoilStatus_t status, float amps)
{
    const uint32_t milliamps = amps * 1000.0f;
    ERROR_PRINT("%s contactor coil current %s: %.2f A\n", coil->name, status == COIL_LOW ? "low" : "high", amps);

    if (coil == &posCoil) {
        if (status == COIL_LOW) {
            sendDTC_WARNING_CONTACTOR_COIL_CURRENT_LOW_POS(milliamps);
        } else {
            sendDTC_WARNING_CONTACTOR_COIL_CURRENT_HIGH_POS(milliamps);
        }
    } else {
        if (status == COIL_LOW) {
            sendDTC_WARNING_CONTACTOR_COIL_CURRENT_LOW_NEG(milliamps);
        } else {
            sendDTC_WARNING_CONTACTOR_COIL_CURRENT_HIGH_NEG(milliamps);
        }
    }
}

static void sendCoilFault(const Coil_t *coil, CoilStatus_t status, float amps)
{
    const uint32_t milliamps = amps * 1000.0f;
    const bool pos = (coil == &posCoil);

    if (status == COIL_NOT_POWERED) {
        ERROR_PRINT("%s contactor told to close, but its coil isn't powered: %.2f A\n", coil->name, amps);
    } else if (status == COIL_SHORTED) {
        ERROR_PRINT("%s contactor coil shorted: %.2f A\n", coil->name, amps);
    } else {
        ERROR_PRINT("%s contactor told to open, but its coil is still on: %.2f A\n", coil->name, amps);
    }

    if (!COIL_FAULTS_ENABLED) { // Bench mode: the fault is printed above, but HV stays up
        return;
    }

    // Take HV down before sending the DTC
    if (status == COIL_STUCK_ON) {
        amsRelayLatchOpen(); // Cuts the power to both coils, as this driver can't
    }
    reportHvFault(); // Discharges and opens the contactors, and nothing can close again until the BMU resets

    if (status == COIL_NOT_POWERED) {
        if (pos) {
            sendDTC_FATAL_CONTACTOR_COIL_FAILURE_POS();
        } else {
            sendDTC_FATAL_CONTACTOR_COIL_FAILURE_NEG();
        }
    } else if (status == COIL_SHORTED) {
        if (pos) {
            sendDTC_FATAL_CONTACTOR_COIL_SHORT_POS(milliamps);
        } else {
            sendDTC_FATAL_CONTACTOR_COIL_SHORT_NEG(milliamps);
        }
    } else {
        if (pos) {
            sendDTC_FATAL_CONTACTOR_COIL_STUCK_ON_POS(milliamps);
        } else {
            sendDTC_FATAL_CONTACTOR_COIL_STUCK_ON_NEG(milliamps);
        }
    }
}

static void checkCoil(Coil_t *coil, bool closed, bool powered, bool dipped, float amps)
{
    if (closed != coil->closed || powered != coil->powered || dipped) { // Just switched, so start counting again
        coil->closed = closed;
        coil->powered = powered;
        coil->settleSamples = COIL_SETTLE_SAMPLES;
        coil->badSamples = 0;
        coil->fatalSamples = 0;
    }
    if (coil->settleSamples > 0) { // The current may still be rising or falling
        coil->settleSamples--;
        return;
    }

    const CoilStatus_t status = getCoilStatus(closed, powered, amps);
    if (status == COIL_OK) {
        coil->badSamples = 0;
        coil->fatalSamples = 0;
        if (coil->goodSamples < COIL_GOOD_SAMPLES) {
            coil->goodSamples++;
        } else {
            coil->warned = false; // Good for long enough, so the warning can be sent again
        }
        return;
    }
    coil->goodSamples = 0;
    coil->badSamples++;

    if (status >= COIL_NOT_POWERED) {
        coil->fatalSamples = (status == coil->fatalSeen) ? coil->fatalSamples + 1 : 1; // Same fault in a row
        coil->fatalSeen = status;
        if (coil->fatalSamples >= COIL_BAD_SAMPLES && !coil->faultReported) { // Once per coil until reset
            coil->faultReported = true;
            sendCoilFault(coil, status, amps);
        }
        return;
    }

    coil->fatalSamples = 0; // Only low or high get this far, so just a warning
    if (coil->badSamples >= COIL_BAD_SAMPLES && !coil->warned) { // Once, until the current is good again
        coil->warned = true;
        sendCoilWarning(coil, status, amps);
    }
}

bool areClosedCoilsPowered(void)
{
    const bool posClosed = isPosContactorCommandedClosed();
    const bool negClosed = isNegContactorCommandedClosed();
    if (getHwCheck_Status() || (!posClosed && !negClosed)) {
        return true;
    }

    float posAmps = 0.0f;
    float negAmps = 0.0f;
    getContactorCurrent(&posAmps, &negAmps);

    return (posClosed && posAmps >= COIL_ON_MIN_AMPS) || (negClosed && negAmps >= COIL_ON_MIN_AMPS);
}

void coilPowerDipped(void)
{
    powerDipped = true;
}

void checkContactorCoils(float posAmps, float negAmps)
{
    const bool powered = getHwCheck_Status(); // Is the end of the shutdown loop, which feeds both coils, live?
    const bool dipped = powerDipped;
    powerDipped = false;

    checkCoil(&posCoil, isPosContactorCommandedClosed(), powered, dipped, posAmps);
    checkCoil(&negCoil, isNegContactorCommandedClosed(), powered, dipped, negAmps);
}
