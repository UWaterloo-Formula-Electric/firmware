/**
 *******************************************************************************
 * @file    loadSensor.h
 * @author	Rijin + Jacky Lim / Harry 
 * @date    Oct 2024 / Dec 2026
 *
 * 2027 PDU: 23 load channels sensed through two 8:1 muxes (U801, U802) that
 * share one ADC line (ADC_IS)
 *
 *******************************************************************************
 */
#ifndef LOAD_SENSOR_H_
#define LOAD_SENSOR_H_

/*********************************************************************************************************************/
/*-----------------------------------------------------Includes------------------------------------------------------*/
/*********************************************************************************************************************/
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/*
 * channels listed in board order (HC1-7, MC1-8, LC1-8), matching the load notes on the 2027 PDU schematic.
 * Names of loads that already existed on the 2025 PDU are unchanged so other files keep working.
 */
typedef enum PDU_Channels_t {
    // High current switches (BTS7002-1EPP, single channel)
    Pump_1_Channel,         // HC1
    Pump_2_Channel,         // HC2
    Radiator_Channel_1,     // HC3: Rad fan 1
    Radiator_Channel_2,     // HC4: Rad fan 2
    DCDC_Fans_Channel,      // HC5: DCDC stage 1 and 2 fans
    ACC_Fans_Channel_1,     // HC6: Acc fans 1 and 2
    ACC_Fans_Channel_2,     // HC7: Acc fans 3 and 4

    // Medium current switches (BTS7008-2EPA, dual channel)
    VCU_Channel,            // MC1
    BMU_Channel,            // MC2: BMU + HVB
    INV_Channel,            // MC3
    Motec_Channel,          // MC4
    ACC_Fans_Channel_3,     // MC5: Acc fan 5
    Spare_MC6_Channel,      // MC6
    Spare_MC7_Channel,      // MC7
    Spare_MC8_Channel,      // MC8

    // Low current switches (BTS7040-2EPA, dual channel)
    Brake_Light_Channel,    // LC1
    Transponder_Channel,    // LC2
    Lap_Beacon_Channel,     // LC3
    Radio_Channel,          // LC4: Radio board
    Spare_LC5_Channel,      // LC5
    Spare_LC6_Channel,      // LC6
    Spare_LC7_Channel,      // LC7
    Spare_LC8_Channel,      // LC8
    NUM_PDU_CHANNELS
} PDU_Channels_t;

// Must stay in the same order as PDU_Channels_t (it is overlaid on meas_a below)
// consider replacing with not a union in the future
typedef struct {
    float Pump_1_Channel_A;
    float Pump_2_Channel_A;
    float Radiator_Channel_1_A;
    float Radiator_Channel_2_A;
    float DCDC_Fans_Channel_A;
    float ACC_Fans_Channel_1_A;
    float ACC_Fans_Channel_2_A;

    float VCU_Channel_A;
    float BMU_Channel_A;
    float INV_Channel_A;
    float Motec_Channel_A;
    float ACC_Fans_Channel_3_A;
    float Spare_MC6_Channel_A;
    float Spare_MC7_Channel_A;
    float Spare_MC8_Channel_A;

    float Brake_Light_Channel_A;
    float Transponder_Channel_A;
    float Lap_Beacon_Channel_A;
    float Radio_Channel_A;
    float Spare_LC5_Channel_A;
    float Spare_LC6_Channel_A;
    float Spare_LC7_Channel_A;
    float Spare_LC8_Channel_A;
} ChannelMeas_t;

// This union allows us to print out the data easily
typedef union {
    ChannelMeas_t meas_s;
    float meas_a[NUM_PDU_CHANNELS];
} channelMeas_u;

// Catches a channel added to PDU_Channels_t but not to ChannelMeas_t (or the other way round)
_Static_assert(sizeof(ChannelMeas_t) == NUM_PDU_CHANNELS * sizeof(float),
               "ChannelMeas_t needs exactly one float per PDU_Channels_t entry, in the same order");

extern const char *channelNames[NUM_PDU_CHANNELS];     // display name + board ref, e.g. "Pump 1 (HC1)"
extern const char *channelLabels[NUM_PDU_CHANNELS];    // short CLI label, e.g. "pump1"
extern channelMeas_u channelCurrents;
extern uint32_t rawADC3Buffer[NUM_PDU_CHANNELS];

