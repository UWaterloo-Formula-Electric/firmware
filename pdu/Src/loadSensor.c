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
 *          Every 100 ms the task reads the zero reference, then all 23 channels, runs the protection
 *          (loadProtection.c) on each one and publishes the currents and diagnostics on CAN.
 ******************************************************************************
 */

#include "loadSensor.h"

#include <stdbool.h>
#include <ctype.h>
#include <string.h>

#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"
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
#define ADC3_SAMPLES_BUFFERED       16      // averaged for every reading, 0.3 ms of samples
#define ADC3_SETTLE_MS              2       // time to fill the buffer once after a (re)start
#define ADC3_STALL_READS            8       // readings in a row with no DMA progress before ADC3 is restarted
#define ADC3_RESTART_DTC_PERIOD_MS  10000
#define SENSE_INVALID_SCANS         10      // scans in a row with no ADC reading before it is a fault

#define ZERO_FILTER_ALPHA           0.1f    // how much of each new zero reading goes into the average
#define DIAG_PUBLISH_PERIOD_MS      1000
#define CAN_MAX_CHANNEL_CURRENT_A   65.535f // ChannelCurrent* signals are 16 bit mA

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

// 16 bit because the ADC3 DMA stream is set to half words in CubeMX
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
static volatile uint8_t lastFaultChannel = 0;   // channel number + 1, 0 = none since boot

static volatile float zeroCounts = 0.0f;        // ADC offset, measured on the grounded mux input
static volatile bool zeroFault = false;         // zero reference is not near 0
static volatile bool adcFault = false;          // ADC3 is not giving readings
static bool busBlocked = false;                 // a CAN send failed this cycle, skip the rest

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

static float countsToAmps(PDU_Channels_t channel, float counts)
{
    SwitchType_t type = CHANNEL_CFG[channel].type;
    float net = counts - zeroCounts - ZERO_CURRENT_OFFSET[type];    // remove what the ADC and the switch read at 0 A
    return (net > 0.0f) ? (net * AMPS_PER_COUNT[type]) : 0.0f;    // noise can put it just below 0, a load can't draw negative current
}

static float ampsToCounts(PDU_Channels_t channel, float amps)
{
    SwitchType_t type = CHANNEL_CFG[channel].type;
    return clampf((amps / AMPS_PER_COUNT[type]) + ZERO_CURRENT_OFFSET[type], 0.0f, ADC3_FULL_SCALE - 1.0f);    // the ADC stops at 4095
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

    GPIO_PinState muxS0 = ((input >> 0) & 1u) ? GPIO_PIN_SET : GPIO_PIN_RESET;    // the input number in binary, one bit per select pin
    GPIO_PinState muxS1 = ((input >> 1) & 1u) ? GPIO_PIN_SET : GPIO_PIN_RESET;
    GPIO_PinState muxS2 = ((input >> 2) & 1u) ? GPIO_PIN_SET : GPIO_PIN_RESET;

    HAL_GPIO_WritePin(MCU_MUX_S0_GPIO_Port, MCU_MUX_S0_Pin, muxS0);
    HAL_GPIO_WritePin(MCU_MUX_S1_GPIO_Port, MCU_MUX_S1_Pin, muxS1);
    HAL_GPIO_WritePin(MCU_MUX_S2_GPIO_Port, MCU_MUX_S2_Pin, muxS2);

    if (mux == SENSE_MUX_U801)    // enable only the mux this load is on
    {
        HAL_GPIO_WritePin(MCU_MUX_E0_N_GPIO_Port, MCU_MUX_E0_N_Pin, GPIO_PIN_RESET);
    }
    else
    {
        HAL_GPIO_WritePin(MCU_MUX_E1_N_GPIO_Port, MCU_MUX_E1_N_Pin, GPIO_PIN_RESET);
    }
}

static void reportAdcRestart(void)
{
    static bool dtcSent = false;
    static TickType_t lastDtcTick = 0;
    TickType_t now = xTaskGetTickCount();

    if (!dtcSent || ((now - lastDtcTick) >= pdMS_TO_TICKS(ADC3_RESTART_DTC_PERIOD_MS)))    // right away the first time, then at most every 10 s
    {
        dtcSent = true;
        lastDtcTick = now;
        ERROR_PRINT("ADC3 stopped converting, restarted (%lu times since boot)\n", adc3Stream.restarts);
        sendDTC_WARNING_PDU_ADC_Restarted(3);
    }
}

