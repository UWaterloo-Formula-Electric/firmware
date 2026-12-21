/**
 *******************************************************************************
 * @file    loadSensor.c
 * @author	Rijin + Jacky Lim / Harry and my best buddy claude
 * @date    Oct 2024 / Dec 2026
 * @brief   The driver for the load channel current sense on the 2027 PDU, and the protection that runs on it.
 *          2027 design: each switch outputs a scaled down current proportional to the load current on
 *          its IS pin (I_IS = I_load / kILIS). A 1.2k resistor turns this into a voltage (ISM_x) that
 *          is routed through two muxes to ADC3. Only enable one mux at a time.
 *
 *          Every LOAD_SENSOR_TASK_INTERVAL_MS the task reads the grounded mux input (zero reference) and then all
 *          23 channels, and for each channel:
 *            - works out the load current (0 A for a load that is switched off: an off switch still drives its
 *              sense line when something else holds its output up, which used to show up as a phantom current),
 *            - runs the protection logic (loadProtection.c, plain C, tested on a PC): tripped switch -> off, retry,
 *              lockout, and the firmware wire protection (I2t). The settings are in loadSensor.h.
 *          Then it publishes the currents and the channel diagnostics on CAN.
 *
 *          ADC3 free runs into a small DMA buffer (adcStream.c) and the last ADC3_SAMPLES_BUFFERED conversions are
 *          averaged for every reading.
 ******************************************************************************
 */

#include "loadSensor.h"

#include <stdbool.h>
#include <ctype.h>
#include <string.h>

#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"
#include "adc.h"
#include "adcStream.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "loadChannels.h"
#include "loadProtection.h"
#include "pdu_can.h"
#include "pdu_dtc.h"
#include "watchdog.h"

/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/
#define ADC3_SAMPLES_BUFFERED       16U     // 0.3 ms of samples (19.7 us per conversion)
#define ADC3_SETTLE_MS              2U      // after a (re)start: the buffer has been filled once
#define ADC3_STALL_READS            8U      // DMA position unchanged for this many readings in a row: it has stopped
#define ADC3_RESTART_DTC_PERIOD_MS  10000U
#define SENSE_INVALID_SCANS         10U     // scans in a row without a usable ADC before the readings are flagged

#define ZERO_FILTER_ALPHA           0.1f
#define DIAG_PUBLISH_PERIOD_MS      1000U
#define CAN_MAX_CHANNEL_CURRENT_A   65.535f // ChannelCurrent* signals: 16 bit mA

/*********************************************************************************************************************/
/*-------------------------------------------------Global variables--------------------------------------------------*/
/*********************************************************************************************************************/
channelMeas_u channelCurrents;
uint32_t rawADC3Buffer[NUM_PDU_CHANNELS];

/*
 * Current sense routing for every load channel (types are in loadSensor.h).
 * Derived from the 2027 PDU netlist (CurrSenseMux.SchDoc, LoadChannels.SchDoc), Dec 2026.
 *
 * HC: single channel switch, its IS goes to its own mux input, DSEL is ignored by the chip.
 * MC/LC: dual channel switch. The lower numbered load is on IN0/OUT0 (DSEL low), the higher one on IN1/OUT1
 *        (DSEL high), e.g. MC1 = OUT0, MC2 = OUT1. Both loads share one IS net and so one mux input.
 * U802 Y7 is not a load, it is the zero reference (see SENSE_ZERO_REF_* in loadSensor.h).
 */
