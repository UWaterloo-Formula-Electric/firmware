/*
 * Throttle calibration: checks it, stores it in the EEPROM and captures it from the pedal
 */
#include "calibration.h"
#include <stddef.h>
#include "FreeRTOS.h"
#include "task.h"
#include "brakeAndThrottle.h"
#include "debug.h"
#include "drive_by_wire.h"
#include "eeprom.h"
#include "state_machine.h"
#include "vcu_F7_dtc.h"

#define CALIBRATION_EEPROM_ADDRESS 0x00
#define CALIBRATION_MAGIC 0x43414C42UL  // "CALB", a blank EEPROM reads 0xFFFFFFFF
#define CALIBRATION_MIN_TRAVEL 500      // Raw ADC, less than this between released and pressed isn't a full press

#define CAPTURE_SAMPLES 50
#define CAPTURE_SAMPLE_PERIOD_MS 10  // ADC scans are ~10 ms apart
#define CAPTURE_MAX_SPREAD 40        // Raw ADC, more than this between samples means the pedal was moving

// If this layout changes, change CALIBRATION_MAGIC too so data saved by older firmware is rejected
typedef struct {
    uint32_t magic;
    Calibration_t data;
    uint32_t crc;  // Of everything above
} StoredCalibration_t;

typedef struct {
    uint32_t throttleA;
    uint32_t throttleB;
} PedalCapture_t;

Calibration_t calibration = {
    .throttleALow = THROTT_A_LOW,
    .throttleAHigh = THROTT_A_HIGH,
    .throttleBLow = THROTT_B_LOW,
    .throttleBHigh = THROTT_B_HIGH,
};

static bool calibrationValid = !THROTTLE_CALIBRATION_USE_EEPROM;

static PedalCapture_t releasedCapture;
static bool releasedCaptured = false;

static uint32_t crc32(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320UL : crc >> 1;
        }
    }
    return ~crc;
}

static bool hasEnoughTravel(uint32_t low, uint32_t high)
{
    return high <= ADC_MAX_COUNT && low < high && high - low >= CALIBRATION_MIN_TRAVEL;
}

// Same checks as the _Static_asserts on the static limits in brakeAndThrottle.c: the valid range must stay clear of the
// ADC rails, or an open/shorted pot would read as valid
static bool areLimitsSane(const Calibration_t *c)
{
    return hasEnoughTravel(c->throttleALow, c->throttleAHigh)
        && hasEnoughTravel(c->throttleBLow, c->throttleBHigh)
        && c->throttleALow >= THROTT_A_FULL_SIDE_DEADZONE + THROTT_RAIL_MARGIN
        && c->throttleAHigh <= ADC_MAX_COUNT - THROTT_RAIL_MARGIN - THROTT_A_ZERO_SIDE_DEADZONE
        && c->throttleBLow >= THROTT_B_ZERO_SIDE_DEADZONE + THROTT_RAIL_MARGIN
        && c->throttleBHigh <= ADC_MAX_COUNT - THROTT_RAIL_MARGIN - THROTT_B_FULL_SIDE_DEADZONE;
}

static bool isEmEnabled(void)
{
    return fsmGetState(&VCUFsmHandle) == STATE_EM_Enable;
}

bool isCalibrationValid(void)
{
    return calibrationValid;
}

// Runs at boot in the FSM task, before the ADC starts. On failure the static limits stay in use, but only for display
// and logging: EM_Enable refuses while the calibration isn't valid
HAL_StatusTypeDef calibrationLoad(void)
{
    if (!THROTTLE_CALIBRATION_USE_EEPROM) {
        return HAL_OK;
    }

    StoredCalibration_t stored;

    if (EEPROM_Read(CALIBRATION_EEPROM_ADDRESS, (uint8_t *)&stored, sizeof(stored)) != HAL_OK) {
        ERROR_PRINT("Throttle calibration: EEPROM read failed\n");
        sendDTC_WARNING_VCU_EEPROM_Failure(EEPROM_FAIL_READ);
        return HAL_ERROR;
    }
    if (stored.magic != CALIBRATION_MAGIC) {
        ERROR_PRINT("Throttle calibration: none saved, run calThrottle\n");
        sendDTC_WARNING_VCU_Calibration_Invalid(CALIBRATION_FAIL_NONE_SAVED);
        return HAL_ERROR;
    }
    if (stored.crc != crc32((const uint8_t *)&stored, offsetof(StoredCalibration_t, crc))) {
        ERROR_PRINT("Throttle calibration: corrupted, run calThrottle\n");
        sendDTC_WARNING_VCU_Calibration_Invalid(CALIBRATION_FAIL_CORRUPTED);
        return HAL_ERROR;
    }
    if (!areLimitsSane(&stored.data)) {
        ERROR_PRINT("Throttle calibration: limits out of range, run calThrottle\n");
        sendDTC_WARNING_VCU_Calibration_Invalid(CALIBRATION_FAIL_LIMITS);
        return HAL_ERROR;
    }

    calibration = stored.data;
    calibrationValid = true;
    return HAL_OK;
}

