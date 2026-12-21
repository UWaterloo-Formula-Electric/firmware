/**
 *******************************************************************************
 * @file    lvMeasure.c
 * @author	Jacky Lim
 * @date    Oct 2024 (reworked Dec 2026 for the 2027 PDU)
 * @brief   Bus measurements on ADC1 and everything that acts on them.
 *
 * Every LV_MEASURE_PERIOD_MS (20 ms) the lvMeasure task:
 *   1. averages the last ADC1_SCANS_BUFFERED scans of the 11 analog inputs and the internal reference,
 *   2. checks that the ADC is still converting and that its reference is where it should be,
 *   3. gives the filtered voltages and currents to the power supervisor (powerSupervisor.c, plain C, tested on a PC),
 *   4. does what the supervisor decides: hold every load off, shed loads, open the LiPo power path,
 *   5. reports it (DTCs, LV_Bus_Measurements, PDU_Power_Status).
 *
 * How ADC1 is run (set up here at run time, on top of what CubeMX generates in adc.c):
 *   - 12 conversions per scan: the 11 pins in PDU_ADC1_Channels_t order, then VREFINT.
 *   - 480 cycle sample time on all of them (19.7 us per conversion at the 25 MHz ADC clock, 236 us per scan).
 *     The INA190 outputs are behind 10 k and only 100 pF, and VREFINT needs at least 10 us.
 *   - Software start, continuous: the ADC free runs. CubeMX has it "triggered by TIM6", but with continuous mode on
 *     the trigger only ever started the first scan, so the timer is no longer used.
 *   - DMA in circular mode into a buffer that holds exactly ADC1_SCANS_BUFFERED scans, so a channel always lands in
 *     the same slots. The buffer is simply read every 20 ms (adcStream.c: no DMA interrupts, the HAL was taking
 *     39,000 of them a second for a callback that does nothing).
 *   - If the ADC overruns or stops, adcStream.c starts it again (DTC PDU_ADC_Restarted). Until it is back the
 *     supervisor is told the measurements are not valid and holds every decision as it is.
 ******************************************************************************
 */

#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"
#include "state_machine.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "lvMeasure.h"
#include "loadSensor.h"
#include "loadChannels.h"
#include "powerSupervisor.h"
#include "bootSafety.h"
#include "adcStream.h"
#include "adc.h"
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include "pdu_can.h"
#include "pdu_dtc.h"
#include "watchdog.h"
#include "tempSensor.h"

/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/
#define READY_FOR_PUBLISH(TICKCOUNT, LAST_TIME, INTERVAL) ((TICKCOUNT) - (LAST_TIME) >= pdMS_TO_TICKS(INTERVAL))

#define ADC1_NUM_CONVERSIONS    ((uint32_t)NUM_ADC1_CHANNELS + 1U)  // the 11 pins + VREFINT
#define ADC1_VREFINT_INDEX      ((uint32_t)NUM_ADC1_CHANNELS)
#define ADC1_SCANS_BUFFERED     32U                                 // 7.6 ms of samples
#define ADC1_DMA_LENGTH         (ADC1_SCANS_BUFFERED * ADC1_NUM_CONVERSIONS)
#define ADC1_SETTLE_MS          10U     // after a (re)start: the buffer has been filled once
#define ADC1_STALL_CYCLES       3U      // DMA position unchanged this many 20 ms cycles in a row: it has stopped
#define ADC_FAULT_FLAG_MS       200U    // no usable data for this long: PDU_POWER_FLAG_ADC_FAULT

#define VREFINT_CAL_TYPICAL     1502U   // 1.21 V at VREF+ = 3.3 V
#define VREFINT_CAL_MIN         1400U
#define VREFINT_CAL_MAX         1600U
#define VREFINT_MIN_COUNTS      500.0f  // below this the conversion itself is broken
#define VREF_FILTER_ALPHA       0.1f

#define LV_FILTER_ALPHA         0.25f   // about 70 ms time constant at the 20 ms step

// The FLT pin of a power path controller is not looked at while that path is switched off by the MCU, nor for a
// while after it is switched back on: MCU_BAT_DISC holds the LiPo path off for seconds after it is released (C220).
#define LIPO_FLT_MASK_AFTER_CLOSE_MS    15000U
#define DCDC_FLT_MASK_AFTER_CLOSE_MS    500U

// In a battery cut-off the DTC is sent this long before the boards lose power, so they are still there to get it
#define CUTOFF_DTC_LEAD_MS      10U

#define TEMP_INVALID_C          (-100.0f)

// NTC_PACK_OPTIONAL 0 in tempSensor.h: a pack thermistor with no reading takes the pack off the bus
#define PACK_THERMISTOR_REQUIRED    ((NTC_PACK_ENABLED != 0) && (NTC_PACK_OPTIONAL == 0))

// At boot a required pack thermistor is waited for with the loads held off. That wait has to end before
// lvStartupBackupRelease() decides that the supervisor is not running.
_Static_assert((PS_STARTUP_NO_ADC_MS + PS_PACK_SENSOR_FAULT_MS) < LV_STARTUP_BACKUP_RELEASE_MS,
               "the start-up check must finish before the backup release");

// Limits of the CAN signals (the generated packing does not clamp, a value over the limit wraps)
#define CAN_MAX_VOLTAGE_BUS_LV          16.383f     // VoltageBusLV, 14 bit mV
#define CAN_MAX_16BIT_MILLI             65.535f     // 16 bit signals in mV / mA
#define CAN_MAX_POWER_BUS_LV            65535.0f    // PowerBusLV, 16 bit W
#define CAN_MAX_CURRENT_OUTPUT_DCDC     49.98f      // CurrentOutputDCDC, 12 bit
#define CAN_MAX_PATH_CURRENT            655.35f     // PDU_*_Path_Current, 16 bit 10 mA