static const LoadChannelCfg_t CHANNEL_CFG[NUM_PDU_CHANNELS] = {
    //                           mux             input  dsel            switch
    [Pump_1_Channel]      = {SENSE_MUX_U801, 0, DSEL_DONT_CARE, SWITCH_HC},    // HC1 (ISM_HC1)
    [Pump_2_Channel]      = {SENSE_MUX_U801, 1, DSEL_DONT_CARE, SWITCH_HC},    // HC2 (ISM_HC2)
    [Radiator_Channel_1]  = {SENSE_MUX_U801, 2, DSEL_DONT_CARE, SWITCH_HC},    // HC3 (ISM_HC3)
    [Radiator_Channel_2]  = {SENSE_MUX_U801, 3, DSEL_DONT_CARE, SWITCH_HC},    // HC4 (ISM_HC4)
    [DCDC_Fans_Channel]   = {SENSE_MUX_U801, 4, DSEL_DONT_CARE, SWITCH_HC},    // HC5 (ISM_HC5)
    [ACC_Fans_Channel_1]  = {SENSE_MUX_U801, 5, DSEL_DONT_CARE, SWITCH_HC},    // HC6 (ISM_HC6)
    [ACC_Fans_Channel_2]  = {SENSE_MUX_U802, 6, DSEL_DONT_CARE, SWITCH_HC},    // HC7 (ISM_HC7), on the second mux

    [VCU_Channel]         = {SENSE_MUX_U801, 6, DSEL_LOW,       SWITCH_MC},    // MC1 (ISM_MC12)
    [BMU_Channel]         = {SENSE_MUX_U801, 6, DSEL_HIGH,      SWITCH_MC},    // MC2 (ISM_MC12)
    [INV_Channel]         = {SENSE_MUX_U801, 7, DSEL_LOW,       SWITCH_MC},    // MC3 (ISM_MC34)
    [Motec_Channel]       = {SENSE_MUX_U801, 7, DSEL_HIGH,      SWITCH_MC},    // MC4 (ISM_MC34)
    [ACC_Fans_Channel_3]  = {SENSE_MUX_U802, 0, DSEL_LOW,       SWITCH_MC},    // MC5 (ISM_MC56)
    [Spare_MC6_Channel]   = {SENSE_MUX_U802, 0, DSEL_HIGH,      SWITCH_MC},    // MC6 (ISM_MC56)
    [Spare_MC7_Channel]   = {SENSE_MUX_U802, 1, DSEL_LOW,       SWITCH_MC},    // MC7 (ISM_MC78)
    [Spare_MC8_Channel]   = {SENSE_MUX_U802, 1, DSEL_HIGH,      SWITCH_MC},    // MC8 (ISM_MC78)

    [Brake_Light_Channel] = {SENSE_MUX_U802, 2, DSEL_LOW,       SWITCH_LC},    // LC1 (ISM_LC12)
    [Transponder_Channel] = {SENSE_MUX_U802, 2, DSEL_HIGH,      SWITCH_LC},    // LC2 (ISM_LC12)
    [Lap_Beacon_Channel]  = {SENSE_MUX_U802, 3, DSEL_LOW,       SWITCH_LC},    // LC3 (ISM_LC34)
    [Radio_Channel]       = {SENSE_MUX_U802, 3, DSEL_HIGH,      SWITCH_LC},    // LC4 (ISM_LC34)
    [Spare_LC5_Channel]   = {SENSE_MUX_U802, 4, DSEL_LOW,       SWITCH_LC},    // LC5 (ISM_LC56)
    [Spare_LC6_Channel]   = {SENSE_MUX_U802, 4, DSEL_HIGH,      SWITCH_LC},    // LC6 (ISM_LC56)
    [Spare_LC7_Channel]   = {SENSE_MUX_U802, 5, DSEL_LOW,       SWITCH_LC},    // LC7 (ISM_LC78)
    [Spare_LC8_Channel]   = {SENSE_MUX_U802, 5, DSEL_HIGH,      SWITCH_LC},    // LC8 (ISM_LC78)
};

// different kILIS per switch type, so different conversion factor 
static const float AMPS_PER_COUNT[NUM_SWITCH_TYPES] = {
    [SWITCH_HC] = ADC3_COUNTS_TO_AMPS(KILIS_HC),
    [SWITCH_MC] = ADC3_COUNTS_TO_AMPS(KILIS_MC),
    [SWITCH_LC] = ADC3_COUNTS_TO_AMPS(KILIS_LC),
};

static const float ZERO_CURRENT_OFFSET[NUM_SWITCH_TYPES] = {
    [SWITCH_HC] = ZERO_CURRENT_OFFSET_HC,
    [SWITCH_MC] = ZERO_CURRENT_OFFSET_MC,
    [SWITCH_LC] = ZERO_CURRENT_OFFSET_LC,
};

static const float WIRE_LIMIT_AMPS[NUM_SWITCH_TYPES] = {
    [SWITCH_HC] = LOAD_WIRE_LIMIT_HC_A,
    [SWITCH_MC] = LOAD_WIRE_LIMIT_MC_A,
    [SWITCH_LC] = LOAD_WIRE_LIMIT_LC_A,
};

static const float OPEN_LOAD_AMPS[NUM_SWITCH_TYPES] = {
    [SWITCH_HC] = LOAD_OPEN_LOAD_HC_A,
    [SWITCH_MC] = LOAD_OPEN_LOAD_MC_A,
    [SWITCH_LC] = LOAD_OPEN_LOAD_LC_A,
};

