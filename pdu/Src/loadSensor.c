/**
 *******************************************************************************
 * @file    loadSensor.c
 * @author	Rijin + Jacky Lim / Harry and my best buddy claude
 * @date    Oct 2024 / Dec 2026
 * @brief   The driver for the load channel current sense on the 2027 PDU.
 *          2027 design: each switch outputs a scaled down current proportional to the load current on
 *          its IS pin (I_IS = I_load / kILIS). A 1.2k resistor turns this into a voltage (ISM_x) that
 *          is routed through two muxes to ADC3. Only enable one mux at a time.
 *
 ******************************************************************************
 */

#include "loadSensor.h"

#include <stdbool.h>
#include <ctype.h>
#include <string.h>

#include "bsp.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "pdu_can.h"
#include "watchdog.h"

#define ENABLE_LOAD_SENSOR

/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/
#define ADC_BUFFER_LENGTH           1

/*********************************************************************************************************************/
/*-------------------------------------------------Global variables--------------------------------------------------*/
/*********************************************************************************************************************/
extern uint8_t timerInitialized;        // from lvMeasure.c (share the same timer)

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

volatile uint32_t adcData[ADC_BUFFER_LENGTH];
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

/*********************************************************************************************************************/
/*-----------------------------------------------------Helpers-------------------------------------------------------*/
/*********************************************************************************************************************/
/* delay function for wakeup. Use for delays < 1ms to reduce tight polling time */
void delay_us(uint16_t time_us)
{
	__HAL_TIM_SetCounter(&DELAY_TIMER,0);
	__HAL_TIM_SetAutoreload(&DELAY_TIMER,0xffff);
	HAL_TIM_Base_Start(&DELAY_TIMER);
	while(DELAY_TIMER_INSTANCE->CNT < time_us);
	HAL_TIM_Base_Stop(&DELAY_TIMER);
}

