#ifndef CALIBRATION_H
#define CALIBRATION_H

#include <stdbool.h>
#include <stdint.h>
#include "stm32f7xx_hal.h"

// 1: throttle limits come from the EEPROM, and EM can't be enabled until a valid calibration has been saved
// 0: backup, ignore the EEPROM and use the static THROTT_A/B_LOW/HIGH definitions in brakeAndThrottle.h
#define THROTTLE_CALIBRATION_USE_EEPROM 1

// Raw ADC limits. Low/high are the raw values, not the pedal ends: A is inverted, so its 0% end is throttleAHigh
typedef struct {
    uint32_t throttleALow;
    uint32_t throttleAHigh;
    uint32_t throttleBLow;
    uint32_t throttleBHigh;
} Calibration_t;

// Limits in use. Read only outside calibration.c
extern Calibration_t calibration;

HAL_StatusTypeDef calibrationLoad(void);
bool isCalibrationValid(void);

// These return NULL on success, otherwise the reason it failed (the limits in use are then unchanged)
const char *calibrationSave(const Calibration_t *newCalibration);
const char *calibrationErase(void);
const char *calibrationCaptureReleased(void);
const char *calibrationCapturePressed(void);

#endif /* CALIBRATION_H */
