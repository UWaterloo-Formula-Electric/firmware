/**
  *****************************************************************************
  * @file    chargerOvertemp.c
  * @brief   Decides whether charging should continue, based on charger
  * overtemp, battery overtemp and charger comms.
  * @details Pure logic, no CAN or hardware calls, so it can be unit tested.
  * The caller passes in the latest readings every charge loop and acts on the
  * returned decision. Once a stop is returned it is latched: it keeps being
  * returned until chargeOt_reset() is called (charging restarted manually).
  ******************************************************************************
  */

#include "chargerOvertemp.h"

// INR2170-45D spec sheet: upper charging temperature Tcm = 45 C
#define CELL_CHARGE_OVERTEMP_C        45.0f
// No ChargeStatus message for this long means comms with the charger are lost
#define CHARGER_STATUS_TIMEOUT_MS     3000
// Number of bad readings in a row before stopping (filters out noise)
#define CHARGE_OT_DEBOUNCE_COUNT      3

void chargeOt_reset(ChargeOtState_t *state)
{
    state->chargerOtCount = 0;
    state->batteryOtCount = 0;
    state->latched = CHARGE_CONTINUE;
}

ChargeDecision_t chargeOt_decide(ChargeOtState_t *state,
                                 bool chargerOverTempFlag,
                                 uint32_t msSinceChargerStatus,
                                 bool chargerStatusEverReceived,
                                 float maxCellTempC)
{
    // Already stopped: stay stopped until reset (no auto-resume)
    if (state->latched != CHARGE_CONTINUE) {
        return state->latched;
    }

    // Charger never talked to us, or went quiet
    if (!chargerStatusEverReceived || msSinceChargerStatus > CHARGER_STATUS_TIMEOUT_MS) {
        state->latched = CHARGE_STOP_COMMS_LOST;
        return state->latched;
    }

    // Count bad readings in a row, a good reading resets the count
    if (chargerOverTempFlag) {
        state->chargerOtCount++;
    } else {
        state->chargerOtCount = 0;
    }

    if (maxCellTempC > CELL_CHARGE_OVERTEMP_C) {
        state->batteryOtCount++;
    } else {
        state->batteryOtCount = 0;
    }

    // Charger hot is checked first
    if (state->chargerOtCount >= CHARGE_OT_DEBOUNCE_COUNT) {
        state->latched = CHARGE_STOP_CHARGER_OT;
        return state->latched;
    }

    if (state->batteryOtCount >= CHARGE_OT_DEBOUNCE_COUNT) {
        state->latched = CHARGE_STOP_BATTERY_OT;
        return state->latched;
    }

    return CHARGE_CONTINUE;
}
