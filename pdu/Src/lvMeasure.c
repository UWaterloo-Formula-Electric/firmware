/**
 *******************************************************************************
 * @file    lvMeasure.c
 * @author	Jacky Lim / Ayaan / Emad
 * @date    Oct 2024 / Dec 2026
 *
 * Measures the LV power system on ADC1 and does what powerSupervisor.c decides, see lvMeasure.h.
 * ADC1 converts the 11 sense lines and the MCU's internal reference non-stop into a DMA buffer (set up in CubeMX,
 * started and restarted by adcStream.c), so this only has to average the buffer every 20 ms.
 *******************************************************************************
 */
#include "lvMeasure.h"

#include <math.h>
#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"
#include "adc.h"
#include "adcStream.h"
#include "bootSafety.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "loadChannels.h"
#include "loadSensor.h"
#include "lvReport.h"
#include "pdu_can.h"
#include "pdu_dtc.h"
#include "tempSensor.h"
#include "watchdog.h"

#define ADC1_VREFINT_INDEX      NUM_ADC1_CHANNELS           // internal reference, converted after the 11 pins
#define ADC1_NUM_CONVERSIONS    (NUM_ADC1_CHANNELS + 1)
#define ADC1_SCANS_BUFFERED     32                          // averaged for every reading, 7.6 ms of samples
#define ADC1_DMA_LENGTH         (ADC1_SCANS_BUFFERED * ADC1_NUM_CONVERSIONS)
#define ADC1_SETTLE_MS          10      // time to fill the buffer once after a (re)start
#define ADC1_STALL_CYCLES       3       // cycles in a row with no DMA progress before ADC1 is restarted
#define ADC_FAULT_FLAG_MS       200     // no usable data for this long sets PDU_POWER_FLAG_ADC_FAULT

#define NUM_POWER_READINGS      (IMon_Lipo_Channel + 1)     // the voltages and currents, the thermistors come after them
#define LV_FILTER_ALPHA         0.25f   // how much of each new reading goes into the filtered value, about 70 ms

#define VREFINT_CAL_TYPICAL     1502    // counts the internal 1.21 V reference reads when VREF+ is 3.3 V
#define VREFINT_CAL_MIN         1400
#define VREFINT_CAL_MAX         1600
#define VREFINT_MIN_COUNTS      500.0f  // below this the conversion itself is broken
#define VREF_FILTER_ALPHA       0.1f

// A path's fault pin is ignored while the path is off, and for this long after. C220 keeps the LiPo path off for seconds
#define LIPO_FLT_MASK_AFTER_CLOSE_MS    15000
#define DCDC_FLT_MASK_AFTER_CLOSE_MS    500

#define CUTOFF_DTC_LEAD_MS      10      // the cutoff DTC goes out this long before the boards that log it lose power

#define PACK_THERMISTOR_REQUIRED    (NTC_PACK_ENABLED && !NTC_PACK_OPTIONAL)

_Static_assert((PS_STARTUP_NO_ADC_MS + PS_PACK_SENSOR_FAULT_MS) < LV_STARTUP_BACKUP_RELEASE_MS,
               "the start-up check must finish before the backup release");

typedef struct {
    float zeroCounts;       // ADC counts at 0 V or 0 A
    float countsPerUnit;    // ADC counts per volt or amp
} ReadingScale_t;

static const ReadingScale_t READING_SCALE[NUM_POWER_READINGS] = {
    [V_Bus_Channel]     = { 0.0f,                     ADC1_TO_VOLTS_DIVIDER },
    [V_DCDC_Channel]    = { 0.0f,                     ADC1_TO_VOLTS_DIVIDER },
    [V_Lipo_Channel]    = { 0.0f,                     ADC1_TO_VOLTS_DIVIDER },
    [I_DCDC_Channel]    = { ADC1_CURRENT_ZERO_COUNTS, ADC1_TO_AMPS_DIVIDER },
    [I_Lipo_Channel]    = { ADC1_CURRENT_ZERO_COUNTS, ADC1_TO_AMPS_DIVIDER },
    [IMon_DCDC_Channel] = { 0.0f,                     ADC1_IMON_TO_AMPS_DIVIDER },
    [IMon_Lipo_Channel] = { 0.0f,                     ADC1_IMON_TO_AMPS_DIVIDER },
};

const char *diagnosticChannelNames[] = {
                                "Bus Voltage [V]",
                                "DCDC Voltage [V]",
                                "Lipo Voltage [V]",
                                "DCDC Current [A]",
                                "Lipo Current [A]",
                                "DCDC IMON [A]",
                                "Lipo IMON [A]",
                                "FET D NTC [C]",
                                "FET B NTC [C]",
                                "Charger NTC [C]",
                                "Lipo Thermistor [C]" };