// Display names with the board reference (HCx/MCx/LCx on the 2027 PDU schematic). Same order as PDU_Channels_t.
const char *channelNames[NUM_PDU_CHANNELS] = {  [Pump_1_Channel]      = "Pump 1 (HC1)",
                                                [Pump_2_Channel]      = "Pump 2 (HC2)",
                                                [Radiator_Channel_1]  = "Rad. Fan 1 (HC3)",
                                                [Radiator_Channel_2]  = "Rad. Fan 2 (HC4)",
                                                [DCDC_Fans_Channel]   = "DCDC Fans (HC5)",
                                                [ACC_Fans_Channel_1]  = "Acc. Fans 1+2 (HC6)",
                                                [ACC_Fans_Channel_2]  = "Acc. Fans 3+4 (HC7)",
                                                [VCU_Channel]         = "VCU (MC1)",
                                                [BMU_Channel]         = "BMU + HVB (MC2)",
                                                [INV_Channel]         = "Inverter (MC3)",
                                                [Motec_Channel]       = "Motec (MC4)",
                                                [ACC_Fans_Channel_3]  = "Acc. Fan 5 (MC5)",
                                                [Spare_MC6_Channel]   = "Spare MC6",
                                                [Spare_MC7_Channel]   = "Spare MC7",
                                                [Spare_MC8_Channel]   = "Spare MC8",
                                                [Brake_Light_Channel] = "Brake Light (LC1)",
                                                [Transponder_Channel] = "Transponder (LC2)",
                                                [Lap_Beacon_Channel]  = "Lap Beacon (LC3)",
                                                [Radio_Channel]       = "Radio Board (LC4)",
                                                [Spare_LC5_Channel]   = "Spare LC5",
                                                [Spare_LC6_Channel]   = "Spare LC6",
                                                [Spare_LC7_Channel]   = "Spare LC7",
                                                [Spare_LC8_Channel]   = "Spare LC8"};

// Labels typed on the CLI (channel <label> on|off, channelCurrent <label> ...). Lowercase, no spaces.
const char *channelLabels[NUM_PDU_CHANNELS] = { [Pump_1_Channel]      = "pump1",
                                                [Pump_2_Channel]      = "pump2",
                                                [Radiator_Channel_1]  = "rad1",
                                                [Radiator_Channel_2]  = "rad2",
                                                [DCDC_Fans_Channel]   = "dcdc_fans",
                                                [ACC_Fans_Channel_1]  = "acc_fans_1_2",
                                                [ACC_Fans_Channel_2]  = "acc_fans_3_4",
                                                [VCU_Channel]         = "vcu",
                                                [BMU_Channel]         = "bmu",
                                                [INV_Channel]         = "inverter",
                                                [Motec_Channel]       = "motec",
                                                [ACC_Fans_Channel_3]  = "acc_fan_5",
                                                [Spare_MC6_Channel]   = "spare_mc6",
                                                [Spare_MC7_Channel]   = "spare_mc7",
                                                [Spare_MC8_Channel]   = "spare_mc8",
                                                [Brake_Light_Channel] = "brake_light",
                                                [Transponder_Channel] = "transponder",
                                                [Lap_Beacon_Channel]  = "lap_beacon",
                                                [Radio_Channel]       = "radio",
                                                [Spare_LC5_Channel]   = "spare_lc5",
                                                [Spare_LC6_Channel]   = "spare_lc6",
                                                [Spare_LC7_Channel]   = "spare_lc7",
                                                [Spare_LC8_Channel]   = "spare_lc8"};

// Current overrides set from the CLI (channelCurrent). While active, the reported current of that channel is the
// override instead of the measurement.
static volatile bool currentOverrideActive[NUM_PDU_CHANNELS];
static volatile float currentOverrideAmps[NUM_PDU_CHANNELS];

// ADC3 writes this through the DMA, for ever (16 bit: the DMA stream of ADC3 is set up for half words)
static volatile uint16_t adc3Dma[ADC3_SAMPLES_BUFFERED];
static AdcStream_t adc3Stream = {
    .hadc = &ADC3_HANDLE,
    .buffer = (void *)adc3Dma,
    .length = ADC3_SAMPLES_BUFFERED,
    .settleMs = ADC3_SETTLE_MS,
    .stallLimit = ADC3_STALL_READS,
};

static LpChannel_t protection[NUM_PDU_CHANNELS];
static TickType_t lastStepTick[NUM_PDU_CHANNELS];
static volatile uint8_t lastFaultChannel = 0U;      // PDU_Channel_Last_Fault: channel number + 1, 0 = none since boot

static volatile float zeroCounts = 0.0f;            // ADC path offset, measured on the grounded mux input
static bool zeroSeeded = false;
static uint32_t zeroBadScans = 0U;
static volatile bool zeroFault = false;
static uint32_t adcBadScans = 0U;
static volatile bool adcFault = false;
static bool busBlocked = false;                     // a CAN message was refused in this cycle: skip the rest of them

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