HAL_StatusTypeDef startADCConversions()
{
    if (HAL_ADC_Start_DMA(&ADC3_HANDLE, (uint32_t*)adcData, ADC_BUFFER_LENGTH) != HAL_OK)
    {
        ERROR_PRINT("Failed to start ADC DMA conversions\n");
        Error_Handler();
        return HAL_ERROR;
    }
    if (!timerInitialized)
    {
        if (HAL_TIM_Base_Start(&ADC_TIM_HANDLE) != HAL_OK) {
            ERROR_PRINT("Failed to start ADC Timer\n");
            Error_Handler();
            return HAL_ERROR;
        }
        timerInitialized = 1;
    }
   
    return HAL_OK;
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

// reads every channel that is on the given DSEL level. DSEL_DONT_CARE channels (HC) are read in the DSEL_LOW pass.
void readChannelsOnDsel(DselLevel_t dsel)
{
    const bool passHigh = (dsel == DSEL_HIGH);

    HAL_GPIO_WritePin(DSEL_GPIO_Port, DSEL_Pin, passHigh ? GPIO_PIN_SET : GPIO_PIN_RESET);
    delay_us(SETTLING_TIME_AFTER_CHANNEL_CHANGE_HIGH_TO_LOW_US);

    for (uint8_t channel = 0; channel < NUM_PDU_CHANNELS; channel++)
    {
        const LoadChannelCfg_t *cfg = &CHANNEL_CFG[channel];

        // we could change the code to read the channels with no dsel on both passes if we want
        if ((cfg->dsel == DSEL_HIGH) != passHigh)
        {
            continue;
        }
        
        // enables the right mux and selects the right input for the channel to be read by ADC3
        selectMuxChannelForRead(cfg->mux, cfg->muxInput);
        // adc data fills with DMA into the adcData buffer in the background

        // Let the sense line and the ADC_IS filter settle
        vTaskDelay(pdMS_TO_TICKS(MUX_SETTLING_TIME_MS));

        rawADC3Buffer[channel] = adcData[0];    // for the CLI commands

        // TODO: there is an offset at zero current. Measure it on the 2027 board
        float counts = (float)rawADC3Buffer[channel] - ZERO_CURRENT_OFFSET[cfg->type];
        if (counts < 0.0f)
        {
            counts = 0.0f;
        }
        channelCurrents.meas_a[channel] = counts * AMPS_PER_COUNT[cfg->type];

        if (currentOverrideActive[channel])
        {
            // Report the forced current, and the raw count that would produce it
            float amps = currentOverrideAmps[channel];
            float rawCounts = (amps / AMPS_PER_COUNT[cfg->type]) + ZERO_CURRENT_OFFSET[cfg->type];
            if (rawCounts < 0.0f) { rawCounts = 0.0f; }
            if (rawCounts > (ADC3_FULL_SCALE - 1.0f)) { rawCounts = ADC3_FULL_SCALE - 1.0f; }
            rawADC3Buffer[channel] = (uint32_t)(rawCounts + 0.5f);
            channelCurrents.meas_a[channel] = amps;
        }
        // consider replacing channel currents with something that's not a union in the future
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

// note that AccFan1/2/3 have changed to HC6/7 and MC5
// TODO: the DCDC fans, the radio board and the spare channels are measured but have no CAN signal yet
void canPublishCurrents() {
    ChannelCurrentPump1 = channelCurrents.meas_s.Pump_1_Channel_A;
    ChannelCurrentPump2 = channelCurrents.meas_s.Pump_2_Channel_A;

    ChannelCurrentVCU = channelCurrents.meas_s.VCU_Channel_A;
    ChannelCurrentBMU = channelCurrents.meas_s.BMU_Channel_A;
    ChannelCurrentAccFan1 = channelCurrents.meas_s.ACC_Fans_Channel_1_A;
    ChannelCurrentMotec = channelCurrents.meas_s.Motec_Channel_A;

    ChannelCurrentBrakeLight = channelCurrents.meas_s.Brake_Light_Channel_A;
    ChannelCurrentAccFan2 = channelCurrents.meas_s.ACC_Fans_Channel_2_A;
    ChannelCurrentInverter = channelCurrents.meas_s.INV_Channel_A;
    ChannelCurrentRadiator1 = channelCurrents.meas_s.Radiator_Channel_1_A;

    ChannelCurrentTransponder = channelCurrents.meas_s.Transponder_Channel_A;
    ChannelCurrentRadiator2 = channelCurrents.meas_s.Radiator_Channel_2_A;
    ChannelCurrentAccFan3 = channelCurrents.meas_s.ACC_Fans_Channel_3_A;
    ChannelCurrentLapBeacon = channelCurrents.meas_s.Lap_Beacon_Channel_A;

    // DEBUG_PRINT("\nPump 1: %.3fA\n", ChannelCurrentPump1);
    // DEBUG_PRINT("Pump 2: %.3fA\n", ChannelCurrentPump2);
    // DEBUG_PRINT("VCU: %.3fA\n", ChannelCurrentCDU);
    // DEBUG_PRINT("BMU: %.3fA\n", ChannelCurrentBMU);
    // DEBUG_PRINT("WSB: %.3fA\n", ChannelCurrentWSB);
    // DEBUG_PRINT("TCU: %.3fA\n", ChannelCurrentTCU);
    // DEBUG_PRINT("Brake Light: %.3fA\n", ChannelCurrentBrakeLight);
    // DEBUG_PRINT("Acc. Fans: %.3fA\n", ChannelCurrentAccFan);
    // DEBUG_PRINT("Inverter: %.3fA\n", ChannelCurrentInverter);
    // DEBUG_PRINT("Radiator: %.3fA\n", ChannelCurrentRadiator);
    // DEBUG_PRINT("AUX 1: %.3fA\n", ChannelCurrentAUX1);
    // DEBUG_PRINT("AUX 2: %.3fA\n", ChannelCurrentAUX2);
    // DEBUG_PRINT("AUX 3: %.3fA\n", ChannelCurrentAUX3);
    // DEBUG_PRINT("AUX 4: %.3fA\n", ChannelCurrentAUX4);
    



    if (sendCAN_PDU_Pump_Current() != HAL_OK) {     // 2 channels
        ERROR_PRINT("Publish PDU_Pump_Current msg failed! \n");
    }
    if (sendCAN_PDU_Fan_Current() != HAL_OK) {     // 3 channels
        ERROR_PRINT("Publish PDU_Fan_Current msg failed! \n");
    }
    if (sendCAN_PDU_Radiator_Current() != HAL_OK) {     // 2 channels
        ERROR_PRINT("Publish PDU_Radiator_Current msg failed! \n");
    }
    if (sendCAN_PDU_Current_Readings() != HAL_OK) {         // 4 channels
        ERROR_PRINT("Publish PDU_Current_Readings msg failed! \n");
    }
    if (sendCAN_PDU_Board_Channels_Current() != HAL_OK) {   // 3 channels
        ERROR_PRINT("Publish PDU_Board_Channels_Current msg failed! \n");
    }
}

/*********************************************************************************************************************/
/*-------------------------------------------------------Task--------------------------------------------------------*/
/*********************************************************************************************************************/

void loadSensorTask(void *pvParameters)
{
    if (registerTaskToWatch(LOAD_SENSOR_TASK_ID, 2*LOAD_SENSOR_TASK_INTERVAL_MS, false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register power task with watchdog!\n");
        Error_Handler();
    }

    // Delay to allow system to turn on
    // vTaskDelay(pdMS_TO_TICKS(100));
    TickType_t xLastWakeTime = xTaskGetTickCount();

#ifdef ENABLE_LOAD_SENSOR
    // Start Mux ADC Pin
    if (startADCConversions() != HAL_OK) {
        ERROR_PRINT("Failed to start ADC conversions\n");
        Error_Handler();
    }

    // Delay to allow system to turn on
    vTaskDelay(pdMS_TO_TICKS(100));
    // TickType_t xLastWakeTime = xTaskGetTickCount();

    disableSenseMuxes();
    validateChannelCfg();

    // Enable Current Diagnosis (DEN is shared by every switch). Kept high for good: a high to low DEN transition
    // clears the protection latch/counter of any channel with IN low, which would hide faults.
    HAL_GPIO_WritePin(DEN_GPIO_Port, DEN_Pin, GPIO_PIN_SET);

    while (1)
    {
        // Single channel switches + OUT0 of every dual switch
        readChannelsOnDsel(DSEL_LOW);

        // OUT1 of every dual switch
        readChannelsOnDsel(DSEL_HIGH);

        disableSenseMuxes();
        HAL_GPIO_WritePin(DSEL_GPIO_Port, DSEL_Pin, GPIO_PIN_RESET);

        canPublishCurrents();

        watchdogTaskCheckIn(LOAD_SENSOR_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, LOAD_SENSOR_TASK_INTERVAL_MS);
    }
#else
    while (1){
        watchdogTaskCheckIn(LOAD_SENSOR_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, LOAD_SENSOR_TASK_INTERVAL_MS);
    }
#endif

}

/*********************************************************************************************************************/
/*-------------------------------------------------------TODOs-------------------------------------------------------*/
/*********************************************************************************************************************/
/*
 * The switches protect themselves in silicon (short circuit, overcurrent, overtemperature: HC latches, MC/LC retry a
 * few times then latch), so firmware current tracking is not needed for hardware protection. It is needed for
 * diagnosis, so the following still need doing:
 *
 * TODO(fault detect): firmware cannot currently tell that a switch shut a channel off. A latched or retrying channel
 *      drives IIS(FAULT) (4.4 mA min) out of IS while DEN is high, which rails ADC3 at about 4095 counts and is just
 *      published as a huge current. Add a count threshold (about 3900-4000, tune to rated currents), debounce it over
 *      2-3 cycles, keep a per channel fault bitmask and report it over CAN / as a DTC. The DBC already has a
 *      PDU_Fuse_Status message (sendCAN_PDU_Fuse_Status()) but it is 2 bytes with the old 2024 channel names, so it
 *      needs redoing for 23 channels (24 bits or more). Also catch a channel commanded ON that reads about 0 A (dead load / open circuit).
 *      Do not reset latches automatically at first, let the state machine decide (HC needs IN low long enough or a DEN
 *      pulse while IN is low).
 *
 * TODO(load limits): the switch trip point is independent of what is normal for each load. A stalled fan, a failing
 *      pump or a partly shorted harness can draw far more than normal and still be under the trip point. Add a per
 *      channel expected current range (min/max A, from the real load specs) and flag a channel outside of it.
 *
 * TODO(offset): ZERO_CURRENT_OFFSET_* are 0. Measure the offset once at task start from the grounded mux input
 *      (SENSE_ZERO_REF_MUX / SENSE_ZERO_REF_INPUT), averaged over 16-32 samples, with a plausibility check and the
 *      constants as the fallback. Y7 cannot be used to check the mux select bit order (7 = 0b111 in either order).
 *
 * TODO(noise): each reading is a single adcData[0] sample. Grow ADC_BUFFER_LENGTH (e.g. 32) and average the circular
 *      DMA buffer after the settle time, optionally with a moving average on the CAN value. Keep the fault check on the
 *      unsmoothed average.
 *
 * TODO(bench): verify the NX3L4051 select bit order (S0 = LSB assumed) and active low enable on hardware, and that ADC3
 *      really free-runs in continuous mode (a loaded channel must not bleed into the others).
 *
 * TODO(channels): canPublishCurrents() only publishes 14 channels and PDU_ChannelStatus (DBC) only has status signals
 *      for 14. DCDC fans, radio, spare MC6-8 and spare LC5-8 are measured and can be switched from the CLI
 *      (toggleChannel), but have no current or status CAN signal.
 */