volatile uint32_t ADC1_Buffer[NUM_ADC1_CHANNELS];
busMeas_u busResults;

static volatile uint32_t adc1Dma[ADC1_DMA_LENGTH];
static AdcStream_t adc1Stream = {
    .hadc = &ADC1_HANDLE,
    .buffer = (void *)adc1Dma,
    .length = ADC1_DMA_LENGTH,
    .settleMs = ADC1_SETTLE_MS,
    .stallLimit = ADC1_STALL_CYCLES,
};
static volatile bool adcDataValid = false;
static uint32_t adcInvalidMs = 0;               // how long there has been no usable data

static volatile uint32_t adc1VrefintCounts = 0;
static uint16_t vrefintCal = VREFINT_CAL_TYPICAL;
static float vrefMv = VREF_NOMINAL_MV;          // measured VREF+, filtered
static bool vrefFault = false;                  // VREF+ is off, the readings are being corrected

static volatile bool startupCheckDone = false;  // the supervisor has checked the battery and released the loads
static volatile bool lipoPathForcedOpen = false;
static LvPowerStatus_t powerStatus;             // copy for other tasks, see lvGetPowerStatus()

// Every MCU has its own factory measured value for the internal reference
static void readVrefintCal(void)
{
    uint16_t cal = *VREFINT_CAL_ADDR_CMSIS;
    if ((cal >= VREFINT_CAL_MIN) && (cal <= VREFINT_CAL_MAX)) {
        vrefintCal = cal;
    } else {
        ERROR_PRINT("VREFINT calibration value %u is not plausible, using %u\n", cal, VREFINT_CAL_TYPICAL);
    }
}

static void reportAdcRestart(TickType_t now)
{
    static bool dtcSent = false;
    static TickType_t lastDtcTick = 0;

    if (!dtcSent || ((now - lastDtcTick) >= pdMS_TO_TICKS(LV_ADC_RESTART_DTC_PERIOD_MS))) {    // at most every 10 s
        dtcSent = true;
        lastDtcTick = now;
        ERROR_PRINT("ADC1 stopped converting, restarted (%lu times since boot)\n", adc1Stream.restarts);
        sendDTC_WARNING_PDU_ADC_Restarted(1);
    }
}

// Averages the DMA buffer for every channel. Returns false if ADC1 has no new samples
static bool readAdc(float counts[ADC1_NUM_CONVERSIONS], TickType_t now)
{
    bool restarted = false;
    bool fresh = adcStreamService(&adc1Stream, &restarted);
    if (restarted) {
        reportAdcRestart(now);
    }
    if (!fresh) {    // ADC1 stopped or just restarted, the buffer has old samples
        return false;
    }

    for (int i = 0; i < ADC1_NUM_CONVERSIONS; i++) {
        uint32_t sum = 0;
        for (int scan = 0; scan < ADC1_SCANS_BUFFERED; scan++) {
            sum += adc1Dma[(scan * ADC1_NUM_CONVERSIONS) + i] & 0x0FFF;    // samples are stored one scan after the other
        }
        counts[i] = (float)sum / ADC1_SCANS_BUFFERED;
    }

    for (int i = 0; i < NUM_ADC1_CHANNELS; i++) {
        ADC1_Buffer[i] = counts[i] + 0.5f;    // +0.5 rounds to the nearest count. Used by tempSensor.c and the CLI
    }
    adc1VrefintCounts = counts[ADC1_VREFINT_INDEX] + 0.5f;
    return true;
}

// Works out VREF+ from the internal reference. Returns false if it is too far off to use any reading
static bool measureVref(float vrefintCounts)
{
    static bool seeded = false;

    if (vrefintCounts < VREFINT_MIN_COUNTS) {    // the ADC isn't converting properly
        return false;
    }

    float measuredMv = VREF_NOMINAL_MV * vrefintCal / vrefintCounts;    // a low VREF+ makes the internal reference read high
    if ((measuredMv < VREF_VALID_MIN_MV) || (measuredMv > VREF_VALID_MAX_MV)) {
        seeded = false;
        return false;
    }

    if (seeded) {
        vrefMv += VREF_FILTER_ALPHA * (measuredMv - vrefMv);
    } else {    // first good reading, start from it
        vrefMv = measuredMv;
        seeded = true;
    }
    return true;
}