static HAL_StatusTypeDef configureAdc3(void)
{
    ADC_ChannelConfTypeDef channelConfig = {0};

    // Software start, continuous: the ADC free runs. CubeMX has it "triggered by TIM6", but with continuous mode on
    // the trigger only ever started the first conversion. HAL_ADC_Init() on a handle that is already initialised
    // only rewrites the mode bits.
    ADC3_HANDLE.Init.ScanConvMode = ADC_SCAN_DISABLE;
    ADC3_HANDLE.Init.ContinuousConvMode = ENABLE;
    ADC3_HANDLE.Init.DiscontinuousConvMode = DISABLE;
    ADC3_HANDLE.Init.ExternalTrigConv = ADC_SOFTWARE_START;
    ADC3_HANDLE.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
    ADC3_HANDLE.Init.NbrOfConversion = 1;
    ADC3_HANDLE.Init.DMAContinuousRequests = ENABLE;
    ADC3_HANDLE.Init.EOCSelection = ADC_EOC_SEQ_CONV;
    if (HAL_ADC_Init(&ADC3_HANDLE) != HAL_OK)
    {
        return HAL_ERROR;
    }

    // ADC_IS is behind 6.9k and 1 nF: the longest sample time lets the pin recover between conversions
    channelConfig.Channel = ADC_CHANNEL_3;
    channelConfig.Rank = ADC_REGULAR_RANK_1;
    channelConfig.SamplingTime = ADC_SAMPLETIME_480CYCLES;
    return HAL_ADC_ConfigChannel(&ADC3_HANDLE, &channelConfig);
}

// active low
void disableSenseMuxes(void)
{
    HAL_GPIO_WritePin(MCU_MUX_E0_N_GPIO_Port, MCU_MUX_E0_N_Pin, GPIO_PIN_SET);
    HAL_GPIO_WritePin(MCU_MUX_E1_N_GPIO_Port, MCU_MUX_E1_N_Pin, GPIO_PIN_SET);
}

// route the given mux input for the given mux to ADC3_IS
void selectMuxChannelForRead(SenseMux_t mux, uint8_t input)
{
    disableSenseMuxes(); // break before make

    GPIO_PinState muxS0 = ((input >> 0) & 1u) ? GPIO_PIN_SET : GPIO_PIN_RESET;
    GPIO_PinState muxS1 = ((input >> 1) & 1u) ? GPIO_PIN_SET : GPIO_PIN_RESET;
    GPIO_PinState muxS2 = ((input >> 2) & 1u) ? GPIO_PIN_SET : GPIO_PIN_RESET;

    HAL_GPIO_WritePin(MCU_MUX_S0_GPIO_Port, MCU_MUX_S0_Pin, muxS0);
    HAL_GPIO_WritePin(MCU_MUX_S1_GPIO_Port, MCU_MUX_S1_Pin, muxS1);
    HAL_GPIO_WritePin(MCU_MUX_S2_GPIO_Port, MCU_MUX_S2_Pin, muxS2);

    if (mux == SENSE_MUX_U801)
    {
        HAL_GPIO_WritePin(MCU_MUX_E0_N_GPIO_Port, MCU_MUX_E0_N_Pin, GPIO_PIN_RESET);
    }
    else
    {
        HAL_GPIO_WritePin(MCU_MUX_E1_N_GPIO_Port, MCU_MUX_E1_N_Pin, GPIO_PIN_RESET);
    }
}

/*
 * Waits for the sense line to settle on whatever has just been selected, then averages the ADC buffer.
 * Returns false if ADC3 has no fresh samples (it is restarted from here when it has stopped).
 */
static bool readSelected(float *counts)
{
    static bool dtcSent = false;
    static TickType_t lastDtcTick = 0U;
    bool restarted = false;

    vTaskDelay(pdMS_TO_TICKS(MUX_SETTLING_TIME_MS));

    bool fresh = adcStreamService(&adc3Stream, &restarted);
    if (restarted)
    {
        TickType_t now = xTaskGetTickCount();
        if (!dtcSent || ((now - lastDtcTick) >= pdMS_TO_TICKS(ADC3_RESTART_DTC_PERIOD_MS)))
        {
            dtcSent = true;
            lastDtcTick = now;
            ERROR_PRINT("ADC3 stopped converting, restarted (%lu times since boot)\n", adc3Stream.restarts);
            sendDTC_WARNING_PDU_ADC_Restarted(3);
        }
    }
    if (!fresh)
    {
        return false;
    }

    uint32_t sum = 0U;
    for (uint32_t i = 0U; i < ADC3_SAMPLES_BUFFERED; i++)
    {
        sum += ((uint32_t)adc3Dma[i] & 0x0FFFU);
    }
    *counts = (float)sum / (float)ADC3_SAMPLES_BUFFERED;
    return true;
}

// Sanity check of the routing table, run once at task start. Only prints, never fatal.
static void validateChannelCfg(void)
{
    for (uint8_t a = 0; a < NUM_PDU_CHANNELS; a++)
    {
        const LoadChannelCfg_t *ca = &CHANNEL_CFG[a];

        if (ca->mux >= NUM_SENSE_MUXES || ca->muxInput >= MUX_INPUTS_PER_MUX || ca->type >= NUM_SWITCH_TYPES)
        {
            ERROR_PRINT("loadSensor: channel %u has an out of range cfg\n", a);
            continue;
        }
        if (ca->mux == SENSE_ZERO_REF_MUX && ca->muxInput == SENSE_ZERO_REF_INPUT)
        {
            ERROR_PRINT("loadSensor: channel %u is on the zero reference input\n", a);
        }

        for (uint8_t b = a + 1; b < NUM_PDU_CHANNELS; b++)
        {
            const LoadChannelCfg_t *cb = &CHANNEL_CFG[b];
            if (ca->mux != cb->mux || ca->muxInput != cb->muxInput)
            {
                continue;
            }
            // same mux input is only fine if the two are told apart by DSEL
            if (ca->dsel == cb->dsel || ca->dsel == DSEL_DONT_CARE || cb->dsel == DSEL_DONT_CARE)
            {
                ERROR_PRINT("loadSensor: channels %u and %u cannot be told apart on the same mux input\n", a, b);
            }
        }
    }
}

