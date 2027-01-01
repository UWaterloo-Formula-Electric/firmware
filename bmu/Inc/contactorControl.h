#ifndef CONTACTOR_CONTROL_H
#define CONTACTOR_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

#include "controlStateMachine.h"

#define CONTACTOR_SENSE_PERIOD 100 // ms

typedef enum {
    CONT_NEG_SENSE_INDEX = 0,
    CONT_POS_SENSE_INDEX,
    V_GLV_SENSE_INDEX,
    NUM_CONT_THERMISTOR_INDEX,
}contactorThermistorIndex_e;

/**
 * Enum to translate between contactor open/closed and GPIO pin state
 */
typedef enum ContactorState_t {
    CONTACTOR_CLOSED = GPIO_PIN_RESET,
    CONTACTOR_OPEN = GPIO_PIN_SET,
} ContactorState_t;

void setNegContactor(ContactorState_t state);
void setPosContactor(ContactorState_t state);
void setPrechargeContactor(ContactorState_t state);
void openAllContactors();
bool isPosContactorCommandedClosed(void);
bool isNegContactorCommandedClosed(void);
bool isAnyContactorCommandedClosed(void); ///< Precharge contactor included
uint32_t msSinceContactorSwitched(void);

/// Nothing can close a contactor after this until BMU resets
void latchContactorsOpen(void);
/// forMs is how long ago latch was set
bool areContactorsLatchedOpen(uint32_t *forMs);

/*
 * AMS relay is BMS's switch in the shutdown loop, closing only lets
 * AMS reset button latch (open always needs button to be pressed)
 */
void amsRelayClose(void);
/// Open it for good (amsRelayClose does nothing after this until BMU resets)
void amsRelayLatchOpen(void);
bool isAmsRelayLatchedOpen(void);

void getContactorCurrent(float *posContCurrent, float *negContCurrent);

// MCU can't run from a supply this low
#define LV_NOT_MEASURED_VOLTS 3.0f
float getLvSupplyVolts(void);

#endif