static void checkVrefFault(void)
{
    static uint32_t changeMs = 0;

    float errorMv = fabsf(vrefMv - VREF_NOMINAL_MV);
    bool shouldChange = vrefFault ? (errorMv < VREF_FAULT_CLEAR_MV) : (errorMv > VREF_FAULT_MV);    // recovered, or went bad
    changeMs = shouldChange ? (changeMs + LV_MEASURE_PERIOD_MS) : 0;
    if (changeMs < VREF_FAULT_MS) {    // has to last 1 s
        return;
    }

    changeMs = 0;
    vrefFault = !vrefFault;
    if (vrefFault) {
        ERROR_PRINT("ADC reference is at %lu mV, not 3300: readings are being corrected\n", (uint32_t)vrefMv);
        sendDTC_WARNING_PDU_ADC_Reference_Fault((uint32_t)vrefMv);
    } else {
        DEBUG_PRINT("ADC reference back at %lu mV\n", (uint32_t)vrefMv);
    }
}

// Converts the voltages and currents, and filters them into busResults
static void filterReadings(const float *counts, bool startOver)
{
    float correction = vrefFault ? (vrefMv / VREF_NOMINAL_MV) : 1.0f;

    for (int i = 0; i < NUM_POWER_READINGS; i++) {
        float *filtered = &busResults.busMeas_a[i];
        float sample = ((counts[i] - READING_SCALE[i].zeroCounts) / READING_SCALE[i].countsPerUnit) * correction;
        if (sample < 0.0f) {    // noise around 0
            sample = 0.0f;
        }
        *filtered = startOver ? sample : (*filtered + (LV_FILTER_ALPHA * (sample - *filtered)));
    }
    busResults.meas_s.I_Main_A = busResults.meas_s.I_DCDC_Channel_A + busResults.meas_s.I_Lipo_Channel_A;
}

static float ntcTemp(BoardNtc_t ntc)
{
    NtcReading_t reading;
    return tempSensorGetNtc(ntc, &reading) ? reading.tempC : TEMP_INVALID_C;
}

// Updates busResults. Returns false if ADC1 has no usable data, the voltages and currents then keep their last values
static bool updateMeasurements(TickType_t now)
{
    static bool wasValid = false;
    float counts[ADC1_NUM_CONVERSIONS];

    bool valid = readAdc(counts, now) && measureVref(counts[ADC1_VREFINT_INDEX]);
    if (valid) {
        checkVrefFault();
        filterReadings(counts, !wasValid);    // after a gap start from the new readings, not the old ones
        adcInvalidMs = 0;
    } else if (adcInvalidMs < ADC_FAULT_FLAG_MS) {    // stop counting at the limit
        adcInvalidMs += LV_MEASURE_PERIOD_MS;
    }
    wasValid = valid;
    adcDataValid = valid;

    busResults.meas_s.NTC_FET_D_Channel_C = ntcTemp(BoardNtc_FET_D);    // converted by tempSensor.c
    busResults.meas_s.NTC_FET_B_Channel_C = ntcTemp(BoardNtc_FET_B);
    busResults.meas_s.NTC_Charger_Channel_C = ntcTemp(BoardNtc_Charger);
    busResults.meas_s.Lipo_Therm_Channel_C = ntcTemp(BoardNtc_Pack);
    return valid;
}

// Counts down to 0 once the path is on again. The fault pin is ignored until then
static uint32_t updateFltMask(uint32_t maskMs, bool pathOff, uint32_t maskAfterCloseMs)
{
    if (pathOff) {    // start over for as long as it is off
        return maskAfterCloseMs;
    }
    return (maskMs > LV_MEASURE_PERIOD_MS) ? (maskMs - LV_MEASURE_PERIOD_MS) : 0;
}

