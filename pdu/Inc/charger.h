#ifndef CHARGER_H
#define CHARGER_H

#include "chargerRegs.h"
#include "main.h"
#include <stdbool.h>
#include <stdint.h>
#include "FreeRTOS.h"

// CE is active high: SET = charging enabled, RESET = charging disabled
#define CHARGE_ENABLE_ON           HAL_GPIO_WritePin(CHG_EN_GPIO_Port, CHG_EN_Pin, GPIO_PIN_SET)
#define CHARGE_ENABLE_OFF          HAL_GPIO_WritePin(CHG_EN_GPIO_Port, CHG_EN_Pin, GPIO_PIN_RESET)
#define CHARGER_TASK_PERIOD_MS     100 // 100 ms
#define CHARGER_STAT_DEBOUNCE_COUNT 3  // samples in a row to accept a new state: 3 x 100 ms = 300 ms
#define CHARGER_PG_GRACE_MS         3000 // CE held off for 3 s to wait for DCDC, confirmed with Tunio
#define CHARGER_POLL_EVERY_N_LOOPS (5000 / CHARGER_TASK_PERIOD_MS) // full I2C poll every 5 s
#define CHARGER_VFB_MV              1536            // datasheet default FB ref
#define CHARGER_ICHG_MA             2000            // charge current, max allowed by hardware based on R_ICHG = 8.25k (6.06 A)
#define CHARGER_ITERM_MA            250             // TODO: datasheet minimum, must be below ICHG
#define CHARGER_VRECHG_SETTING      (0x3 << 6)      // TODO: 97.6% (Li-ion recommendation); LiFePO4 uses 0x0
#define CHARGER_UPPER_TEMP_LIM      1245            // resistance ratio r/r25 = 0.4369 at 45°C, V after divide = 1.00 V, count = 4095 x 1.00 / 3.3 
#define CHARGER_LOWER_TEMP_LIM      3135            // R/R25 = 3.265 at 0°C, V after divide = 2.5 V, count = 4095 x 2.5 /3.3  
#define CHARGER_V_LIM               1271            // 12.6 V max, so 4.2 V per cell. Resistors have a 0.1 tolerances. Ref is 3V3 power supply so can be off 0.2V
#define BQ_VFB_MV_TO_REG(mv)        ((uint16_t)(((mv) - 1504) / 2))
#define BQ_CURRENT_MA_TO_REG(ma)    ((uint16_t)(((ma) / 50) << 2))   // ICHG_REG and ITERM: bits [..:2]

typedef enum {
    CHARGER_OK, // charger IC is present and responding
    CHARGER_BUS_ERROR, // I2C read failed (single attempt, no retry)
    CHARGER_WRONG_CHIP, // wrong chip ID read, mark the charger as unavailalbe, disable charging
    CHARGER_INVALID_ARG, // invalid pointer 
    CHARGER_VERIFY_MISMATCH // config readback differs from what was written 
} bqCommStatus_t;

bqCommStatus_t chargerVerifyChip(uint8_t *data);

// Writes the charger configuration, then verifies it (chargerVerifyConfig). Call at startup and
// again after the BQ watchdog expires (it resets ICHG_REG and ADC_EN). Worst case ~20 ms on a dead bus.
bqCommStatus_t chargerApplyConfig(void);

// Reads the config registers back and compares the fields that matter
bqCommStatus_t chargerVerifyConfig(void);

// two helper functions are used to decode the partand revision nubmer from the part info register
uint8_t chargerDecodeRevision(uint8_t data);

uint8_t chargerDecodePartNumber(uint8_t data);

typedef enum {
    CHARGE_IN_PROGRESS, //stat1 low, stat2 high
    CHARGE_DONE, //stat1 high, stat2 low
    CHARGE_FAULT, // stat1 low, stat2 low
    CHARGE_DISABLED //stat1 high, stat2 high
} chargerState_t;

typedef enum {
    NOT_CHARGING,
    TRICKLE_CHARGE, //below vbat short threshold, must limit charge
    PRE_CHARGE,
    FAST_CHARGE,
    TAPER_CHARGE,
    RESERVED,
    TOP_OFF_TIMER_CHARGE,
    CHARGE_COMPLETE
} chargerCycleStatus_t;

typedef struct {
    uint32_t vBat_mV;
    int32_t iBat_mA;
    uint8_t faultStatus;
    uint8_t faultFlags;
    TickType_t lastTickCount;
    chargerCycleStatus_t cycleStatus;
} chargerData_t;

void chargerDecode(uint16_t vBatRaw, uint16_t iBatRaw, uint8_t stat1,
                   uint8_t faultStat, uint8_t faultFlag, chargerData_t *out);

chargerState_t chargerGetState(uint8_t stat1Level, uint8_t stat2Level);

// Debounced state, safe to call from any task. CHARGE_FAULT if the chip is unavailable or fault latched.
chargerState_t chargerGetStableState(void);

// True if the charger IC passed startup verification.
bool chargerIsHealthy(void);

#endif  // CHARGER_H