/*
 * Reads the grounded mux input. It is the offset of the ADC path (subtracted from every channel), and a check of
 * the whole path: if it does not read close to zero, a mux select line or the ADC input is broken.
 * Returns false when ADC3 gave no reading.
 */
static bool measureZeroReference(void)
{
    float counts = 0.0f;

    selectMuxChannelForRead(SENSE_ZERO_REF_MUX, SENSE_ZERO_REF_INPUT);
    if (!readSelected(&counts))
    {
        return false;
    }

    if (counts <= SENSE_ZERO_MAX_COUNTS)
    {
        zeroCounts = zeroSeeded ? (zeroCounts + (ZERO_FILTER_ALPHA * (counts - zeroCounts))) : counts;
        zeroSeeded = true;
        zeroBadScans = 0U;
        if (zeroFault)
        {
            zeroFault = false;
            DEBUG_PRINT("Load sense: zero reference back in range (%lu counts)\n", (uint32_t)counts);
        }
    }
    else if (zeroBadScans < SENSE_ZERO_FAULT_SCANS)
    {
        zeroBadScans++;
        if (zeroBadScans >= SENSE_ZERO_FAULT_SCANS)
        {
            zeroFault = true;
            ERROR_PRINT("Load sense: zero reference reads %lu counts, load currents cannot be trusted\n",
                        (uint32_t)counts);
            sendDTC_WARNING_PDU_Load_Sense_Fault((uint32_t)counts);
        }
    }
    return true;
}

/* Does what the protection logic decided for one channel, and reports it */
static void applyProtection(PDU_Channels_t channel, const LpOutputs_t *out, float amps)
{
    if (out->hold)
    {
        // IN low. That is also what clears the latch of the switch (it needs IN low for more than 100 ms).
        loadChannelSetInhibit(channel, (out->fault == LOAD_FAULT_OVERCURRENT) ? LOAD_INHIBIT_OVERCURRENT
                                                                              : LOAD_INHIBIT_TRIPPED, true);
        lastFaultChannel = (uint8_t)((uint32_t)channel + 1U);

        if (out->lockedOut)
        {
            ERROR_PRINT("%s: %s again, LOCKED OUT until it is commanded off then on\n", channelNames[channel],
                        (out->fault == LOAD_FAULT_OVERCURRENT) ? "over its current limit" : "tripped");
            sendDTC_ERROR_PDU_Channel_Locked_Out((uint32_t)channel);
        }
        else if (out->fault == LOAD_FAULT_OVERCURRENT)
        {
            ERROR_PRINT("%s: over its %.1f A wire limit (%.1f A now), off until it has cooled\n",
                        channelNames[channel], WIRE_LIMIT_AMPS[CHANNEL_CFG[channel].type], amps);
            sendDTC_ERROR_PDU_Channel_Overcurrent((uint32_t)channel);
        }
        else
        {
            ERROR_PRINT("%s: switch tripped (short, overload or over temperature), retry in %u ms\n",
                        channelNames[channel], LOAD_TRIP_OFF_TIME_MS);
            sendDTC_ERROR_PDU_Channel_Tripped((uint32_t)channel);
        }
    }

    if (out->release)
    {
        loadChannelSetInhibit(channel, LOAD_INHIBIT_CLEARED_BY_OFF, false);
        if (loadChannelIsRequested(channel))
        {
            DEBUG_PRINT("%s: trying again\n", channelNames[channel]);
        }
    }
}