// Collects everything powerSupervisor.c needs to decide
static void fillInputs(PsInputs_t *in, LvPowerStatus_t *status, TickType_t now)
{
    static uint32_t dcdcFltMaskMs = 0;
    static uint32_t lipoFltMaskMs = 0;
    const busMeas_t *meas = &busResults.meas_s;

    status->dcdcPathOff = READ_DCDC_PATH_DISCONNECTED;    // only used for bench tests, "path" CLI command
    status->dcdcFltPin = (READ_DCDC_FLT_PIN == GPIO_PIN_RESET);
    status->lipoFltPin = (READ_LIPO_FLT_PIN == GPIO_PIN_RESET);
    dcdcFltMaskMs = updateFltMask(dcdcFltMaskMs, status->dcdcPathOff, DCDC_FLT_MASK_AFTER_CLOSE_MS);
    lipoFltMaskMs = updateFltMask(lipoFltMaskMs, READ_LIPO_PATH_DISCONNECTED, LIPO_FLT_MASK_AFTER_CLOSE_MS);

    in->nowMs = now * portTICK_PERIOD_MS;
    in->valid = status->adcValid;
    in->vBus = meas->V_Bus_Channel_V;
    in->vDcdc = status->dcdcPathOff ? 0.0f : meas->V_DCDC_Channel_V;    // can't supply anything with its path off
    in->vLipo = meas->V_Lipo_Channel_V;
    in->iDcdc = meas->I_DCDC_Channel_A;
    in->iLipo = meas->I_Lipo_Channel_A;
    in->dcdcFlt = status->dcdcFltPin && (dcdcFltMaskMs == 0);
    in->lipoFlt = status->lipoFltPin && (lipoFltMaskMs == 0);
    in->hvOn = (HV_Power_State == HV_Power_State_On);

    in->packTempC = meas->Lipo_Therm_Channel_C;
    in->packTempValid = (in->packTempC != TEMP_INVALID_C);
    in->packSensorRequired = PACK_THERMISTOR_REQUIRED;
    in->pathTempC = fmaxf(meas->NTC_FET_D_Channel_C, meas->NTC_FET_B_Channel_C);    // hottest of the two power path FETs
    in->pathTempValid = (in->pathTempC != TEMP_INVALID_C);    // only invalid if both are
}