const char *calibrationSave(const Calibration_t *newCalibration)
{
    if (!THROTTLE_CALIBRATION_USE_EEPROM) {
        return "EEPROM calibration is compiled out";
    }
    if (isEmEnabled()) {
        return "EM is enabled";
    }
    if (!areLimitsSane(newCalibration)) {
        return "limits too close together or too close to an ADC rail";
    }

    StoredCalibration_t stored = { .magic = CALIBRATION_MAGIC, .data = *newCalibration };
    stored.crc = crc32((const uint8_t *)&stored, offsetof(StoredCalibration_t, crc));

    StoredCalibration_t readBack;
    if (EEPROM_Write(CALIBRATION_EEPROM_ADDRESS, (const uint8_t *)&stored, sizeof(stored)) != HAL_OK
        || EEPROM_Read(CALIBRATION_EEPROM_ADDRESS, (uint8_t *)&readBack, sizeof(readBack)) != HAL_OK
        || memcmp(&stored, &readBack, sizeof(stored)) != 0) {
        sendDTC_WARNING_VCU_EEPROM_Failure(EEPROM_FAIL_SAVE);
        return "EEPROM write failed, saved copy may be lost";
    }

    // Other tasks read the limits, don't let them see half of the update
    const char *error = NULL;
    taskENTER_CRITICAL();
    if (isEmEnabled()) {
        error = "EM was enabled during the save, applies on reboot";
    } else {
        calibration = *newCalibration;
        calibrationValid = true;
    }
    taskEXIT_CRITICAL();
    return error;
}

// Clears the saved calibration, like a board that was never calibrated. EM is refused straight away, not only after a
// reboot. The limits in use stay as they are, for display and logging
const char *calibrationErase(void)
{
    if (!THROTTLE_CALIBRATION_USE_EEPROM) {
        return "EEPROM calibration is compiled out";
    }

    taskENTER_CRITICAL();
    bool emEnabled = isEmEnabled();
    if (!emEnabled) {
        calibrationValid = false;
    }
    taskEXIT_CRITICAL();
    if (emEnabled) {
        return "EM is enabled";
    }

    // Only this record, not EEPROM_Erase, so anything else stored later is kept
    const StoredCalibration_t blank = { 0 };
    StoredCalibration_t readBack;
    if (EEPROM_Write(CALIBRATION_EEPROM_ADDRESS, (const uint8_t *)&blank, sizeof(blank)) != HAL_OK
        || EEPROM_Read(CALIBRATION_EEPROM_ADDRESS, (uint8_t *)&readBack, sizeof(readBack)) != HAL_OK
        || memcmp(&blank, &readBack, sizeof(blank)) != 0) {
        return "EEPROM write failed, saved copy may still be there";
    }
    return NULL;
}

// Averages both pots over CAPTURE_SAMPLES. Blocks the calling task for ~0.5 s
static const char *capturePedal(PedalCapture_t *capture)
{
    uint32_t sumA = 0, sumB = 0;
    uint32_t minA = UINT32_MAX, minB = UINT32_MAX;
    uint32_t maxA = 0, maxB = 0;

    for (int i = 0; i < CAPTURE_SAMPLES; i++) {
        if (isEmEnabled()) {
            return "EM is enabled";
        }
        if (!isAdcDataFresh()) {
            return "ADC readings are stale";
        }

        // Not getThrottleA/BFiltered: their filter history is shared with the throttle task
        uint32_t a = brakeThrottleSteeringADCVals[THROTTLE_A_INDEX];
        uint32_t b = brakeThrottleSteeringADCVals[THROTTLE_B_INDEX];
        sumA += a;
        sumB += b;
        if (a < minA) minA = a;
        if (a > maxA) maxA = a;
        if (b < minB) minB = b;
        if (b > maxB) maxB = b;

        vTaskDelay(pdMS_TO_TICKS(CAPTURE_SAMPLE_PERIOD_MS));
    }

    if (maxA - minA > CAPTURE_MAX_SPREAD || maxB - minB > CAPTURE_MAX_SPREAD) {
        return "pedal moved, hold it still";
    }

    capture->throttleA = sumA / CAPTURE_SAMPLES;
    capture->throttleB = sumB / CAPTURE_SAMPLES;
    return NULL;
}

// Two explicit steps instead of tracking min/max: the pedal can be pulled back past its rest position, which would be
// recorded as 0%
const char *calibrationCaptureReleased(void)
{
    releasedCaptured = false;
    const char *error = capturePedal(&releasedCapture);
    releasedCaptured = (error == NULL);
    return error;
}

const char *calibrationCapturePressed(void)
{
    if (!releasedCaptured) {
        return "run calThrottle released first";
    }

    PedalCapture_t pressed;
    const char *error = capturePedal(&pressed);
    if (error != NULL) {
        return error;
    }

    // A falls and B rises as the pedal is pressed. If either moved the wrong way, low > high and the save rejects it
    Calibration_t newCalibration = {
        .throttleALow = pressed.throttleA,
        .throttleAHigh = releasedCapture.throttleA,
        .throttleBLow = releasedCapture.throttleB,
        .throttleBHigh = pressed.throttleB,
    };
    error = calibrationSave(&newCalibration);
    if (error == NULL) {
        releasedCaptured = false;
    }
    return error;
}