/*********************************************************************************************************************/
/*-------------------------------------------------Global variables--------------------------------------------------*/
/*********************************************************************************************************************/
volatile uint32_t ADC1_Buffer[NUM_ADC1_CHANNELS];
busMeas_u busResults;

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

/*********************************************************************************************************************/
/*------------------------------------------------------State--------------------------------------------------------*/
/*********************************************************************************************************************/
typedef struct {
    float vBus;
    float vDcdc;
    float vLipo;
    float iDcdc;
    float iLipo;
    float imonDcdc;
    float imonLipo;
} LvAnalog_t;

// ADC1 writes this through the DMA, one scan after the other, for ever
static volatile uint32_t adc1Dma[ADC1_DMA_LENGTH];
static AdcStream_t adc1Stream = {
    .hadc = &ADC1_HANDLE,
    .buffer = (void *)adc1Dma,
    .length = ADC1_DMA_LENGTH,
    .settleMs = ADC1_SETTLE_MS,
    .stallLimit = ADC1_STALL_CYCLES,
};
static volatile uint32_t adc1VrefintCounts = 0U;

static uint16_t vrefintCal = VREFINT_CAL_TYPICAL;
static float vrefMv = VREF_NOMINAL_MV;
static bool vrefSeeded = false;
static bool vrefFault = false;
static uint32_t vrefFaultTimerMs = 0U;

static LvAnalog_t filt;
static bool filtSeeded = false;
static volatile bool adcDataValid = false;
static uint32_t adcInvalidMs = 0U;

static PsState_t psState;
static volatile bool startupCheckDone = false;      // the supervisor has finished its start-up check (hold released)
static volatile bool lipoPathForcedOpen = false;
static uint32_t lipoFltMaskMs = 0U;
static uint32_t dcdcFltMaskMs = 0U;
static uint8_t lastShedLevel = 0U;

// Written by the lvMeasure task, copied out under a critical section by lvGetPowerStatus()
static LvPowerStatus_t powerStatus;

/*********************************************************************************************************************/
/*-----------------------------------------------------Helpers-------------------------------------------------------*/
/*********************************************************************************************************************/
static float clampf(float value, float low, float high)
{
    if (!(value > low))     // also catches NaN
    {
        return low;
    }
    return (value > high) ? high : value;
}

static float lowPass(float previous, float sample)
{
    return previous + (LV_FILTER_ALPHA * (sample - previous));
}

/*********************************************************************************************************************/
/*-------------------------------------------------------ADC1--------------------------------------------------------*/
/*********************************************************************************************************************/
static HAL_StatusTypeDef adc1Configure(void)
{
    // Same order as PDU_ADC1_Channels_t, VREFINT last
    static const uint32_t SCAN_CHANNELS[ADC1_NUM_CONVERSIONS] = {
        ADC_CHANNEL_0, ADC_CHANNEL_1, ADC_CHANNEL_2, ADC_CHANNEL_4, ADC_CHANNEL_5, ADC_CHANNEL_6, ADC_CHANNEL_7,
        ADC_CHANNEL_11, ADC_CHANNEL_12, ADC_CHANNEL_13, ADC_CHANNEL_15, ADC_CHANNEL_VREFINT
    };

    // HAL_ADC_Init() on a handle that is already initialised only rewrites the mode bits and the scan length
    ADC1_HANDLE.Init.ScanConvMode = ADC_SCAN_ENABLE;
    ADC1_HANDLE.Init.ContinuousConvMode = ENABLE;
    ADC1_HANDLE.Init.DiscontinuousConvMode = DISABLE;
    ADC1_HANDLE.Init.ExternalTrigConv = ADC_SOFTWARE_START;
    ADC1_HANDLE.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
    ADC1_HANDLE.Init.NbrOfConversion = ADC1_NUM_CONVERSIONS;
    ADC1_HANDLE.Init.DMAContinuousRequests = ENABLE;
    ADC1_HANDLE.Init.EOCSelection = ADC_EOC_SEQ_CONV;
    if (HAL_ADC_Init(&ADC1_HANDLE) != HAL_OK)
    {
        return HAL_ERROR;
    }

    for (uint32_t i = 0U; i < ADC1_NUM_CONVERSIONS; i++)
    {
        ADC_ChannelConfTypeDef channelConfig = {0};

        channelConfig.Channel = SCAN_CHANNELS[i];
        channelConfig.Rank = i + 1U;
        channelConfig.SamplingTime = ADC_SAMPLETIME_480CYCLES;
        if (HAL_ADC_ConfigChannel(&ADC1_HANDLE, &channelConfig) != HAL_OK)     // also switches VREFINT on
        {
            return HAL_ERROR;
        }
    }

    // Factory measurement of VREFINT at VREF+ = 3.3 V
    uint16_t cal = *VREFINT_CAL_ADDR_CMSIS;
    if ((cal >= VREFINT_CAL_MIN) && (cal <= VREFINT_CAL_MAX))
    {
        vrefintCal = cal;
    }
    else
    {
        ERROR_PRINT("VREFINT calibration value %u is not plausible, using %u\n", cal, VREFINT_CAL_TYPICAL);
        vrefintCal = VREFINT_CAL_TYPICAL;
    }
    return HAL_OK;
}