// Does what powerSupervisor.c decided
static void applyDecisions(const PsOutputs_t *out, LvPowerStatus_t *status)
{
    if (out->battery != PS_BATT_STARTUP) {    // battery is checked, lvStartupBackupRelease() isn't needed anymore
        startupCheckDone = true;
    }

    // The loads go off now, powerSupervisor.c waits a bit before it opens the LiPo path
    if (lvReportCutoff(out) && !loadChannelsGetCutoff()) {    // the boards are about to lose power, let them get the DTC first
        vTaskDelay(pdMS_TO_TICKS(CUTOFF_DTC_LEAD_MS));
    }
    loadChannelsSetCutoff(out->cutoffLoads || bootSafetyLoadsHeld());    // also held off for a while after a crash
    loadChannelsSetShedLevel(out->shedLevel);

    status->lipoPathForcedOpen = lipoPathForcedOpen;
    status->lipoPathOpen = out->openLipoPath || status->lipoPathForcedOpen;    // the CLI can open it, but never force it closed
    if (status->lipoPathOpen) {
        LIPO_PATH_DISCONNECT;
    } else {
        LIPO_PATH_CONNECT;
    }
    CHARGER_DISABLE;    // never used on the car, see bsp.h

    loadChannelsService();    // turns on the next load that is waiting

    bool limitingLoads = loadChannelsGetCutoff() || (out->shedLevel != 0);
    HAL_GPIO_WritePin(DEBUG_YELLOW_LED_PORT, DEBUG_YELLOW_LED_PIN, limitingLoads ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

static uint16_t buildFlags(const PsOutputs_t *out, const LvPowerStatus_t *status)
{
    bool adcFault = (adcInvalidMs >= ADC_FAULT_FLAG_MS) || !loadSensorSenseValid();    // ADC1, or the load currents on ADC3
    uint16_t flags = 0;

    if (out->dcdcPresent)                       { flags |= PDU_POWER_FLAG_DCDC_PRESENT; }
    if (out->dcdcSupplying)                     { flags |= PDU_POWER_FLAG_DCDC_SUPPLYING; }
    if (out->lipoSupplying)                     { flags |= PDU_POWER_FLAG_LIPO_SUPPLYING; }
    if (out->dcdcPathFault)                     { flags |= PDU_POWER_FLAG_DCDC_PATH_FAULT; }
    if (out->lipoPathFault)                     { flags |= PDU_POWER_FLAG_LIPO_PATH_FAULT; }
    if (out->dcdcOvervoltage)                   { flags |= PDU_POWER_FLAG_DCDC_OVERVOLTAGE; }
    if (out->dcdcMissing)                       { flags |= PDU_POWER_FLAG_DCDC_MISSING; }
    if (status->lipoPathOpen)                   { flags |= PDU_POWER_FLAG_LIPO_PATH_OPEN; }
    if (status->dcdcPathOff)                    { flags |= PDU_POWER_FLAG_DCDC_PATH_OFF; }
    if (vrefFault)                              { flags |= PDU_POWER_FLAG_VREF_FAULT; }
    if (adcFault)                               { flags |= PDU_POWER_FLAG_ADC_FAULT; }
    if (bootSafetyOnBackupClock())              { flags |= PDU_POWER_FLAG_CLOCK_FALLBACK; }
    if (out->packTrip != PS_PACK_TEMP_OK)       { flags |= PDU_POWER_FLAG_PACK_TEMP_TRIP; }
    if (out->pathOvertemp)                      { flags |= PDU_POWER_FLAG_PATH_OVERTEMP; }
    if (status->loadsHeld)                      { flags |= PDU_POWER_FLAG_LOADS_HELD; }
    if (bootSafetyLastCrash() != CRASH_NONE)    { flags |= PDU_POWER_FLAG_WATCHDOG_RESET; }
    return flags;
}

// Fills in the rest of the status and makes it available to other tasks
static void saveStatus(const PsOutputs_t *out, LvPowerStatus_t *status)
{
    status->vrefFault = vrefFault;
    status->vrefMv = vrefMv;
    status->adcRestarts = adc1Stream.restarts;
    status->meas = busResults.meas_s;
    status->loadsHeld = loadChannelsGetCutoff();
    status->supervisorRunning = true;
    status->supervisor = *out;
    status->supervisor.events = 0;    // only valid for one cycle
    status->flags = buildFlags(out, status);

    taskENTER_CRITICAL();
    powerStatus = *status;
    taskEXIT_CRITICAL();
}

void lvMeasureTask(void *pvParameters)
{
    if (registerTaskToWatch(SENSOR_TASK_ID, pdMS_TO_TICKS(LV_MEASURE_WATCHDOG_TIMEOUT_MS), false, NULL) != HAL_OK) {
        ERROR_PRINT("Failed to register sensor task with watchdog!\n");
        Error_Handler();
    }

    static PsState_t psState;
    static LvPowerStatus_t status;
    PsInputs_t in = {0};
    PsOutputs_t out;

    psInit(&psState);
    readVrefintCal();
    if (!adcStreamStart(&adc1Stream)) {    // not fatal, readAdc() keeps trying to start it
        ERROR_PRINT("Failed to start ADC1 conversions\n");
    }

    TickType_t lastWakeTime = xTaskGetTickCount();
    while (1) {
        vTaskDelayUntil(&lastWakeTime, pdMS_TO_TICKS(LV_MEASURE_PERIOD_MS));
        TickType_t now = xTaskGetTickCount();

        // Measure
        status.adcValid = updateMeasurements(now);

        // Decide
        fillInputs(&in, &status, now);
        psStep(&psState, &in, &out);

        // Act
        applyDecisions(&out, &status);
        saveStatus(&out, &status);

        // Report
        lvReportEvents(&out, &in, now);
        lvPublishMessages(&status, now);

        watchdogTaskCheckIn(SENSOR_TASK_ID);
    }
}

void lvStartupBackupRelease(void)
{
    static bool reported = false;

    if (startupCheckDone || (HAL_GetTick() < LV_STARTUP_BACKUP_RELEASE_MS)) {    // the lvMeasure task is working, or still has time
        return;
    }

    if (!reported) {
        reported = true;
        ERROR_PRINT("Power supervisor is not running: releasing the start-up hold WITHOUT a battery check\n");
    }
    loadChannelsSetCutoff(bootSafetyLoadsHeld());

    for (int i = 0; i < NUM_PDU_CHANNELS; i++) {    // the lvMeasure task normally does this, one load at a time
        loadChannelsService();
        vTaskDelay(pdMS_TO_TICKS(LV_MEASURE_PERIOD_MS));
    }
}

void lvSetLipoPathForcedOpen(bool forcedOpen)
{
    lipoPathForcedOpen = forcedOpen;    // applyDecisions() acts on it within 20 ms
}

uint16_t lvGetAdcRaw(PDU_ADC1_Channels_t channel)
{
    if (((int)channel < 0) || (channel >= NUM_ADC1_CHANNELS)) {
        return 0;
    }
    return ADC1_Buffer[channel];
}

bool lvAdcDataValid(void)
{
    return adcDataValid;
}

void lvGetPowerStatus(LvPowerStatus_t *out)
{
    if (out == NULL) {
        return;
    }
    taskENTER_CRITICAL();
    *out = powerStatus;
    taskEXIT_CRITICAL();
}

void printRawADCVals(void)
{
    for (int i = 0; i < NUM_ADC1_CHANNELS; i++) {
        DEBUG_PRINT("%s: %lu\r\n", diagnosticChannelNames[i], ADC1_Buffer[i]);
    }
    DEBUG_PRINT("VREFINT: %lu (cal %u, VREF+ %lu mV)\r\n", adc1VrefintCounts, vrefintCal, (uint32_t)vrefMv);
}
