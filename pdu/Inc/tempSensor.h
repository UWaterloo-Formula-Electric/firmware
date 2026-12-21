/**
 *******************************************************************************
 * @file    tempSensor.h
 * @author	Arham
 * @date    Oct 2024
 *
 *******************************************************************************
 */
#ifndef TEMP_SENSOR_H_
#define TEMP_SENSOR_H_

/*********************************************************************************************************************/
/*-----------------------------------------------------Includes------------------------------------------------------*/
/*********************************************************************************************************************/
#include "stm32f7xx_hal.h"
#include <stdbool.h>
#include "ntc.h"

/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/
#define TEMP_SENSOR_TASK_INTERVAL_MS            100U
// More than two periods: a pass can send several DTCs, and each one can block for 10 ms when the bus is down
#define TEMP_SENSOR_WATCHDOG_TIMEOUT_MS         500U
#define TEMP_SENSOR_CAN_PUBLISH_INTERVAL_MS     5000U
#define TEMP_SENSOR_WARNING_DTC_PERIOD_MS       60000U
#define TEMP_SENSOR_INIT_RETRY_INTERVAL_MS      5000U
#define TEMP_SENSOR_I2C_ERROR_LOG_PERIOD_MS     5000U
#define TEMP_SENSOR_I2C_TIMEOUT_MS              10U
#define TEMP_SENSOR_MAX_CONSECUTIVE_ERRORS      5U

#define TEMP_SENSOR_WARNING_HIGH_C              80.0f
#define TEMP_SENSOR_WARNING_CLEAR_C             75.0f

// Set to 0 for a thermistor that isn't mounted, it is then skipped entirely (no DTCs, logs or CAN fault flags)
#define NTC_FET_D_ENABLED                       1
#define NTC_FET_B_ENABLED                       1
#define NTC_CHARGER_ENABLED                     1
#define NTC_PACK_ENABLED                        1
// The pack thermistor plugs into J3 pins 19/20. What happens while it gives no reading (unplugged, open, shorted):
//   1  the board runs on WITHOUT pack temperature protection and says so: PDU_NTC_Sensor_Fault DTC, the pack bit in
//      Temp_NTC_Fault_Flags, LIPO_Temp = -100 and a line on the UART. A thermistor that has read open ever since
//      boot is called "not detected" in the log and in the temps command, anything else "open" or "short".
//   0  the thermistor is required: the pack is also taken off the bus, exactly as if it were too hot or too cold
//      (powerSupervisor.c). On the LiPo alone that switches the car off, and it stays off until the thermistor
//      reads again, so only use this once the thermistor has been proven on the car.
#define NTC_PACK_OPTIONAL                       1

// A pack reading below freezing is only believed if the board is not far warmer. The pack input is pulled up, so
// an unplugged or broken thermistor reads as "very cold", and the leakage of the input clamp (D902, a Schottky pair,
// worse when hot) can keep that reading under NTC_OPEN_COUNTS, where it would pass for a real temperature and trip
// the low temperature limit. By estimate (the clamp leaks about 0.5 uA at 25 C, doubling every 10 C or so, through
// R907 + R908 = 20 k) such a reading comes out some 90 C under the board, which a real pack never is. Worth one
// bench check: unplug the thermistor on a hot board and look at what the temps command shows.
#define NTC_PACK_COLD_CHECK_BELOW_C             0.0f
#define NTC_PACK_MAX_BELOW_BOARD_C              50.0f

#define NTC_HYSTERESIS_C                        3.0f
#define NTC_FAULT_DEBOUNCE_CYCLES               5U
#define NTC_ADC_INVALID_CYCLES                  10U     // no ADC data for this long: the readings are marked invalid
#define NTC_CRITICAL_DTC_PERIOD_MS              1000U

#define NTC_FET_WARN_C                          85.0f
#define NTC_FET_CRITICAL_C                      105.0f
#define NTC_CHARGER_WARN_C                      85.0f
#define NTC_CHARGER_CRITICAL_C                  105.0f
#define NTC_PACK_WARN_C                         50.0f
#define NTC_PACK_CRITICAL_C                     60.0f   // same as PS_PACK_OVERTEMP_C in powerSupervisor.h

/* P3T1755DP/Q900Z I2C definitions (A2=0, A1=0, A0=0 -> 7-bit address 0x48) */
#define P3T1755_I2C_ADDR_7BIT                   0x48U
#define P3T1755_I2C_ADDR_HAL                    (P3T1755_I2C_ADDR_7BIT << 1U)

#define P3T1755_REG_TEMP                        0x00U
#define P3T1755_REG_CONF                        0x01U

/* Conf POR default: SD=0 (continuous), TM=0 (comparator), POL=0 (active-low), F=01, R=01 (55 ms) */
#define P3T1755_CONF_DEFAULT                    0x28U
#define P3T1755_TEMP_LSB_C                      0.0625f
#define P3T1755_MIN_TEMP_C                      (-40.0f)
#define P3T1755_MAX_TEMP_C                      125.0f

/*********************************************************************************************************************/
/*------------------------------------------------Function Prototypes------------------------------------------------*/
/*********************************************************************************************************************/
HAL_StatusTypeDef tempSensorInit(void);
HAL_StatusTypeDef tempSensorReadTempC(float *tempC);
bool tempSensorGetReading(float *tempC);

// Snapshot of what the temp task last saw, for the getPduTemp CLI. Taken from the task's cached state so the CLI never
// has to touch the I2C bus.
typedef struct {
    bool haveRaw;                   // at least one successful register read since boot
    uint16_t rawReg;                // Temp register (0x00) as read: 12-bit two's complement, left aligned in 16 bits
    float convertedC;               // rawReg converted to C (no range check, so out of range values are visible)
    float cachedC;                  // last value accepted as valid (what is published on CAN)
    bool cachedValid;               // cached value is currently valid
    bool haveStatus;                // at least one read has been attempted
    HAL_StatusTypeDef lastReadStatus;   // result of the most recent read attempt
    uint32_t ageMs;                 // time since the last successful register read
    bool initialized;               // tempSensorInit() succeeded and the task is reading
} TempSensorDebug_t;

void tempSensorGetDebug(TempSensorDebug_t *out);

typedef enum {
    BoardNtc_FET_D,
    BoardNtc_FET_B,
    BoardNtc_Charger,
    BoardNtc_Pack,
    NUM_BOARD_NTCS
} BoardNtc_t;

typedef struct {
    const char *label;
    uint16_t raw;               // ADC counts
    float ohms;                 // only meaningful when status is NTC_OK
    float tempC;                // filtered, only meaningful when valid
    NtcStatus_t status;         // status of the latest sample
    bool valid;                 // filtered temperature is usable
    bool enabled;               // false if the thermistor is not mounted
    bool notFitted;             // optional thermistor that has read open ever since boot (most likely unplugged)
} NtcReading_t;

bool tempSensorGetNtc(BoardNtc_t ntc, NtcReading_t *out);

#endif /* TEMP_SENSOR_H_ */