/* Restarts ADC1 if it has overrun or stopped. Returns true when the buffer holds fresh data. */
static bool adc1Supervise(TickType_t now)
{
    static bool dtcSent = false;
    static TickType_t lastDtcTick = 0U;
    bool restarted = false;

    bool fresh = adcStreamService(&adc1Stream, &restarted);

    if (restarted && (!dtcSent || ((now - lastDtcTick) >= pdMS_TO_TICKS(LV_ADC_RESTART_DTC_PERIOD_MS))))
    {
        dtcSent = true;
        lastDtcTick = now;
        ERROR_PRINT("ADC1 stopped converting, restarted (%lu times since boot)\n", adc1Stream.restarts);
        sendDTC_WARNING_PDU_ADC_Restarted(1);
    }
    return fresh;
}

/* Average of every conversion over the whole DMA buffer, in counts */
static void adc1Average(float counts[ADC1_NUM_CONVERSIONS])
{
    uint32_t sums[ADC1_NUM_CONVERSIONS] = {0U};
    const volatile uint32_t *sample = adc1Dma;

    for (uint32_t scan = 0U; scan < ADC1_SCANS_BUFFERED; scan++)
    {
        for (uint32_t i = 0U; i < ADC1_NUM_CONVERSIONS; i++)
        {
            sums[i] += (*sample & 0x0FFFU);
            sample++;
        }
    }

    for (uint32_t i = 0U; i < ADC1_NUM_CONVERSIONS; i++)
    {
        counts[i] = (float)sums[i] / (float)ADC1_SCANS_BUFFERED;
    }
}

/*
 * Works out VREF+ from the internal reference. Returns false if it is so far off that the readings cannot be used.
 * *scale is what the voltage and current readings have to be multiplied with (1 unless the reference is off).
 */
static bool updateVref(float vrefintCounts, float *scale)
{
    *scale = 1.0f;

    if (vrefintCounts < VREFINT_MIN_COUNTS)
    {
        return false;
    }

    float measuredMv = (VREF_NOMINAL_MV * (float)vrefintCal) / vrefintCounts;
    if ((measuredMv < VREF_VALID_MIN_MV) || (measuredMv > VREF_VALID_MAX_MV))
    {
        vrefSeeded = false;
        return false;
    }

    if (!vrefSeeded)
    {
        vrefMv = measuredMv;
        vrefSeeded = true;
    }
    else
    {
        vrefMv += VREF_FILTER_ALPHA * (measuredMv - vrefMv);
    }

    float deviationMv = fabsf(vrefMv - VREF_NOMINAL_MV);
    bool wantChange = vrefFault ? (deviationMv < VREF_FAULT_CLEAR_MV) : (deviationMv > VREF_FAULT_MV);
    if (!wantChange)
    {
        vrefFaultTimerMs = 0U;
    }
    else
    {
        vrefFaultTimerMs += LV_MEASURE_PERIOD_MS;
        if (vrefFaultTimerMs >= VREF_FAULT_MS)
        {
            vrefFaultTimerMs = 0U;
            vrefFault = !vrefFault;
            if (vrefFault)
            {
                ERROR_PRINT("ADC reference is at %lu mV, not 3300: readings are being corrected\n", (uint32_t)vrefMv);
                sendDTC_WARNING_PDU_ADC_Reference_Fault((uint32_t)vrefMv);
            }
            else
            {
                DEBUG_PRINT("ADC reference back at %lu mV\n", (uint32_t)vrefMv);
            }
        }
    }

    if (vrefFault)
    {
        *scale = vrefMv / VREF_NOMINAL_MV;
    }
    return true;
}

/*********************************************************************************************************************/
/*-----------------------------------------------------Readers-------------------------------------------------------*/
/*********************************************************************************************************************/
void printRawADCVals(void) {
    for (int i = 0; i < NUM_ADC1_CHANNELS; i++) {
        DEBUG_PRINT("%s: %lu\r\n", diagnosticChannelNames[i], ADC1_Buffer[i]);
    }
    DEBUG_PRINT("VREFINT: %lu (cal %u, VREF+ %lu mV)\r\n", adc1VrefintCounts, vrefintCal, (uint32_t)vrefMv);
}

/* For I_DCDC, I_Lipo and the two IMON channels: filtered amps */
float readCurrent(PDU_ADC1_Channels_t channel)
{
    if ((channel < I_DCDC_Channel) || (channel > IMon_Lipo_Channel))
    {
        return 0.0f;
    }
    return busResults.busMeas_a[channel];
}

/* For V_Bus_Channel, V_Lipo_Channel, V_DCDC_Channel: filtered volts */
float readVoltage(PDU_ADC1_Channels_t channel)
{
    if (((int)channel < (int)V_Bus_Channel) || (channel > V_Lipo_Channel))
    {
        return 0.0f;
    }
    return busResults.busMeas_a[channel];
}

uint16_t lvGetAdcRaw(PDU_ADC1_Channels_t channel)
{
    if (((int)channel < 0) || (channel >= NUM_ADC1_CHANNELS))
    {
        return 0U;
    }
    return (uint16_t)ADC1_Buffer[channel];
}

bool lvAdcDataValid(void)
{
    return adcDataValid;
}

void lvGetPowerStatus(LvPowerStatus_t *out)
{
    if (out == NULL)
    {
        return;
    }
    taskENTER_CRITICAL();
    *out = powerStatus;
    taskEXIT_CRITICAL();
}

void lvSetLipoPathForcedOpen(bool forcedOpen)
{
    lipoPathForcedOpen = forcedOpen;    // acted on by the lvMeasure task within 20 ms
}