/*
 * 2027 PDU current sense routing: load channel -> (mux, mux input, DSEL level).
 *
 * Each switch's IS pin goes through its 1.2k sense resistor and a filter to one input of one of two NX3L4051 muxes
 * (U801, U802). Both mux outputs are tied together on MUX_Z -> ADC_IS (PA3, ADC3_IN3), so only one mux may be
 * enabled at a time.
 * Dual switches (MC, LC) have one IS pin shared by two loads: DSEL low reports OUT0 (the odd load, e.g. MC1) and
 * DSEL high reports OUT1 (the even load, e.g. MC2). DSEL is a single net shared by every dual switch.
 * The row for every channel is in CHANNEL_CFG in loadSensor.c.
 */
typedef enum {
    SENSE_MUX_U801,     // enabled by MCU_MUX_E0_N (active low)
    SENSE_MUX_U802,     // enabled by MCU_MUX_E1_N (active low)
    NUM_SENSE_MUXES
} SenseMux_t;

typedef enum {
    DSEL_LOW,           // report OUT0 of a dual switch
    DSEL_HIGH,          // report OUT1 of a dual switch
    DSEL_DONT_CARE      // single channel switch (HC), it has no DSEL pin
} DselLevel_t;

typedef enum {
    SWITCH_HC,          // BTS7002-1EPP, single channel
    SWITCH_MC,          // BTS7008-2EPA, dual channel
    SWITCH_LC,          // BTS7040-2EPA, dual channel
    NUM_SWITCH_TYPES
} SwitchType_t;

typedef struct {
    SenseMux_t mux;         // which mux the load's IS line is on
    uint8_t muxInput;       // mux input Y0-Y7, driven onto MCU_MUX_S0-S2 (S0 = LSB)
    DselLevel_t dsel;       // DSEL level needed to see this load on the shared IS pin
    SwitchType_t type;      // selects the kILIS ratio
} LoadChannelCfg_t;

// U802 input Y7 is tied to GND through R801 (10k): selecting it reads the zero-current level of the ADC path
#define SENSE_ZERO_REF_MUX      SENSE_MUX_U802
#define SENSE_ZERO_REF_INPUT    7
/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/
#define MUX_INPUTS_PER_MUX  8   // NX3L4051: Y0 - Y7

#define LOAD_SENSOR_TASK_INTERVAL_MS 100
// Sense settling time after a DSEL change: datasheet max is 20 us (60 us at small loads).
// The reading is taken MUX_SETTLING_TIME_MS after this anyway, so the small load case is covered
#define SETTLING_TIME_AFTER_CHANNEL_CHANGE_LOW_TO_HIGH_US 20
#define SETTLING_TIME_AFTER_CHANNEL_CHANGE_HIGH_TO_LOW_US 20
#define MUX_SETTLING_TIME_MS 2  // Wait after selecting a mux input before taking the ADC reading

/*
 * Current sense conversion.
 *   The switch sources I_IS = I_load / kILIS out of its IS pin into a sense resistor R_IS to ground.
 *   V_adc  = I_IS * R_IS
 *   I_load = (raw * 3.3 / 4096) / R_IS * kILIS
 * R_IS is 1.2k on every channel of the 2027 PDU
 */
#define ADC3_VREF_V         3.3f
#define ADC3_FULL_SCALE     4096.0f
#define I_SENSE_RESISTOR_OHM 1200.0f

#define KILIS_HC 22900.0f   // BTS7002-1EPP (datasheet typ. at nominal load)
#define KILIS_MC 5450.0f    // BTS7008-2EPA (datasheet typ. at nominal load)
#define KILIS_LC 1800.0f    // BTS7040-2EPA (datasheet typ. at nominal load)

#define ADC3_COUNTS_TO_AMPS(kilis) (((ADC3_VREF_V / ADC3_FULL_SCALE) / I_SENSE_RESISTOR_OHM) * (kilis))

// ADC counts read at zero load current. TODO: measure on the 2027 board
#define ZERO_CURRENT_OFFSET_HC 0.0f
#define ZERO_CURRENT_OFFSET_MC 0.0f
#define ZERO_CURRENT_OFFSET_LC 0.0f

/*********************************************************************************************************************/
/*------------------------------------------------Function Prototypes------------------------------------------------*/
/*********************************************************************************************************************/
// Look up a channel by its CLI label (case insensitive, len = length of the label string). Returns -1 if unknown.
int channelFromLabel(const char *label, size_t len);

// Force a channel to report a given current (for testing / HIL) instead of the measured one. The measurement still
// runs, its result is just replaced. Returns false for an invalid channel.
bool loadSensorSetCurrentOverride(PDU_Channels_t channel, float amps);
void loadSensorClearCurrentOverride(PDU_Channels_t channel);
bool loadSensorIsCurrentOverridden(PDU_Channels_t channel);

#endif /* LOAD_SENSOR_H_ */
