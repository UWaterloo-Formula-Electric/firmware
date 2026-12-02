#ifndef CHARGER_OVERTEMP_H
#define CHARGER_OVERTEMP_H

#include <stdbool.h>
#include <stdint.h>

// What the BMU should do this loop
typedef enum {
    CHARGE_CONTINUE = 0,
    CHARGE_STOP_CHARGER_OT,   // charger says it's too hot
    CHARGE_STOP_BATTERY_OT,   // hottest cell above CELL_CHARGE_OVERTEMP_C
    CHARGE_STOP_COMMS_LOST,   // no message from charger for too long
} ChargeDecision_t;

// Memory the function keeps between loops (debounce + latch)
typedef struct {
    uint8_t chargerOtCount;   // bad readings in a row
    uint8_t batteryOtCount;
    ChargeDecision_t latched; // once not CONTINUE, stays that way
} ChargeOtState_t;

void chargeOt_reset(ChargeOtState_t *state);

ChargeDecision_t chargeOt_decide(ChargeOtState_t *state,
                                 bool chargerOverTempFlag,
                                 uint32_t msSinceChargerStatus,
                                 bool chargerStatusEverReceived,
                                 float maxCellTempC);

#endif