void lvStartupBackupRelease(void)
{
    static bool reported = false;

    if (startupCheckDone || (HAL_GetTick() < LV_STARTUP_BACKUP_RELEASE_MS))
    {
        return;
    }

    // The power supervisor never got through its start-up check (it finishes within 2.5 s whatever the ADC does), so
    // its task never ran or has stopped. That task checks in with the watchdog, so the fault is reported from there;
    // here the boards are given power anyway (no battery protection: the LiPo path still has its own 7.5 V UVLO).
    if (!reported)
    {
        reported = true;
        ERROR_PRINT("Power supervisor is not running: releasing the start-up hold WITHOUT a battery check\n");
    }
    loadChannelsSetCutoff(bootSafetyLoadsHeld());

    // Loads are switched on one at a time by loadChannelsService(), which the supervisor's task normally calls.
    // It is not running, so do that here too (once round all the channels, with the turn-on spacing in between).
    for (uint32_t i = 0U; i < NUM_PDU_CHANNELS; i++)
    {
        loadChannelsService();
        vTaskDelay(pdMS_TO_TICKS(LOAD_TURN_ON_SPACING_MS + 1U));
    }
}

/*********************************************************************************************************************/
/*-------------------------------------------------Supervisor glue---------------------------------------------------*/
/*********************************************************************************************************************/
static uint32_t countDown(uint32_t remainingMs)
{
    return (remainingMs > LV_MEASURE_PERIOD_MS) ? (remainingMs - LV_MEASURE_PERIOD_MS) : 0U;
}

/* Hottest of the two thermistors next to the power path FETs. false if neither has a valid reading. */
static bool pathTemperature(float *tempC)
{
    static const BoardNtc_t PATH_NTCS[] = { BoardNtc_FET_D, BoardNtc_FET_B };
    NtcReading_t reading;
    bool valid = false;

    *tempC = TEMP_INVALID_C;
    for (uint32_t i = 0U; i < (sizeof(PATH_NTCS) / sizeof(PATH_NTCS[0])); i++)
    {
        if (tempSensorGetNtc(PATH_NTCS[i], &reading) && (!valid || (reading.tempC > *tempC)))
        {
            *tempC = reading.tempC;
            valid = true;
        }
    }
    return valid;
}

static void lowBatteryDtc(TickType_t now, bool force)
{
    static bool sent = false;
    static TickType_t lastTick = 0U;

    if (force || !sent || ((now - lastTick) >= pdMS_TO_TICKS(LV_BATTERY_LOW_DTC_PERIOD_MS)))
    {
        sent = true;
        lastTick = now;
        sendDTC_WARNING_LV_Battery_Low();
    }
}

/*
 * The cut-off DTCs, sent BEFORE the loads are switched off. Everything that could record why the car went dark (VCU,
 * Motec, the radio board) is powered by this board and loses its supply in the cut-off, so the message goes out
 * first and the loads follow CUTOFF_DTC_LEAD_MS later. Returns true if the caller should wait before cutting.
 */
static bool announceCutoff(const PsOutputs_t *out)
{
    bool lowBattery = (out->events & PS_EVENT_CUTOFF_LOW_BATTERY) != 0U;
    bool packTemp = (out->events & PS_EVENT_CUTOFF_PACK_TEMP) != 0U;

    if ((out->events & PS_EVENT_DISCONNECT_FAILED) != 0U)
    {
        sendDTC_ERROR_PDU_Power_Path_Fault(3);
    }
    if (packTemp && (out->packTrip != PS_PACK_TEMP_OK))
    {
        sendDTC_CRITICAL_PDU_Pack_Temp_Critical((uint32_t)out->packTrip);
    }
    if (lowBattery || (packTemp && out->cutoffLoads))
    {
        sendDTC_FATAL_LV_CUTTOFF_BOARDS_OFF();
        return true;
    }
    return false;
}

