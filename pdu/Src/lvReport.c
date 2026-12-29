/*
 * DTCs, prints and CAN messages about the LV power system, see lvReport.h.
 */
#include "lvReport.h"

#include "bsp.h"
#include "task.h"
#include "state_machine.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "loadChannels.h"
#include "pdu_can.h"
#include "pdu_dtc.h"
#include "tempSensor.h"

#define READY_FOR_PUBLISH(TICKCOUNT, LAST_TIME, INTERVAL) ((TICKCOUNT) - (LAST_TIME) >= pdMS_TO_TICKS(INTERVAL))

// Limits of the CAN signals, a value over the limit would wrap around
#define CAN_MAX_VOLTAGE_BUS_LV          16.383f     // VoltageBusLV, 14 bit mV
#define CAN_MAX_16BIT_MILLI             65.535f     // 16 bit signals in mV / mA
#define CAN_MAX_POWER_BUS_LV            65535.0f    // PowerBusLV, 16 bit W
#define CAN_MAX_CURRENT_OUTPUT_DCDC     49.98f      // CurrentOutputDCDC, 12 bit
#define CAN_MAX_PATH_CURRENT            655.35f     // PDU_*_Path_Current, 16 bit 10 mA

// Data of the PDU_Power_Path_Fault DTC
#define PATH_FAULT_DCDC_BREAKER         1
#define PATH_FAULT_LIPO_BREAKER         2
#define PATH_FAULT_LIPO_STUCK_ON        3
#define PATH_FAULT_SOURCE               4

// Keeps a value between 0 and the limit of its CAN signal
static float clampForCan(float value, float max)
{
    if (!(value > 0.0f)) {    // negative or NaN
        return 0.0f;
    }
    return (value > max) ? max : value;
}

// Only the DTCs, lvReportEvents() prints the details afterwards
bool lvReportCutoff(const PsOutputs_t *out)
{
    bool lowBattery = out->events & PS_EVENT_CUTOFF_LOW_BATTERY;
    bool packTemp = out->events & PS_EVENT_CUTOFF_PACK_TEMP;

    if (out->events & PS_EVENT_DISCONNECT_FAILED) {    // told the LiPo to disconnect, but it still delivers current
        sendDTC_ERROR_PDU_Power_Path_Fault(PATH_FAULT_LIPO_STUCK_ON);
    }
    if (packTemp && (out->packTrip != PS_PACK_TEMP_OK)) {
        sendDTC_CRITICAL_PDU_Pack_Temp_Critical(out->packTrip);
    }

    bool losingPower = lowBattery || (packTemp && out->cutoffLoads);    // with the DCDC up a pack temp trip doesn't turn the loads off
    if (losingPower) {
        sendDTC_FATAL_LV_CUTTOFF_BOARDS_OFF();
    }
    return losingPower;
}

static void reportBattery(const PsOutputs_t *out, const PsInputs_t *in, TickType_t now)
{
    static TickType_t lastLowDtcTick = 0;

    if (out->events & PS_EVENT_STARTUP_UNCHECKED) {    // ADC1 never gave a reading
        ERROR_PRINT("Power: no usable ADC data, loads released WITHOUT a battery check\n");
    } else if (out->events & PS_EVENT_STARTUP_DONE) {
        DEBUG_PRINT("Power: start-up check done. Battery %s, source %s, LiPo %.2f V, DCDC %.2f V\n",
                    psBatteryName(out->battery), psSourceName(out->source), in->vLipo, in->vDcdc);
    }

    bool justLow = out->events & PS_EVENT_BATTERY_LOW;
    bool stillLow = (out->battery == PS_BATT_LOW) && ((now - lastLowDtcTick) >= pdMS_TO_TICKS(LV_BATTERY_LOW_DTC_PERIOD_MS));
    if (justLow) {
        ERROR_PRINT("Power: LiPo low (%.2f V), shedding loads\n", in->vLipo);
    }
    if (justLow || stillLow) {    // again every minute while it stays low
        lastLowDtcTick = now;
        sendDTC_WARNING_LV_Battery_Low();
    }

    // lvReportCutoff() already sent the DTCs for these
    if (out->events & PS_EVENT_DISCONNECT_FAILED) {
        ERROR_PRINT("Power: LiPo path is commanded OPEN but the pack still delivers %.1f A. Loads off\n", in->iLipo);
    } else if (out->events & PS_EVENT_CUTOFF_LOW_BATTERY) {
        ERROR_PRINT("Power: LiPo at %.2f V, CUT-OFF. Loads off, opening the LiPo path\n", in->vLipo);
    } else if (out->events & PS_EVENT_CUTOFF_PACK_TEMP) {
        const char *how = out->cutoffLoads ? ". Loads off first" : " (running on the DCDC)";
        if (in->packTempValid) {
            ERROR_PRINT("Power: LiPo pack %s (%.1f C), disconnecting it%s\n", psPackTempName(out->packTrip), in->packTempC, how);
        } else {    // no reading, so no temperature to print
            ERROR_PRINT("Power: LiPo pack %s, disconnecting it%s\n", psPackTempName(out->packTrip), how);
        }
    }
    if (out->events & PS_EVENT_LIPO_RECONNECTED) {
        DEBUG_PRINT("Power: LiPo reconnected (%.2f V)\n", in->vLipo);
    }
}