/* Reads one load channel, works out its current and runs its protection */
static void readChannel(PDU_Channels_t channel, bool senseTrusted)
{
    const LoadChannelCfg_t *cfg = &CHANNEL_CFG[channel];
    float counts = 0.0f;

    // The load can be switched by another task (or the CAN interrupt) while the sense line settles: a reading
    // that straddles a change is reported but not used by the protection
    bool drivenBefore = loadChannelIsDriven(channel);

    // enables the right mux and selects the right input for the channel to be read by ADC3
    selectMuxChannelForRead(cfg->mux, cfg->muxInput);
    bool sampled = readSelected(&counts);

    bool driven = loadChannelIsDriven(channel);
    float amps = 0.0f;

    if (!sampled)
    {
        counts = 0.0f;
    }
    else if (driven)
    {
        float net = counts - zeroCounts - ZERO_CURRENT_OFFSET[cfg->type];
        if (net < 0.0f)
        {
            net = 0.0f;
        }
        amps = net * AMPS_PER_COUNT[cfg->type];
    }
    // else: the load is off, its current is 0 A whatever the sense line reads (see the top of the file)

    bool overridden = currentOverrideActive[channel];
    if (overridden)
    {
        // Report the forced current, and the raw count that would produce it
        amps = currentOverrideAmps[channel];
        counts = clampf((amps / AMPS_PER_COUNT[cfg->type]) + ZERO_CURRENT_OFFSET[cfg->type], 0.0f,
                        ADC3_FULL_SCALE - 1.0f);
    }

    rawADC3Buffer[channel] = (uint32_t)(counts + 0.5f);     // for the CLI commands
    channelCurrents.meas_a[channel] = amps;                 // consider replacing with something that's not a union

    /*---------------------------------------------- Protection ------------------------------------------------*/
    TickType_t now = xTaskGetTickCount();
    LpInputs_t in;
    LpOutputs_t out;

    memset(&in, 0, sizeof(in));
    in.nowMs = (uint32_t)now * portTICK_PERIOD_MS;
    in.dtS = clampf((float)((uint32_t)(now - lastStepTick[channel]) * portTICK_PERIOD_MS) / 1000.0f, 0.0f, 1.0f);
    lastStepTick[channel] = now;
    in.trusted = overridden || (sampled && senseTrusted && (driven == drivenBefore));
    in.driven = driven;
    in.requested = loadChannelIsRequested(channel);
    in.heldByProtection = (loadChannelGetInhibits(channel) & LOAD_INHIBIT_CLEARED_BY_OFF) != 0U;
    in.raw = (overridden && !driven) ? 0.0f : counts;   // a forced current on a load that is off is only reported
    in.amps = driven ? amps : 0.0f;
    in.limitAmps = WIRE_LIMIT_AMPS[cfg->type];
    in.openLoadAmps = OPEN_LOAD_AMPS[cfg->type];

    lpStep(&protection[channel], &in, &out);
    applyProtection(channel, &out, amps);
}

// reads every channel that is on the given DSEL level. DSEL_DONT_CARE channels (HC) are read in the DSEL_LOW pass.
static void readChannelsOnDsel(DselLevel_t dsel, bool senseTrusted)
{
    const bool passHigh = (dsel == DSEL_HIGH);

    // No extra wait needed: every reading is taken MUX_SETTLING_TIME_MS after its mux input is selected
    HAL_GPIO_WritePin(DSEL_GPIO_Port, DSEL_Pin, passHigh ? GPIO_PIN_SET : GPIO_PIN_RESET);

    for (uint8_t channel = 0; channel < NUM_PDU_CHANNELS; channel++)
    {
        // we could change the code to read the channels with no dsel on both passes if we want
        if ((CHANNEL_CFG[channel].dsel == DSEL_HIGH) != passHigh)
        {
            continue;
        }
        readChannel((PDU_Channels_t)channel, senseTrusted);
    }
}

int channelFromLabel(const char *label, size_t len) {
    if (label == NULL) {
        return -1;
    }
    for (int i = 0; i < NUM_PDU_CHANNELS; i++) {
        if (strlen(channelLabels[i]) != len) {
            continue;
        }
        size_t c = 0;
        while (c < len && tolower((unsigned char)label[c]) == channelLabels[i][c]) {
            c++;
        }
        if (c == len) {
            return i;
        }
    }
    return -1;
}

bool loadSensorSetCurrentOverride(PDU_Channels_t channel, float amps) {
    if ((int)channel < 0 || channel >= NUM_PDU_CHANNELS) {
        return false;
    }
    currentOverrideAmps[channel] = amps;
    currentOverrideActive[channel] = true;
    return true;
}

void loadSensorClearCurrentOverride(PDU_Channels_t channel) {
    if ((int)channel >= 0 && channel < NUM_PDU_CHANNELS) {
        currentOverrideActive[channel] = false;
    }
}

bool loadSensorIsCurrentOverridden(PDU_Channels_t channel) {
    return ((int)channel >= 0 && channel < NUM_PDU_CHANNELS) && currentOverrideActive[channel];
}

bool loadSensorGetChannelDiag(PDU_Channels_t channel, LoadChannelDiag_t *out) {
    if ((int)channel < 0 || channel >= NUM_PDU_CHANNELS || out == NULL) {
        return false;
    }

    // Copied in one go so the fields belong together (the load sensor task has a higher priority than the CLI)
    taskENTER_CRITICAL();
    LpChannel_t prot = protection[channel];
    out->amps = channelCurrents.meas_a[channel];
    out->raw = (uint16_t)rawADC3Buffer[channel];
    taskEXIT_CRITICAL();

    out->limitAmps = WIRE_LIMIT_AMPS[CHANNEL_CFG[channel].type];
    out->heatPercent = (uint8_t)clampf((prot.heat / LOAD_I2T_TRIP_LEVEL) * 100.0f, 0.0f, 255.0f);
    out->state = prot.state;
    out->lastFault = prot.lastFault;
    out->trips = prot.trips;
    out->openLoad = prot.openLoad;
    out->offStateHigh = prot.offStateHigh;
    return true;
}