/* DTCs and log lines for what the supervisor decided in this step */
static void reportEvents(const PsOutputs_t *out, const PsInputs_t *in, TickType_t now)
{
    uint32_t events = out->events;

    if ((events & PS_EVENT_STARTUP_UNCHECKED) != 0U)
    {
        ERROR_PRINT("Power: no usable ADC data, loads released WITHOUT a battery check\n");
    }
    else if ((events & PS_EVENT_STARTUP_DONE) != 0U)
    {
        DEBUG_PRINT("Power: start-up check done. Battery %s, source %s, LiPo %.2f V, DCDC %.2f V\n",
                    psBatteryName(out->battery), psSourceName(out->source), in->vLipo, in->vDcdc);
    }

    if ((events & PS_EVENT_BATTERY_LOW) != 0U)
    {
        ERROR_PRINT("Power: LiPo low (%.2f V), shedding loads\n", in->vLipo);
        lowBatteryDtc(now, true);
    }
    else if (out->battery == PS_BATT_LOW)
    {
        lowBatteryDtc(now, false);      // again every minute while it stays low
    }

    // The DTCs for these were already sent by announceCutoff(), before the loads went off
    if ((events & PS_EVENT_DISCONNECT_FAILED) != 0U)
    {
        ERROR_PRINT("Power: LiPo path is commanded OPEN but the pack still delivers %.1f A. Loads off\n", in->iLipo);
    }
    else if ((events & PS_EVENT_CUTOFF_LOW_BATTERY) != 0U)
    {
        ERROR_PRINT("Power: LiPo at %.2f V, CUT-OFF. Loads off, opening the LiPo path\n", in->vLipo);
    }
    else if ((events & PS_EVENT_CUTOFF_PACK_TEMP) != 0U)
    {
        const char *how = out->cutoffLoads ? ". Loads off first" : " (running on the DCDC)";
        if (in->packTempValid)
        {
            ERROR_PRINT("Power: LiPo pack %s (%.1f C), disconnecting it%s\n", psPackTempName(out->packTrip),
                        in->packTempC, how);
        }
        else
        {
            ERROR_PRINT("Power: LiPo pack %s, disconnecting it%s\n", psPackTempName(out->packTrip), how);
        }
    }
    if ((events & PS_EVENT_LIPO_RECONNECTED) != 0U)
    {
        DEBUG_PRINT("Power: LiPo reconnected (%.2f V)\n", in->vLipo);
    }

    if ((events & PS_EVENT_SHED_CHANGED) != 0U)
    {
        DEBUG_PRINT("Power: load shed level %u (DCDC %.1f A, LiPo %.1f A, LiPo %.2f V)\n", out->shedLevel,
                    in->iDcdc, in->iLipo, in->vLipo);
        if (out->shedLevel > lastShedLevel)
        {
            sendDTC_WARNING_PDU_Load_Shed(out->shedLevel);
        }
    }
    lastShedLevel = out->shedLevel;

    if ((events & PS_EVENT_DCDC_PATH_FAULT) != 0U)
    {
        ERROR_PRINT("Power: DCDC path breaker tripped\n");
        sendDTC_ERROR_PDU_Power_Path_Fault(1);
    }
    if ((events & PS_EVENT_LIPO_PATH_FAULT) != 0U)
    {
        ERROR_PRINT("Power: LiPo path breaker tripped\n");
        sendDTC_ERROR_PDU_Power_Path_Fault(2);
    }
    if ((events & PS_EVENT_DCDC_OVERVOLTAGE) != 0U)
    {
        ERROR_PRINT("Power: DCDC input over voltage (%.2f V)\n", in->vDcdc);
        sendDTC_ERROR_PDU_DCDC_Overvoltage();
    }
    if ((events & PS_EVENT_DCDC_MISSING) != 0U)
    {
        ERROR_PRINT("Power: HV is on but there is no DCDC (%.2f V at its input)\n", in->vDcdc);
        sendDTC_WARNING_DCDC_Shutoff();
    }
    if ((events & PS_EVENT_DCDC_PRESENT) != 0U)
    {
        DEBUG_PRINT("Power: DCDC up (%.2f V)\n", in->vDcdc);
    }
    if ((events & PS_EVENT_DCDC_LOST) != 0U)
    {
        DEBUG_PRINT("Power: DCDC gone (%.2f V)\n", in->vDcdc);
    }
}

static uint16_t buildFlags(const PsOutputs_t *out, bool lipoPathOpen, bool dcdcPathOff, bool adcFault)
{
    uint16_t flags = 0U;

    if (out->dcdcPresent)       { flags |= PDU_POWER_FLAG_DCDC_PRESENT; }
    if (out->dcdcSupplying)     { flags |= PDU_POWER_FLAG_DCDC_SUPPLYING; }
    if (out->lipoSupplying)     { flags |= PDU_POWER_FLAG_LIPO_SUPPLYING; }
    if (out->dcdcPathFault)     { flags |= PDU_POWER_FLAG_DCDC_PATH_FAULT; }
    if (out->lipoPathFault)     { flags |= PDU_POWER_FLAG_LIPO_PATH_FAULT; }
    if (out->dcdcOvervoltage)   { flags |= PDU_POWER_FLAG_DCDC_OVERVOLTAGE; }
    if (out->dcdcMissing)       { flags |= PDU_POWER_FLAG_DCDC_MISSING; }
    if (lipoPathOpen)           { flags |= PDU_POWER_FLAG_LIPO_PATH_OPEN; }
    if (dcdcPathOff)            { flags |= PDU_POWER_FLAG_DCDC_PATH_OFF; }
    if (vrefFault)              { flags |= PDU_POWER_FLAG_VREF_FAULT; }
    // Either ADC: ADC1 (bus measurements, the supervisor is frozen) or the load current sense path on ADC3
    if (adcFault || !loadSensorSenseValid())    { flags |= PDU_POWER_FLAG_ADC_FAULT; }
    if (bootSafetyOnFallbackClock())    { flags |= PDU_POWER_FLAG_CLOCK_FALLBACK; }
    if (out->packTrip != PS_PACK_TEMP_OK)   { flags |= PDU_POWER_FLAG_PACK_TEMP_TRIP; }
    if (out->pathOvertemp)      { flags |= PDU_POWER_FLAG_PATH_OVERTEMP; }
    if (loadChannelsGetCutoff())        { flags |= PDU_POWER_FLAG_LOADS_HELD; }
    if (bootSafetyWatchdogResetBoot())  { flags |= PDU_POWER_FLAG_WATCHDOG_RESET; }
    return flags;
}

static void publishBusMeasurements(void)
{
    float current = filt.iDcdc + filt.iLipo;

    VoltageBusLV = clampf(filt.vBus, 0.0f, CAN_MAX_VOLTAGE_BUS_LV);
    CurrentBusLV = clampf(current, 0.0f, CAN_MAX_16BIT_MILLI);
    PowerBusLV = (uint64_t)clampf(filt.vBus * current, 0.0f, CAN_MAX_POWER_BUS_LV);

    if (sendCAN_LV_Bus_Measurements() != HAL_OK)
    {
        ERROR_PRINT("Failed to send bus measurements on can!\n");
    }
}