static void reportShedding(const PsOutputs_t *out, const PsInputs_t *in)
{
    static uint8_t lastShedLevel = 0;

    if (out->events & PS_EVENT_SHED_CHANGED) {
        DEBUG_PRINT("Power: load shed level %u (DCDC %.1f A, LiPo %.1f A, LiPo %.2f V)\n", out->shedLevel,
                    in->iDcdc, in->iLipo, in->vLipo);
        if (out->shedLevel > lastShedLevel) {    // no DTC when loads are given back
            sendDTC_WARNING_PDU_Load_Shed(out->shedLevel);
        }
    }
    lastShedLevel = out->shedLevel;
}

static void reportPowerPaths(const PsOutputs_t *out, const PsInputs_t *in)
{
    if (out->events & PS_EVENT_DCDC_PATH_FAULT) {
        ERROR_PRINT("Power: DCDC path breaker tripped\n");
        sendDTC_ERROR_PDU_Power_Path_Fault(PATH_FAULT_DCDC_BREAKER);
    }
    if (out->events & PS_EVENT_LIPO_PATH_FAULT) {
        ERROR_PRINT("Power: LiPo path breaker tripped\n");
        sendDTC_ERROR_PDU_Power_Path_Fault(PATH_FAULT_LIPO_BREAKER);
    }
    if (out->events & PS_EVENT_SOURCE_FAULT) {
        ERROR_PRINT("Power: voltages don't match the power source (bus %.2f V, DCDC %.2f V, LiPo %.2f V, LiPo %.1f A)\n",
                    in->vBus, in->vDcdc, in->vLipo, in->iLipo);
        sendDTC_ERROR_PDU_Power_Path_Fault(PATH_FAULT_SOURCE);
    }
    if (out->events & PS_EVENT_DCDC_OVERVOLTAGE) {
        ERROR_PRINT("Power: DCDC input over voltage (%.2f V)\n", in->vDcdc);
        sendDTC_ERROR_PDU_DCDC_Overvoltage();
    }
    if (out->events & PS_EVENT_DCDC_MISSING) {
        ERROR_PRINT("Power: HV is on but there is no DCDC (%.2f V at its input)\n", in->vDcdc);
        sendDTC_WARNING_DCDC_Shutoff();
    }
    if (out->events & PS_EVENT_DCDC_PRESENT) {
        DEBUG_PRINT("Power: DCDC up (%.2f V)\n", in->vDcdc);
    }
    if (out->events & PS_EVENT_DCDC_LOST) {
        DEBUG_PRINT("Power: DCDC gone (%.2f V)\n", in->vDcdc);
    }
}

void lvReportEvents(const PsOutputs_t *out, const PsInputs_t *in, TickType_t now)
{
    reportBattery(out, in, now);
    reportShedding(out, in);
    reportPowerPaths(out, in);
}

static void publishBusMeasurements(const busMeas_t *meas)
{
    VoltageBusLV = clampForCan(meas->V_Bus_Channel_V, CAN_MAX_VOLTAGE_BUS_LV);
    CurrentBusLV = clampForCan(meas->I_Main_A, CAN_MAX_16BIT_MILLI);
    PowerBusLV = clampForCan(meas->V_Bus_Channel_V * meas->I_Main_A, CAN_MAX_POWER_BUS_LV);    // P = V * I

    if (sendCAN_LV_Bus_Measurements() != HAL_OK) {
        ERROR_PRINT("Failed to send bus measurements on can!\n");
    }
}