// Lets the selected mux input settle, then averages the ADC buffer. Returns false if ADC3 has no new samples
static bool readSelected(float *counts)
{
    bool restarted = false;

    vTaskDelay(pdMS_TO_TICKS(MUX_SETTLING_TIME_MS));    // wait for the sense line to settle and the ADC buffer to refill

    bool fresh = adcStreamService(&adc3Stream, &restarted);
    if (restarted)
    {
        reportAdcRestart();
    }
    if (!fresh)    // ADC3 stopped or just restarted, the buffer has old samples
    {
        return false;
    }

    uint32_t sum = 0;
    for (uint32_t i = 0; i < ADC3_SAMPLES_BUFFERED; i++)
    {
        sum += adc3Dma[i] & 0x0FFF;    // the ADC is 12 bit
    }
    *counts = (float)sum / ADC3_SAMPLES_BUFFERED;    // average of the 16 samples
    return true;
}

// Sanity check of the routing table, run once at task start. Only prints, never fatal.
static void validateChannelCfg(void)
{
    for (uint8_t a = 0; a < NUM_PDU_CHANNELS; a++)
    {
        const LoadChannelCfg_t *ca = &CHANNEL_CFG[a];

        if (ca->mux >= NUM_SENSE_MUXES || ca->muxInput >= MUX_INPUTS_PER_MUX || ca->type >= NUM_SWITCH_TYPES)    // doesn't exist on the board
        {
            ERROR_PRINT("loadSensor: channel %u has an out of range cfg\n", a);
            continue;
        }
        if (ca->mux == SENSE_ZERO_REF_MUX && ca->muxInput == SENSE_ZERO_REF_INPUT)    // that input is grounded, no load is on it
        {
            ERROR_PRINT("loadSensor: channel %u is on the zero reference input\n", a);
        }

        for (uint8_t b = a + 1; b < NUM_PDU_CHANNELS; b++)
        {
            const LoadChannelCfg_t *cb = &CHANNEL_CFG[b];
            if (ca->mux != cb->mux || ca->muxInput != cb->muxInput)    // on different inputs, so they can't be mixed up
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

// Tracks the offset of the ADC path. If it isn't near 0, a mux select line or the ADC input is broken
static void updateZeroReference(float counts)
{
    static bool seeded = false;
    static uint32_t badScans = 0;

    if (counts <= SENSE_ZERO_MAX_COUNTS)    // close enough to 0 (48 mV)
    {
        zeroCounts = seeded ? (zeroCounts + (ZERO_FILTER_ALPHA * (counts - zeroCounts))) : counts;    // running average, starts at the first reading
        seeded = true;
        badScans = 0;
        if (zeroFault)    // was bad before, so say it is fixed
        {
            zeroFault = false;
            DEBUG_PRINT("Load sense: zero reference back in range (%lu counts)\n", (uint32_t)counts);
        }
        return;
    }

    if (badScans < SENSE_ZERO_FAULT_SCANS)    // already reported once it reaches the limit
    {
        badScans++;
        if (badScans == SENSE_ZERO_FAULT_SCANS)    // bad for 10 scans (1 s), not just a glitch
        {
            zeroFault = true;
            ERROR_PRINT("Load sense: zero reference reads %lu counts, load currents cannot be trusted\n",
                        (uint32_t)counts);
            sendDTC_WARNING_PDU_Load_Sense_Fault((uint32_t)counts);
        }
    }
}

// Reads the grounded mux input. Returns true if this scan's readings can be used by the protection
static bool measureZeroReference(void)
{
    static uint32_t missedScans = 0;
    float counts = 0.0f;

    selectMuxChannelForRead(SENSE_ZERO_REF_MUX, SENSE_ZERO_REF_INPUT);
    if (!readSelected(&counts))    // no ADC data
    {
        if (missedScans < SENSE_INVALID_SCANS)
        {
            missedScans++;
        }
        adcFault = (missedScans >= SENSE_INVALID_SCANS);    // 10 scans (1 s) without data
        return false;
    }

    missedScans = 0;
    adcFault = false;
    updateZeroReference(counts);
    return !zeroFault;
}

// Turns the load off or lets it back on, whichever the protection decided, and reports it
static void applyProtection(PDU_Channels_t channel, const LpOutputs_t *out, float amps)
{
    const char *name = channelNames[channel];
    bool overcurrent = (out->fault == LOAD_FAULT_OVERCURRENT);

    if (out->hold)    // just tripped, turn it off
    {
        // Holding IN low also clears the latch of the switch
        loadChannelSetInhibit(channel, overcurrent ? LOAD_INHIBIT_OVERCURRENT : LOAD_INHIBIT_TRIPPED, true);
        lastFaultChannel = channel + 1;    // +1 because 0 means no fault since boot

        if (out->lockedOut)    // out of retries
        {
            ERROR_PRINT("%s: %s again, LOCKED OUT until it is commanded off then on\n", name,
                        overcurrent ? "over its current limit" : "tripped");
            sendDTC_ERROR_PDU_Channel_Locked_Out(channel);
        }
        else if (overcurrent)    // the wire heating estimate tripped it
        {
            ERROR_PRINT("%s: over its %.1f A wire limit (%.1f A now), off until it has cooled\n", name,
                        WIRE_LIMIT_AMPS[CHANNEL_CFG[channel].type], amps);
            sendDTC_ERROR_PDU_Channel_Overcurrent(channel);
        }
        else    // the switch shut itself off
        {
            ERROR_PRINT("%s: switch tripped (short, overload or over temperature), retry in %d ms\n", name,
                        LOAD_TRIP_OFF_TIME_MS);
            sendDTC_ERROR_PDU_Channel_Tripped(channel);
        }
    }

    if (out->release)    // cooled down, or it was commanded off
    {
        loadChannelSetInhibit(channel, LOAD_INHIBIT_CLEARED_BY_OFF, false);
        if (loadChannelIsRequested(channel))    // still wanted on, so it will be turned on again
        {
            DEBUG_PRINT("%s: trying again\n", name);
        }
    }
}

static void runProtection(PDU_Channels_t channel, float counts, float amps, bool driven, bool trusted)
{
    SwitchType_t type = CHANNEL_CFG[channel].type;
    TickType_t now = xTaskGetTickCount();
    float elapsedMs = (float)((now - lastStepTick[channel]) * portTICK_PERIOD_MS);    // time since this load was last checked
    lastStepTick[channel] = now;

    LpInputs_t in = {
        .nowMs = now * portTICK_PERIOD_MS,
        .dtS = clampf(elapsedMs / 1000.0f, 0.0f, 1.0f),    // at most 1 s, so a long delay can't make the heat jump
        .trusted = trusted,
        .driven = driven,
        .requested = loadChannelIsRequested(channel),
        .heldByProtection = (loadChannelGetInhibits(channel) & LOAD_INHIBIT_CLEARED_BY_OFF) != 0,    // held off by an earlier trip
        .raw = counts,
        .amps = driven ? amps : 0.0f,
        .limitAmps = WIRE_LIMIT_AMPS[type],
        .openLoadAmps = OPEN_LOAD_AMPS[type],
    };
    LpOutputs_t out;

    lpStep(&protection[channel], &in, &out);
    applyProtection(channel, &out, amps);
}

// Measures one channel and runs its protection
static void readChannel(PDU_Channels_t channel, bool senseTrusted)
{
    float counts = 0.0f;
    float amps = 0.0f;

    bool drivenBefore = loadChannelIsDriven(channel);
    selectMuxChannelForRead(CHANNEL_CFG[channel].mux, CHANNEL_CFG[channel].muxInput);
    bool sampled = readSelected(&counts);
    bool driven = loadChannelIsDriven(channel);

    // A load that is off is always 0 A: its sense line can still read high if something else powers the output
    if (sampled && driven)
    {
        amps = countsToAmps(channel, counts);
    }

    // The protection skips a reading if the load was switched while the sense line settled
    bool trusted = sampled && senseTrusted && (driven == drivenBefore);
    float protectionCounts = counts;

    if (currentOverrideActive[channel])    // a test current was set from the CLI
    {
        // Report the forced current, and the raw count that would produce it. If the load is off it is only reported
        amps = currentOverrideAmps[channel];
        counts = ampsToCounts(channel, amps);
        protectionCounts = driven ? counts : 0.0f;
        trusted = true;
    }

    rawADC3Buffer[channel] = (uint32_t)(counts + 0.5f);    // +0.5 rounds to the nearest count. For the CLI commands
    channelCurrents.meas_a[channel] = amps;                 // consider replacing with something that's not a union

    runProtection(channel, protectionCounts, amps, driven, trusted);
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
        if ((CHANNEL_CFG[channel].dsel == DSEL_HIGH) != passHigh)    // not on this DSEL level, it is read in the other pass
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
        if (strlen(channelLabels[i]) != len) {    // different length, can't be a match
            continue;
        }
        size_t c = 0;
        while (c < len && tolower((unsigned char)label[c]) == channelLabels[i][c]) {    // count how many letters match
            c++;
        }
        if (c == len) {    // every letter matched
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
    out->heatPercent = (uint8_t)clampf((prot.heat / LOAD_I2T_TRIP_LEVEL) * 100.0f, 0.0f, 255.0f);    // 100% = trips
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
    return clampf(channelCurrents.meas_a[channel], 0.0f, CAN_MAX_CHANNEL_CURRENT_A);    // keep it in the range of the CAN signal
}

// Each failed send blocks for 10 ms, so after the first failure the rest of this cycle's messages are skipped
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

// PDU_Channel_Diag has the state of all 23 channels (bit n = PDU_Channels_t n). Sent on change, or once a second
static void canPublishDiag(void)
{
    static bool pending = true;
    static TickType_t lastTick = 0;
    TickType_t now = xTaskGetTickCount();

    uint32_t onMask = loadChannelsDrivenMask();
    uint32_t faultMask = 0;     // held off after a trip
    uint32_t openLoads = 0;     // on, but drawing almost nothing
    for (int channel = 0; channel < NUM_PDU_CHANNELS; channel++)
    {
        if (loadChannelGetInhibits(channel) & LOAD_INHIBIT_CLEARED_BY_OFF)    // protection is holding it off
        {
            faultMask |= (1UL << channel);
        }
        if (protection[channel].openLoad)
        {
            openLoads++;
        }
    }

    bool changed = (PDU_Channel_On_Mask != onMask) || (PDU_Channel_Fault_Mask != faultMask) ||
                   (PDU_Channel_Last_Fault != lastFaultChannel);
    if (changed || ((now - lastTick) >= pdMS_TO_TICKS(DIAG_PUBLISH_PERIOD_MS)))    // something changed, or 1 s has passed
    {
        pending = true;
    }

    PDU_Channel_On_Mask = onMask;
    PDU_Channel_Fault_Mask = faultMask;
    PDU_Channel_Open_Load_Count = openLoads;
    PDU_Channel_Last_Fault = lastFaultChannel;

    if (pending)
    {
        sendIfBusFree(sendCAN_PDU_Channel_Diag);
        if (!busBlocked)    // otherwise it is sent in the next cycle
        {
            pending = false;
            lastTick = now;
        }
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

    for (int channel = 0; channel < NUM_PDU_CHANNELS; channel++)
    {
        lpInit(&protection[channel]);
        lastStepTick[channel] = xTaskGetTickCount();
    }

    disableSenseMuxes();
    validateChannelCfg();

    // Not fatal if it fails: readSelected() keeps trying to start the ADC, and until it runs no reading is used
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

        bool senseTrusted = measureZeroReference();    // false = measure the loads but don't trip on the readings

        // Single channel switches + OUT0 of every dual switch
        readChannelsOnDsel(DSEL_LOW, senseTrusted);

        // OUT1 of every dual switch
        readChannelsOnDsel(DSEL_HIGH, senseTrusted);

        disableSenseMuxes();
        HAL_GPIO_WritePin(DSEL_GPIO_Port, DSEL_Pin, GPIO_PIN_RESET);

        canPublishCurrents();
        canPublishDiag();

        watchdogTaskCheckIn(LOAD_SENSOR_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(LOAD_SENSOR_TASK_INTERVAL_MS));
    }
}

/*********************************************************************************************************************/
/*-------------------------------------------------------TODOs-------------------------------------------------------*/
/*********************************************************************************************************************/
/*
 * TODO(bench): the thresholds are from the datasheets and the build spec. Measure on the 2027 board: the zero
 *      reference, the no-load reading of each switch type (ZERO_CURRENT_OFFSET_*, LOAD_OPEN_LOAD_*), KILIS_* against
 *      a current clamp, and a short on a spare channel of each type. "channelCurrent <label> <amps>" forces a reading.
 *
 * TODO(load limits): there is one wire limit per switch type. Add a per channel expected range from the real load
 *      specs, so a stalled fan or failing pump is caught.
 *
 * TODO(soft start): the build spec asks for a PWM ramp on the pumps and fans, they are only switched fully on for now.
 */