/* PDU_Power_Status: once a second, and straight away (rate limited) when anything in it changes */
static void publishPowerStatus(const PsOutputs_t *out, uint16_t flags, TickType_t now)
{
    static bool sent = false;
    static TickType_t lastTick = 0U;
    static uint32_t lastKey = 0U;

    uint8_t shedLevel = loadChannelsGetShedLevel();
    uint32_t key = ((uint32_t)flags << 16) | ((uint32_t)shedLevel << 8) | ((uint32_t)out->battery << 4) |
                   (uint32_t)out->source;
    TickType_t since = now - lastTick;

    bool due = !sent || (since >= pdMS_TO_TICKS(LV_POWER_STATUS_PERIOD_MS)) ||
               ((key != lastKey) && (since >= pdMS_TO_TICKS(LV_POWER_STATUS_MIN_GAP_MS)));
    if (!due)
    {
        return;
    }

    PDU_Power_Source = (uint64_t)out->source;
    PDU_Battery_State = (uint64_t)out->battery;
    PDU_Load_Shed_Level = shedLevel;
    PDU_Pack_Temp_Trip = (uint64_t)out->packTrip;
    PDU_Power_Flags = flags;
    PDU_DCDC_Path_Current = clampf(filt.iDcdc, 0.0f, CAN_MAX_PATH_CURRENT);
    PDU_Lipo_Path_Current = clampf(filt.iLipo, 0.0f, CAN_MAX_PATH_CURRENT);

    sent = true;
    lastTick = now;
    lastKey = key;
    if (sendCAN_PDU_Power_Status() != HAL_OK)
    {
        ERROR_PRINT("Failed to send the PDU power status on can!\n");
    }
}

