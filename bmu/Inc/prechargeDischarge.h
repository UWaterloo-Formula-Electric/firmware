#ifndef PRECHARGEDISCHARGE_H

#define PRECHARGEDISCHARGE_H

#include "FreeRTOS.h"
#include "bsp.h"
#include "main.h"

typedef enum PCDC_Notifications_t {
    PRECHARGE_NOTIFICATION_MOTOR_CONTROLLERS,
    PRECHARGE_NOTIFICATION_CHARGER,
    DISCHARGE_NOTIFICATION,
    STOP_NOTIFICATION,
} PCDC_Notifications_t;

/*
 * Discharge constants
 */

#define DISCHARGE_MEASURE_PERIOD_MS 100
#define DISCHARGE_DONE_BUS_VOLTAGE (0.2F)
// Rules want bus below 60 V within 5s, by now its long done
#define DISCHARGE_TIMEOUT_MS 30000
// Low enough at the timeout to count as discharged
#define DISCHARGE_TIMEOUT_MAX_BUS_VOLTAGE (10.0F)

#define ZERO_CURRENT_MAX_AMPS (0.1)
#define CONTACTOR_OPEN_ZERO_CURRENT_TIMEOUT_MS 50
// Only current readings from this long after the warning count
#define ZERO_CURRENT_READING_MIN_DELAY_MS 10

/*
 * Precharge constants
 */

/*
 * The precharge resistor is two stage in hardware: 4700 R on its own, then a 1500 R is switched in
 * parallel once the bus reaches about 300 V, giving 4700 || 1500 = 1137 R
 */
#define PRECHARGE_RESISTOR_STAGE_1_OHMS (4700.0F)
#define PRECHARGE_RESISTOR_STAGE_2_OHMS (1137.0F)

// Timeouts
#define PRECHARGE_STEP_1_WAIT_TIME_MS 2000

#define PRECHARGE_STEP_2_WAIT_TIME_MS 2000
#define PRECHARGE_STEP_2_TIMEOUT 5000

#define PRECHARGE_STEP_3_WAIT_TIME_MS 2000

#define PRECHARGE_STEP_4_CURRENT_MEASURE_PERIOD_MS (1)
#define PRECHARGE_STEP_4_TIMEOUT 3000

#define PRECHARGE_STEP_5_CURRENT_MEASURE_PERIOD_MS (1)
#define PRECHARGE_STEP_5_TIMEOUT 3000

// Constants

#define VPACK (20.0F)
#define PACK_VOLTAGE_TOLERANCE_PERCENT (0.1)

#define PRECHARGE_STEP_1_VBUS_MAX_PERCENT_VPACK (0.05F)
#define PRECHARGE_STEP_1_VBATT_MAX_PERCENT_VPACK (0.05F)
#define PRECHARGE_STEP_1_CURRENT_MAX (0.200F)

#define PRECHARGE_STEP_2_VBUS_MAX_PERCENT_VPACK (0.15F)
#define PRECHARGE_STEP_2_PERCENT_VBATT_MAX (0.15)
#define PRECHARGE_STEP_2_CURRENT_MAX (0.20F)

#define PRECHARGE_STEP_3_VBUS_MAX_PERCENT_VPACK (0.15F)
#define PRECHARGE_STEP_3_VBATT_MIN_PERCENT_VPACK (0.85F)
#define PRECHARGE_STEP_3_CURRENT_MAX (0.2F)

#define PRECHARGE_STEP_4_AVERAGE (250)
#define PRECHARGE_STEP_4_DIFF_TOLERANCE (1.0F)
#define PRECHARGE_STEP_4_COMPLETE_PERCENT_VPACK (0.90F)
#define MIN_PRECHARGE_PERCENT_IDEAL_CURRENT (0.6F)

#define PRECHARGE_STEP_5_COMPLETE_PERCENT_VPACK (0.98F)
#define PRECHARGE_STEP_5_PERCENT_IDEAL_CURRENT_REQUIRED (0.8F)

// Set to 0 to skip the IBus checks in precharge steps 4 and 5 (e.g. shunt not reading)
#define PRECHARGE_CURRENT_CHECK_ENABLED (1)

/// Set from CLI so precharge works on HIL
extern bool HITL_Precharge_Mode;

void sendPcdcCommand(PCDC_Notifications_t command);
bool isPrechargeStillWanted(void);

#endif /* end of include guard: PRECHARGEDISCHARGE_H */
