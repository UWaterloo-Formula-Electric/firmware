/**
 *******************************************************************************
 * @file    tempSensor.h
 * @author	Arham
 * @date    Oct 2024
 *
 * Reads the PDU temperatures every 100 ms: the board sensor (P3T1755, on I2C) and four thermistors (on ADC1).
 * Sends them on CAN and sends DTCs when they are too hot. The LiPo disconnect and load shedding that use these
 * readings are in powerSupervisor.c.
 *******************************************************************************
 */
#ifndef TEMP_SENSOR_H_
#define TEMP_SENSOR_H_

#include "stm32f7xx_hal.h"
#include <stdbool.h>
#include "ntc.h"

#define TEMP_SENSOR_TASK_INTERVAL_MS            100
#define TEMP_SENSOR_WATCHDOG_TIMEOUT_MS         500     // sending a DTC can block for 10 ms each when CAN is down
#define TEMP_SENSOR_CAN_PUBLISH_INTERVAL_MS     5000
#define TEMP_INVALID_C                          (-100.0f)   // reported when there is no valid reading

// Board sensor
#define TEMP_SENSOR_WARNING_HIGH_C              80.0f
#define TEMP_SENSOR_WARNING_CLEAR_C             75.0f
#define TEMP_SENSOR_WARNING_DTC_PERIOD_MS       60000
#define TEMP_SENSOR_INIT_RETRY_INTERVAL_MS      5000
#define TEMP_SENSOR_I2C_ERROR_LOG_PERIOD_MS     5000
#define TEMP_SENSOR_I2C_TIMEOUT_MS              10
#define TEMP_SENSOR_MAX_CONSECUTIVE_ERRORS      5       // failed reads in a row before I2C is reset

// Set to 0 for a thermistor that isn't mounted, it is then skipped entirely (no DTCs, logs or CAN fault flags)
#define NTC_FET_D_ENABLED                       1
#define NTC_FET_B_ENABLED                       1
#define NTC_CHARGER_ENABLED                     1
#define NTC_PACK_ENABLED                        1

// What to do if the LiPo pack thermistor (J3 pins 19/20) is unplugged or broken. Either way a DTC is sent
// 1 = keep running without pack temperature protection
// 0 = disconnect the LiPo until it reads again, which turns the car off if it is running on the LiPo
#define NTC_PACK_OPTIONAL                       1

// An unplugged pack thermistor can look like a very cold pack, so cold readings are compared to the board temperature
#define NTC_PACK_COLD_CHECK_BELOW_C             0.0f    // only check readings below this
#define NTC_PACK_MAX_BELOW_BOARD_C              50.0f   // estimate, TODO: check by unplugging it on a hot board

#define NTC_HYSTERESIS_C                        3.0f
#define NTC_FAULT_DEBOUNCE_CYCLES               5       // bad readings in a row before it is a sensor fault
#define NTC_ADC_INVALID_CYCLES                  10      // cycles without ADC data before readings are marked invalid
#define NTC_CRITICAL_DTC_PERIOD_MS              1000

#define NTC_FET_WARN_C                          85.0f
#define NTC_FET_CRITICAL_C                      105.0f  // same as PS_PATH_OVERTEMP_C in powerSupervisor.h
#define NTC_CHARGER_WARN_C                      85.0f
#define NTC_CHARGER_CRITICAL_C                  105.0f
#define NTC_PACK_WARN_C                         50.0f
#define NTC_PACK_CRITICAL_C                     60.0f   // same as PS_PACK_OVERTEMP_C in powerSupervisor.h

// P3T1755DP/Q900Z board sensor
#define P3T1755_I2C_ADDR_7BIT                   0x48    // A2 = A1 = A0 = 0
#define P3T1755_I2C_ADDR_HAL                    (P3T1755_I2C_ADDR_7BIT << 1)
#define P3T1755_REG_TEMP                        0x00
#define P3T1755_REG_CONF                        0x01
#define P3T1755_CONF_DEFAULT                    0x28    // continuous, a new conversion every 55 ms
#define P3T1755_TEMP_LSB_C                      0.0625f
#define P3T1755_MIN_TEMP_C                      (-40.0f)
#define P3T1755_MAX_TEMP_C                      125.0f

// Last board sensor read, for the getPduTemp CLI so it never has to use the I2C bus
typedef struct {
    bool haveRaw;                       // at least one successful register read since boot
    uint16_t rawReg;                    // temp register as read
    float convertedC;                   // rawReg in C, not range checked
    float cachedC;                      // last valid temperature
    bool cachedValid;
    bool haveStatus;                    // at least one read has been attempted
    HAL_StatusTypeDef lastReadStatus;
    uint32_t ageMs;                     // time since the last successful register read
    bool initialized;
} TempSensorDebug_t;

typedef enum {
    BoardNtc_FET_D,
    BoardNtc_FET_B,
    BoardNtc_Charger,
    BoardNtc_Pack,      // has to stay last, its cold check uses the readings above
    NUM_BOARD_NTCS
} BoardNtc_t;

typedef struct {
    const char *label;
    uint16_t raw;               // ADC counts
    float ohms;                 // only meaningful when status is NTC_OK
    float tempC;                // filtered, only meaningful when valid
    NtcStatus_t status;         // status of the latest sample
    bool valid;                 // tempC can be used
    bool enabled;               // false if the thermistor is not mounted
    bool notFitted;             // optional and has read open ever since boot, so most likely unplugged
} NtcReading_t;

HAL_StatusTypeDef tempSensorInit(void);
HAL_StatusTypeDef tempSensorReadTempC(float *tempC);
bool tempSensorGetReading(float *tempC);                        // board sensor, false if there is no valid reading
void tempSensorGetDebug(TempSensorDebug_t *out);
bool tempSensorGetNtc(BoardNtc_t ntc, NtcReading_t *out);       // thermistor, false if there is no valid reading

#endif /* TEMP_SENSOR_H_ */
