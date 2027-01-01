/**
 *****************************************************************************
 * @file    coilMonitor.c
 * @brief   Checks the contactor coil currents
 * @details Compares each coil's current with what its contactor was told to do:
 *
 *              Told to close              Told to open
 *    0   to 0.2 A  coil not powered  FATAL     ok
 *    0.2 to 0.7 A  low               warning   coil still on  FATAL
 *    0.7 to 1.5 A  ok                          coil still on  FATAL
 *    1.5 to 1.6 A  high              warning   coil still on  FATAL
 *    above 1.6 A   shorted           FATAL     coil still on  FATAL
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

// These limits are for the LEV200: 11 ohm coil, about 1.1 A at 12 V
// TODO: confirm the 2027 contactor. One with an economizer (e.g. AEV250-M, about 0.13 A) holds with much less current,
// so with these limits a healthy one would read as not powered and take HV down
// TODO: tune on the car. The current changes with the 12V supply and the coil temperature
#define COIL_ON_MIN_AMPS 0.2f
#define COIL_LOW_AMPS 0.7f
#define COIL_HIGH_AMPS 1.5f
#define COIL_SHORT_AMPS 1.6f    // The current sense tops out at 1.65 A

// All in samples, CONTACTOR_SENSE_PERIOD (100 ms) apart
#define COIL_SETTLE_SAMPLES 2   // Ignored after the contactor or its power switches
#define COIL_BAD_SAMPLES 3      // Bad samples in a row before reporting
#define COIL_GOOD_SAMPLES 10    // Good samples in a row before the same warning can be sent again

#define COIL_FAULT_SEND_TIMEOUT_MS 50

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

/// Set once a coil stays on after its contactor was told to open
static bool coilStuckOn = false;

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
        coilStuckOn = true;
        AMS_CONT_OPEN; // Cuts the power to both coils, as this driver can't
    }
    latchContactorsOpen(); // Nothing can close again until the BMU resets
    fsmSendEventUrgent(&fsmHandle, EV_HV_Fault, COIL_FAULT_SEND_TIMEOUT_MS); // Discharges and opens the contactors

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

static void checkCoil(Coil_t *coil, bool closed, bool powered, float amps)
{
    if (closed != coil->closed || powered != coil->powered) { // Just switched, so start counting again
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

void checkContactorCoils(float posAmps, float negAmps)
{
    const bool powered = getHwCheck_Status(); // Is the end of the shutdown loop, which feeds both coils, live?

    checkCoil(&posCoil, isPosContactorCommandedClosed(), powered, posAmps);
    checkCoil(&negCoil, isNegContactorCommandedClosed(), powered, negAmps);

    // The other tasks close the AMS relay while they start up, so keep it open
    if (coilStuckOn) {
        AMS_CONT_OPEN;
    }
}