bool loadSensorSenseValid(void) {
    return !adcFault && !zeroFault;
}

float loadSensorZeroCounts(void) {
    return zeroCounts;
}

/*********************************************************************************************************************/
/*--------------------------------------------------------CAN--------------------------------------------------------*/
/*********************************************************************************************************************/
static float canAmps(PDU_Channels_t channel)
{
    return clampf(channelCurrents.meas_a[channel], 0.0f, CAN_MAX_CHANNEL_CURRENT_A);
}

/*
 * When the bus is not taking messages every send blocks for 10 ms before it gives up (and userCan.c prints an error
 * for each). After the first refusal the rest of this cycle's messages are skipped, so a dead bus costs this task
 * 10 ms per cycle instead of 70.
 */
static void sendIfBusFree(int (*sendFunction)(void))
{
    if (!busBlocked && (sendFunction() != HAL_OK))
    {
        busBlocked = true;
    }
}

// note that AccFan1/2/3 have changed to HC6/7 and MC5
// The spare channels are measured but have no current signal: their state is in PDU_Channel_Diag
void canPublishCurrents() {
    ChannelCurrentPump1 = canAmps(Pump_1_Channel);
    ChannelCurrentPump2 = canAmps(Pump_2_Channel);

    ChannelCurrentVCU = canAmps(VCU_Channel);
    ChannelCurrentBMU = canAmps(BMU_Channel);
    ChannelCurrentAccFan1 = canAmps(ACC_Fans_Channel_1);
    ChannelCurrentMotec = canAmps(Motec_Channel);

    ChannelCurrentBrakeLight = canAmps(Brake_Light_Channel);
    ChannelCurrentAccFan2 = canAmps(ACC_Fans_Channel_2);
    ChannelCurrentInverter = canAmps(INV_Channel);
    ChannelCurrentRadiator1 = canAmps(Radiator_Channel_1);

    ChannelCurrentTransponder = canAmps(Transponder_Channel);
    ChannelCurrentRadiator2 = canAmps(Radiator_Channel_2);
    ChannelCurrentAccFan3 = canAmps(ACC_Fans_Channel_3);
    ChannelCurrentLapBeacon = canAmps(Lap_Beacon_Channel);

    ChannelCurrentDCDCFans = canAmps(DCDC_Fans_Channel);
    ChannelCurrentRadio = canAmps(Radio_Channel);

    sendIfBusFree(sendCAN_PDU_Pump_Current);            // 2 channels
    sendIfBusFree(sendCAN_PDU_Fan_Current);             // 3 channels
    sendIfBusFree(sendCAN_PDU_Radiator_Current);        // 2 channels
    sendIfBusFree(sendCAN_PDU_Current_Readings);        // 4 channels
    sendIfBusFree(sendCAN_PDU_Board_Channels_Current);  // 3 channels
    sendIfBusFree(sendCAN_PDU_Aux_Current);             // 2 channels
}

/*
 * PDU_Channel_Diag: the state of all 23 channels (PDU_ChannelStatus only has 14 of them, and cannot be sent while
 * the inverter is on, see loadChannels.c). Sent once a second, and at once when anything in it changes.
 *   PDU_Channel_On_Mask       bit n = channel n (PDU_Channels_t) is switched on
 *   PDU_Channel_Fault_Mask    bit n = channel n is held off after a trip (waiting for its retry, or locked out)
 *   PDU_Channel_Open_Load_Count  channels that are on but draw (almost) nothing
 *   PDU_Channel_Last_Fault    number of the channel that tripped last + 1, 0 = none since boot
 */
static void canPublishDiag(TickType_t now)
{
    static bool sent = false;
    static TickType_t lastTick = 0U;
    static uint64_t lastKey = 0U;

    uint32_t faultMask = 0U;
    uint32_t openLoads = 0U;
    for (uint32_t channel = 0U; channel < NUM_PDU_CHANNELS; channel++)
    {
        if ((loadChannelGetInhibits((PDU_Channels_t)channel) & LOAD_INHIBIT_CLEARED_BY_OFF) != 0U)
        {
            faultMask |= (1UL << channel);
        }
        if (protection[channel].openLoad)
        {
            openLoads++;
        }
    }
    uint32_t onMask = loadChannelsDrivenMask();

    uint64_t key = ((uint64_t)onMask << 32) | ((uint64_t)faultMask << 8) | (uint64_t)lastFaultChannel;
    if (sent && (key == lastKey) && ((now - lastTick) < pdMS_TO_TICKS(DIAG_PUBLISH_PERIOD_MS)))
    {
        return;
    }

    PDU_Channel_On_Mask = onMask;
    PDU_Channel_Fault_Mask = faultMask;
    PDU_Channel_Open_Load_Count = openLoads;
    PDU_Channel_Last_Fault = lastFaultChannel;

    if (!busBlocked && (sendCAN_PDU_Channel_Diag() == HAL_OK))
    {
        sent = true;
        lastTick = now;
        lastKey = key;
    }
    else
    {
        busBlocked = true;      // still due, sent in the next cycle
    }
}