/*********************************************************************************************************************/
/*-----------------------------------------------lvMeasure Task------------------------------------------------------*/
/*********************************************************************************************************************/
void lvMeasureTask(void *pvParameters)
{
    if (registerTaskToWatch(SENSOR_TASK_ID, pdMS_TO_TICKS(LV_MEASURE_WATCHDOG_TIMEOUT_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register sensor task with watchdog!\n");
        Error_Handler();
    }

    psInit(&psState);
    memset(&filt, 0, sizeof(filt));

    // Not fatal if either fails: the loop below keeps trying to start the ADC, and without measurements the
    // supervisor releases the start-up hold by itself after PS_STARTUP_NO_ADC_MS
    if (adc1Configure() != HAL_OK)
    {
        ERROR_PRINT("Failed to configure ADC1\n");
    }
    if (!adcStreamStart(&adc1Stream))
    {
        ERROR_PRINT("Failed to start ADC1 conversions\n");
    }

    TickType_t lastWakeTime = xTaskGetTickCount();
    TickType_t lastBusPublish = lastWakeTime;

    while (1)
    {
        vTaskDelayUntil(&lastWakeTime, pdMS_TO_TICKS(LV_MEASURE_PERIOD_MS));
        TickType_t now = xTaskGetTickCount();

        /*------------------------------------------- Measure ----------------------------------------------------*/
        bool fresh = adc1Supervise(now);
        float counts[ADC1_NUM_CONVERSIONS];
        float scale = 1.0f;
        bool valid = false;

        if (fresh)
        {
            adc1Average(counts);
            for (uint32_t i = 0U; i < NUM_ADC1_CHANNELS; i++)
            {
                ADC1_Buffer[i] = (uint32_t)(counts[i] + 0.5f);      // tempSensor.c and the CLI read these
            }
            adc1VrefintCounts = (uint32_t)(counts[ADC1_VREFINT_INDEX] + 0.5f);
            valid = updateVref(counts[ADC1_VREFINT_INDEX], &scale);
        }

        if (valid)
        {
            LvAnalog_t sample;

            sample.vBus = (counts[V_Bus_Channel] / ADC1_TO_VOLTS_DIVIDER) * scale;
            sample.vDcdc = (counts[V_DCDC_Channel] / ADC1_TO_VOLTS_DIVIDER) * scale;
            sample.vLipo = (counts[V_Lipo_Channel] / ADC1_TO_VOLTS_DIVIDER) * scale;
            sample.iDcdc = ((counts[I_DCDC_Channel] - ADC1_CURRENT_ZERO_COUNTS) / ADC1_TO_AMPS_DIVIDER) * scale;
            sample.iLipo = ((counts[I_Lipo_Channel] - ADC1_CURRENT_ZERO_COUNTS) / ADC1_TO_AMPS_DIVIDER) * scale;
            sample.imonDcdc = (counts[IMon_DCDC_Channel] / ADC1_IMON_TO_AMPS_DIVIDER) * scale;
            sample.imonLipo = (counts[IMon_Lipo_Channel] / ADC1_IMON_TO_AMPS_DIVIDER) * scale;
            if (sample.iDcdc < 0.0f) { sample.iDcdc = 0.0f; }
            if (sample.iLipo < 0.0f) { sample.iLipo = 0.0f; }

            if (!filtSeeded)
            {
                filt = sample;      // first data (or first after a gap): start from it rather than from old values
                filtSeeded = true;
            }
            else
            {
                filt.vBus = lowPass(filt.vBus, sample.vBus);
                filt.vDcdc = lowPass(filt.vDcdc, sample.vDcdc);
                filt.vLipo = lowPass(filt.vLipo, sample.vLipo);
                filt.iDcdc = lowPass(filt.iDcdc, sample.iDcdc);
                filt.iLipo = lowPass(filt.iLipo, sample.iLipo);
                filt.imonDcdc = lowPass(filt.imonDcdc, sample.imonDcdc);
                filt.imonLipo = lowPass(filt.imonLipo, sample.imonLipo);
            }
            adcInvalidMs = 0U;
        }
        else
        {
            filtSeeded = false;
            if (adcInvalidMs < 0xFFFF0000U)
            {
                adcInvalidMs += LV_MEASURE_PERIOD_MS;
            }
        }
        adcDataValid = valid;

        /*------------------------------------------- Decide -----------------------------------------------------*/
        bool dcdcPathOff = READ_DCDC_PATH_DISCONNECTED;     // bench test switch ("path" CLI command)
        bool lipoPathOpen = READ_LIPO_PATH_DISCONNECTED;    // what this task commanded in the previous step
        bool dcdcFltPin = (READ_DCDC_FLT_PIN == GPIO_PIN_RESET);
        bool lipoFltPin = (READ_LIPO_FLT_PIN == GPIO_PIN_RESET);

        dcdcFltMaskMs = dcdcPathOff ? DCDC_FLT_MASK_AFTER_CLOSE_MS : countDown(dcdcFltMaskMs);
        lipoFltMaskMs = lipoPathOpen ? LIPO_FLT_MASK_AFTER_CLOSE_MS : countDown(lipoFltMaskMs);

        NtcReading_t packNtc;
        PsInputs_t in;
        PsOutputs_t out;

        memset(&in, 0, sizeof(in));
        in.nowMs = (uint32_t)now * portTICK_PERIOD_MS;
        in.valid = valid;
        in.vBus = filt.vBus;
        // With the DCDC path switched off by the test switch the DCDC is not a source, whatever is at its input
        in.vDcdc = dcdcPathOff ? 0.0f : filt.vDcdc;
        in.vLipo = filt.vLipo;
        in.iDcdc = filt.iDcdc;
        in.iLipo = filt.iLipo;
        in.dcdcFlt = dcdcFltPin && (dcdcFltMaskMs == 0U);
        in.lipoFlt = lipoFltPin && (lipoFltMaskMs == 0U);
        in.hvOn = (HV_Power_State == HV_Power_State_On);
        in.packTempValid = tempSensorGetNtc(BoardNtc_Pack, &packNtc);
        in.packTempC = in.packTempValid ? packNtc.tempC : TEMP_INVALID_C;
        in.packSensorRequired = PACK_THERMISTOR_REQUIRED;
        in.pathTempValid = pathTemperature(&in.pathTempC);

        psStep(&psState, &in, &out);
        if (out.battery != PS_BATT_STARTUP)
        {
            startupCheckDone = true;    // from here on lvStartupBackupRelease() stays out of it
        }

        /*--------------------------------------------- Act ------------------------------------------------------*/
        // Loads first: in a cut-off they are off for PS_CUTOFF_LOADS_OFF_MS before the path is opened
        if (announceCutoff(&out) && !loadChannelsGetCutoff())
        {
            vTaskDelay(pdMS_TO_TICKS(CUTOFF_DTC_LEAD_MS));
        }
        loadChannelsSetCutoff(out.cutoffLoads || bootSafetyLoadsHeld());
        loadChannelsSetShedLevel(out.shedLevel);

        bool openLipoPath = out.openLipoPath || lipoPathForcedOpen;
        if (openLipoPath)
        {
            LIPO_PATH_DISCONNECT;
        }
        else
        {
            LIPO_PATH_CONNECT;
        }

        // The charger is never enabled on the car, see CHARGER_DISABLE in bsp.h for why
        CHARGER_DISABLE;

        // Switches on loads that are waiting for the turn-on spacing, publishes PDU_ChannelStatus when it changed
        loadChannelsService();

        // Yellow LED: the PDU is holding loads off or shedding
        HAL_GPIO_WritePin(DEBUG_YELLOW_LED_PORT, DEBUG_YELLOW_LED_PIN,
                          (loadChannelsGetCutoff() || (out.shedLevel != 0U)) ? GPIO_PIN_SET : GPIO_PIN_RESET);

        /*-------------------------------------------- Report ----------------------------------------------------*/
        reportEvents(&out, &in, now);

        NtcReading_t ntc;
        busResults.meas_s.V_Bus_Channel_V = filt.vBus;
        busResults.meas_s.V_DCDC_Channel_V = filt.vDcdc;
        busResults.meas_s.V_Lipo_Channel_V = filt.vLipo;
        busResults.meas_s.I_DCDC_Channel_A = filt.iDcdc;
        busResults.meas_s.I_Lipo_Channel_A = filt.iLipo;
        busResults.meas_s.IMon_DCDC_Channel_A = filt.imonDcdc;
        busResults.meas_s.IMon_Lipo_Channel_A = filt.imonLipo;
        busResults.meas_s.NTC_FET_D_Channel_C = tempSensorGetNtc(BoardNtc_FET_D, &ntc) ? ntc.tempC : TEMP_INVALID_C;
        busResults.meas_s.NTC_FET_B_Channel_C = tempSensorGetNtc(BoardNtc_FET_B, &ntc) ? ntc.tempC : TEMP_INVALID_C;
        busResults.meas_s.NTC_Charger_Channel_C = tempSensorGetNtc(BoardNtc_Charger, &ntc) ? ntc.tempC : TEMP_INVALID_C;
        busResults.meas_s.Lipo_Therm_Channel_C = in.packTempC;
        busResults.meas_s.I_Main_A = filt.iDcdc + filt.iLipo;

        bool adcFault = (adcInvalidMs >= ADC_FAULT_FLAG_MS);
        uint16_t flags = buildFlags(&out, openLipoPath, dcdcPathOff, adcFault);

        taskENTER_CRITICAL();
        powerStatus.adcValid = valid;
        powerStatus.vrefFault = vrefFault;
        powerStatus.vrefMv = vrefMv;
        powerStatus.adcRestarts = adc1Stream.restarts;
        powerStatus.vBus = filt.vBus;
        powerStatus.vDcdc = filt.vDcdc;
        powerStatus.vLipo = filt.vLipo;
        powerStatus.iDcdc = filt.iDcdc;
        powerStatus.iLipo = filt.iLipo;
        powerStatus.imonDcdc = filt.imonDcdc;
        powerStatus.imonLipo = filt.imonLipo;
        powerStatus.dcdcFltPin = dcdcFltPin;
        powerStatus.lipoFltPin = lipoFltPin;
        powerStatus.lipoPathOpen = openLipoPath;
        powerStatus.lipoPathForcedOpen = lipoPathForcedOpen;
        powerStatus.dcdcPathOff = dcdcPathOff;
        powerStatus.loadsHeld = loadChannelsGetCutoff();
        powerStatus.supervisorRunning = true;
        powerStatus.supervisor = out;
        powerStatus.supervisor.events = 0U;
        powerStatus.flags = flags;
        taskEXIT_CRITICAL();

        if (READY_FOR_PUBLISH(now, lastBusPublish, LV_BUS_PUBLISH_PERIOD_MS))
        {
            lastBusPublish = now;
            publishBusMeasurements();
        }
        publishPowerStatus(&out, flags, now);

        watchdogTaskCheckIn(SENSOR_TASK_ID);
    }
}

/*********************************************************************************************************************/
/*-----------------------------------------------CAN Helpers---------------------------------------------------------*/
/*********************************************************************************************************************/

void canPublishDCDCInfo(void)
{
    LvPowerStatus_t status;
    lvGetPowerStatus(&status);

    CurrentOutputDCDC = clampf(status.iDcdc, 0.0f, CAN_MAX_CURRENT_OUTPUT_DCDC);
    VoltageOutputDCDC = clampf(status.vDcdc, 0.0f, CAN_MAX_16BIT_MILLI);

    // Status_DCDC uses the value table from the DBC: 0 Invalid, 1 Off, 2 On, 3 Error
    if (!status.adcValid || !status.supervisorRunning)
    {
        Status_DCDC = Status_DCDC_Invalid;
    }
    else if (status.supervisor.dcdcPathFault || status.supervisor.dcdcOvervoltage)
    {
        Status_DCDC = Status_DCDC_Error;
    }
    else if (status.supervisor.dcdcPresent)
    {
        Status_DCDC = Status_DCDC_On;
    }
    else
    {
        Status_DCDC = Status_DCDC_Off;
    }

    if (sendCAN_PDU_DCDC_Status() != HAL_OK) {
        ERROR_PRINT("Publish DCDC status failed!\n");
    }
}

void canPublishLipoInfo(void)
{
    LvPowerStatus_t status;
    lvGetPowerStatus(&status);

    /* Current through the LiPo power path only (discharge: the path is an ideal diode, nothing flows back) */
    LIPO_Current = clampf(status.iLipo, 0.0f, CAN_MAX_16BIT_MILLI);
    LIPO_Voltage = clampf(status.vLipo, 0.0f, CAN_MAX_16BIT_MILLI);

    NtcReading_t packNtc;
    LIPO_Temp = tempSensorGetNtc(BoardNtc_Pack, &packNtc) ? packNtc.tempC : TEMP_INVALID_C;    // -100 C means the sensor is invalid

    if (sendCAN_PDU_Lipo_Info() != HAL_OK) {
        ERROR_PRINT("Publish LIPO status failed!\n");
    }
}

void canPublishChargingStatus(void)
{
    // The charger is never enabled on the 2027 car (see CHARGER_DISABLE in bsp.h), so this is always 0
    Charging_Lipo_Status = 0; // 1 = charging and 0 = not charging the LIPO

    if (sendCAN_PDU_Charging_Lipo_Status() != HAL_OK) {
        // ERROR_PRINT("Publish LIPO Charging status failed!\n");
    }
}

void canPublishCarState() {
    // Boolean car states for telemetry dashboard
    CarStateIsLV = fsmGetState(&mainFsmHandle) == STATE_Boards_On;
    CarStateIsHV = HV_Power_State;
    CarStateIsEM = fsmGetState(&mainFsmHandle) == STATE_Motors_On;
    if (sendCAN_PDU_Car_State() != HAL_OK) {
        ERROR_PRINT("Failed to send the car state on the CAN bus!\n");
    }
}

void canPublishPeriod1s() {
    canPublishCarState();
}

void canPublishPeriod5s() {
    canPublishDCDCInfo();
    canPublishLipoInfo();
}

void canPublishPeriod10s() {
    canPublishChargingStatus();
}

/*********************************************************************************************************************/
/*-----------------------------------------------canPublish Task-----------------------------------------------------*/
/*********************************************************************************************************************/
void canPublishTask(void const * argument) {
    TickType_t xLastWakeTime = xTaskGetTickCount();
    uint32_t LastPublishTime_1s = 0;
    uint32_t LastPublishTime_5s = 0;
    uint32_t LastPublishTime_10s = 0;

    while (1) {
        uint32_t currentTickCount = xTaskGetTickCount();

        // Publish the car state every 1 second
        if (READY_FOR_PUBLISH(currentTickCount, LastPublishTime_1s, 1000)) {
            canPublishPeriod1s();
            LastPublishTime_1s = currentTickCount;
        }

        // Publish the PDU power states every 5 seconds
        if (READY_FOR_PUBLISH(currentTickCount, LastPublishTime_5s, 5000)) {
            canPublishPeriod5s();
            LastPublishTime_5s = currentTickCount;
        }

        // Publish the charging state every 10 seconds
        if (READY_FOR_PUBLISH(currentTickCount, LastPublishTime_10s, 10000)) {
            canPublishPeriod10s();
            LastPublishTime_10s = currentTickCount;
        }

        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(PDU_PUBLISH_PERIOD_MS));
    }
}
