/*
 * Reports the state of the LV power system: DTCs and prints when something happens, and the CAN messages.
 * The first three functions are called by the lvMeasure task every 20 ms. The slower messages have their own task,
 * canPublishTask().
 */
#ifndef LV_REPORT_H_
#define LV_REPORT_H_

#include <stdbool.h>
#include "FreeRTOS.h"
#include "lvMeasure.h"
#include "powerSupervisor.h"

#define LV_BUS_PUBLISH_PERIOD_MS        500     // LV_Bus_Measurements
#define LV_POWER_STATUS_PERIOD_MS       1000    // PDU_Power_Status, also sent when it changes ...
#define LV_POWER_STATUS_MIN_GAP_MS      100     // ... but never closer together than this
#define LV_BATTERY_LOW_DTC_PERIOD_MS    60000
#define PDU_PUBLISH_PERIOD_MS           1000

// Call before turning the loads off. Returns true if every board is about to lose power
bool lvReportCutoff(const PsOutputs_t *out);
void lvReportEvents(const PsOutputs_t *out, const PsInputs_t *in, TickType_t now);
void lvPublishMessages(const LvPowerStatus_t *status, TickType_t now);

#endif /* LV_REPORT_H_ */