/*********************************************************************************************************************/
/*-------------------------------------------------------Task--------------------------------------------------------*/
/*********************************************************************************************************************/

void loadSensorTask(void *pvParameters)
{
    if (registerTaskToWatch(LOAD_SENSOR_TASK_ID, pdMS_TO_TICKS(LOAD_SENSOR_WATCHDOG_TIMEOUT_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register power task with watchdog!\n");
        Error_Handler();
    }

    for (uint32_t channel = 0U; channel < NUM_PDU_CHANNELS; channel++)
    {
        lpInit(&protection[channel]);
        lastStepTick[channel] = xTaskGetTickCount();
    }

    disableSenseMuxes();
    validateChannelCfg();

    // Not fatal if either fails: readSelected() keeps trying to start the ADC, and until it runs no reading is used
    if (configureAdc3() != HAL_OK)
    {
        ERROR_PRINT("Failed to configure ADC3\n");
    }
    if (!adcStreamStart(&adc3Stream))
    {
        ERROR_PRINT("Failed to start ADC3 conversions\n");
    }

    // Enable Current Diagnosis (DEN is shared by every switch). Kept high for good: a high to low DEN transition
    // clears the protection latch/counter of any channel with IN low, which would hide faults.
    HAL_GPIO_WritePin(DEN_GPIO_Port, DEN_Pin, GPIO_PIN_SET);

    // Delay to allow system to turn on
    vTaskDelay(pdMS_TO_TICKS(100));
    TickType_t xLastWakeTime = xTaskGetTickCount();

    while (1)
    {
        busBlocked = false;

        // Grounded mux input first: the offset for this scan, and the check that the sense path can be trusted
        bool adcOk = measureZeroReference();
        if (adcOk)
        {
            adcBadScans = 0U;
            adcFault = false;
        }
        else if (adcBadScans < SENSE_INVALID_SCANS)
        {
            adcBadScans++;
            adcFault = (adcBadScans >= SENSE_INVALID_SCANS);
        }
        bool senseTrusted = adcOk && !zeroFault;

        // Single channel switches + OUT0 of every dual switch
        readChannelsOnDsel(DSEL_LOW, senseTrusted);

        // OUT1 of every dual switch
        readChannelsOnDsel(DSEL_HIGH, senseTrusted);

        disableSenseMuxes();
        HAL_GPIO_WritePin(DSEL_GPIO_Port, DSEL_Pin, GPIO_PIN_RESET);

        // Backup for the call in lvMeasure.c: loads waiting for their turn-on slot, and PDU_ChannelStatus
        loadChannelsService();

        canPublishCurrents();
        canPublishDiag(xTaskGetTickCount());

        watchdogTaskCheckIn(LOAD_SENSOR_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(LOAD_SENSOR_TASK_INTERVAL_MS));
    }
}

/*********************************************************************************************************************/
/*-------------------------------------------------------TODOs-------------------------------------------------------*/
/*********************************************************************************************************************/
/*
 * Done in Dec 2026 (see loadSensor.h for the settings): tripped switch detection with retry and lockout, wire
 * protection (I2t), open load count, zero reference from the grounded mux input, all 23 channels on CAN
 * (PDU_Channel_Diag). Still to do:
 *
 * TODO(bench): the thresholds are from the datasheets and the build spec, not from measurements. Check on the 2027
 *      board: the zero reference reading, the no-load reading of each switch type (ZERO_CURRENT_OFFSET_*,
 *      LOAD_OPEN_LOAD_*), one channel against a current clamp at a few amps (KILIS_*), and a deliberate short on a
 *      spare channel of each type (trip, three retries, lockout, "channel <label> off" then "on" re-arms it).
 *      "channelCurrent <label> <amps>" forces a reading, which exercises the same logic without a real fault.
 *
 * TODO(load limits): one wire limit per switch type. A stalled fan or a failing pump can draw far more than its
 *      normal current and still be under it. Add a per channel expected range (min/max A, from the real load specs)
 *      and report a channel outside of it.
 *
 * TODO(soft start): the build spec asks for a 100 - 200 Hz PWM ramp on the pumps and fans (they are on timer pins).
 *      Not implemented: the loads are switched fully on, 10 ms apart (loadChannels.c).
 */