static void publishPowerStatus(const LvPowerStatus_t *status, TickType_t now)
{
    static bool sent = false;
    static TickType_t lastTick = 0;
    static uint32_t lastState = 0;

    // Everything that should be sent right away when it changes, packed into one number so it is easy to compare
    const PsOutputs_t *supervisor = &status->supervisor;
    uint8_t shedLevel = loadChannelsGetShedLevel();
    uint32_t state = ((uint32_t)status->flags << 16) | (shedLevel << 8) | (supervisor->battery << 4) | supervisor->source;

    bool periodPassed = READY_FOR_PUBLISH(now, lastTick, LV_POWER_STATUS_PERIOD_MS);
    bool changed = (state != lastState) && READY_FOR_PUBLISH(now, lastTick, LV_POWER_STATUS_MIN_GAP_MS);
    if (sent && !periodPassed && !changed) {    // nothing new to say yet
        return;
    }
    sent = true;
    lastTick = now;
    lastState = state;

    PDU_Power_Source = supervisor->source;
    PDU_Battery_State = supervisor->battery;
    PDU_Load_Shed_Level = shedLevel;
    PDU_Pack_Temp_Trip = supervisor->packTrip;
    PDU_Power_Flags = status->flags;
    PDU_DCDC_Path_Current = clampForCan(status->meas.I_DCDC_Channel_A, CAN_MAX_PATH_CURRENT);
    PDU_Lipo_Path_Current = clampForCan(status->meas.I_Lipo_Channel_A, CAN_MAX_PATH_CURRENT);
    if (sendCAN_PDU_Power_Status() != HAL_OK) {
        ERROR_PRINT("Failed to send the PDU power status on can!\n");
    }
}

void lvPublishMessages(const LvPowerStatus_t *status, TickType_t now)
{
    static TickType_t lastBusPublish = 0;

    if (READY_FOR_PUBLISH(now, lastBusPublish, LV_BUS_PUBLISH_PERIOD_MS)) {
        lastBusPublish = now;
        publishBusMeasurements(&status->meas);
    }
    publishPowerStatus(status, now);    // decides by itself if it has to be sent
}

static void canPublishDCDCInfo(void)
{
    LvPowerStatus_t status;
    lvGetPowerStatus(&status);

    CurrentOutputDCDC = clampForCan(status.meas.I_DCDC_Channel_A, CAN_MAX_CURRENT_OUTPUT_DCDC);
    VoltageOutputDCDC = clampForCan(status.meas.V_DCDC_Channel_V, CAN_MAX_16BIT_MILLI);

    if (!status.adcValid || !status.supervisorRunning) {    // nothing measured, so the state isn't known
        Status_DCDC = Status_DCDC_Invalid;
    } else if (status.supervisor.dcdcPathFault || status.supervisor.dcdcOvervoltage) {
        Status_DCDC = Status_DCDC_Error;
    } else if (status.supervisor.dcdcPresent) {
        Status_DCDC = Status_DCDC_On;
    } else {
        Status_DCDC = Status_DCDC_Off;
    }

    if (sendCAN_PDU_DCDC_Status() != HAL_OK) {
        ERROR_PRINT("Publish DCDC status failed!\n");
    }
}

static void canPublishLipoInfo(void)
{
    LvPowerStatus_t status;
    NtcReading_t packNtc;
    lvGetPowerStatus(&status);

    LIPO_Current = clampForCan(status.meas.I_Lipo_Channel_A, CAN_MAX_16BIT_MILLI);    // discharge only, nothing flows back into it
    LIPO_Voltage = clampForCan(status.meas.V_Lipo_Channel_V, CAN_MAX_16BIT_MILLI);
    LIPO_Temp = tempSensorGetNtc(BoardNtc_Pack, &packNtc) ? packNtc.tempC : TEMP_INVALID_C;

    if (sendCAN_PDU_Lipo_Info() != HAL_OK) {
        ERROR_PRINT("Publish LIPO status failed!\n");
    }
}

static void canPublishChargingStatus(void)
{
    Charging_Lipo_Status = 0;    // the charger is never used on the car, see CHARGER_DISABLE in bsp.h
    sendCAN_PDU_Charging_Lipo_Status();
}

// Boolean car states for telemetry dashboard
static void canPublishCarState(void)
{
    CarStateIsLV = fsmGetState(&mainFsmHandle) == STATE_Boards_On;
    CarStateIsHV = HV_Power_State;
    CarStateIsEM = fsmGetState(&mainFsmHandle) == STATE_Motors_On;
    if (sendCAN_PDU_Car_State() != HAL_OK) {
        ERROR_PRINT("Failed to send the car state on the CAN bus!\n");
    }
}

void canPublishTask(void const * argument)
{
    TickType_t xLastWakeTime = xTaskGetTickCount();
    TickType_t lastPublish1s = 0;
    TickType_t lastPublish5s = 0;
    TickType_t lastPublish10s = 0;

    while (1) {
        TickType_t now = xTaskGetTickCount();

        if (READY_FOR_PUBLISH(now, lastPublish1s, 1000)) {
            canPublishCarState();
            lastPublish1s = now;
        }
        if (READY_FOR_PUBLISH(now, lastPublish5s, 5000)) {
            canPublishDCDCInfo();
            canPublishLipoInfo();
            lastPublish5s = now;
        }
        if (READY_FOR_PUBLISH(now, lastPublish10s, 10000)) {
            canPublishChargingStatus();
            lastPublish10s = now;
        }

        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(PDU_PUBLISH_PERIOD_MS));
    }
}
