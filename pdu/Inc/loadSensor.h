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
 * The position of a channel in this list is also its bit in PDU_Channel_Diag and the data of the channel DTCs.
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
extern channelMeas_u channelCurrents;                  // amps. 0 for a load that is switched off
extern uint32_t rawADC3Buffer[NUM_PDU_CHANNELS];       // ADC counts of the sense line, whatever the load state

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
    SwitchType_t type;      // selects the kILIS ratio and the wire current limit
} LoadChannelCfg_t;

// U802 input Y7 is tied to GND through R801 (10k): selecting it reads the zero-current level of the ADC path
#define SENSE_ZERO_REF_MUX      SENSE_MUX_U802
#define SENSE_ZERO_REF_INPUT    7
/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/
#define MUX_INPUTS_PER_MUX  8   // NX3L4051: Y0 - Y7

#define LOAD_SENSOR_TASK_INTERVAL_MS 100
// One scan is 24 readings of 2 ms. On top of that come the CAN messages, and each of those can block for 10 ms
// when the bus is not taking messages, so the watchdog gets more room than two periods
#define LOAD_SENSOR_WATCHDOG_TIMEOUT_MS 500
// Wait after selecting a mux input (or changing DSEL) before the ADC reading is used.
// It covers the sense settling time of the switch (datasheet: under 0.4 ms) and the RC filters on the way to the ADC
// (6.9k source into 1 nF: 7 us), and it leaves the ADC time to fill its buffer with samples of the new input.
#define MUX_SETTLING_TIME_MS 2

/*
 * Current sense conversion.
 *   The switch sources I_IS = I_load / kILIS out of its IS pin into a sense resistor R_IS to ground.
 *   V_adc  = I_IS * R_IS
 *   I_load = (raw * 3.3 / 4096) / R_IS * kILIS
 * R_IS is 1.2k on every channel of the 2027 PDU
 * Full scale of the ADC is therefore 63 A on an HC channel, 15 A on an MC channel and 4.95 A on an LC channel.
 */
#define ADC3_VREF_V         3.3f
#define ADC3_FULL_SCALE     4096.0f
#define I_SENSE_RESISTOR_OHM 1200.0f

#define KILIS_HC 22900.0f   // BTS7002-1EPP (datasheet typ. at nominal load)
#define KILIS_MC 5450.0f    // BTS7008-2EPA (datasheet typ. at nominal load)
#define KILIS_LC 1800.0f    // BTS7040-2EPA (datasheet typ. at nominal load)

#define ADC3_COUNTS_TO_AMPS(kilis) (((ADC3_VREF_V / ADC3_FULL_SCALE) / I_SENSE_RESISTOR_OHM) * (kilis))

// ADC counts a switch reports at zero load current, on top of the offset of the ADC path (which is measured every
// scan on the grounded mux input, see SENSE_ZERO_REF_*). TODO: measure on the 2027 board
#define ZERO_CURRENT_OFFSET_HC 0.0f
#define ZERO_CURRENT_OFFSET_MC 0.0f
#define ZERO_CURRENT_OFFSET_LC 0.0f

/*
 * Protection (all of it runs in the load sensor task, once per scan).
 *
 * 1. Tripped switch. A switch that has shut its load off by itself (short circuit, overload, over temperature)
 *    drives its fault current into the sense line (at least 4.4 mA, datasheet), which rails the ADC. The HC switches
 *    latch off at once, the MC / LC switches try again five times by themselves (up to 100 ms apart) and then latch.
 *    A latched switch only comes back after its IN pin has been low for more than 100 ms.
 *    Firmware: sense line at the fault level for LOAD_TRIP_DEBOUNCE_SCANS scans in a row while the load is on ->
 *    load off for LOAD_TRIP_OFF_TIME_MS (that clears the latch), then on again. After LOAD_TRIP_MAX_RETRIES retries
 *    it is locked out until whoever owns the load commands it off and then on again.
 *
 * 2. Wire protection (I2t). The switches trip at several times the current the harness is good for, so a load that
 *    draws too much without being a short would not be stopped. A simple thermal model per channel:
 *        heat += dt / tau * ((I / limit)^2 - heat)
 *    trips at LOAD_I2T_TRIP_LEVEL. With the values below: 10 % over the limit trips after 24 s, 50 % over after 7 s,
 *    twice the limit after 3 s, three times after 1.3 s, and a current at the limit never does. After a trip the
 *    load comes back once the model has cooled to LOAD_I2T_RETRY_LEVEL (about 8 s), with the same retry count.
 *    Limits are from the 2027 PDU build spec. TODO(team): confirm per load, two acc fans share HC6 and two HC7.
 */
#define LOAD_SENSE_FAULT_COUNTS     3900.0f     // 3.14 V at the ADC: HC 60 A, MC 14.3 A, LC 4.7 A
#define LOAD_TRIP_DEBOUNCE_SCANS    5U          // 0.5 s: longer than the five automatic restarts of an MC / LC switch
#define LOAD_TRIP_OFF_TIME_MS       1000U
#define LOAD_TRIP_MAX_RETRIES       3U
#define LOAD_TRIP_FORGET_SCANS      300U        // on for 30 s without a fault: the retry count starts again

#define LOAD_WIRE_PROTECTION_ENABLED 1          // 0 = no I2t trips (the model still runs and is shown on the CLI)
#define LOAD_WIRE_LIMIT_HC_A        15.0f
#define LOAD_WIRE_LIMIT_MC_A        7.5f
#define LOAD_WIRE_LIMIT_LC_A        3.5f
#define LOAD_I2T_TAU_S              10.0f
#define LOAD_I2T_TRIP_LEVEL         1.1f
#define LOAD_I2T_RETRY_LEVEL        0.5f

// A load that is on and reads less than this is counted as an open load (reported only, nothing is switched).
// About 20 ADC counts on every switch type. TODO: check against the no-load readings on the bench
#define LOAD_OPEN_LOAD_HC_A         0.30f
#define LOAD_OPEN_LOAD_MC_A         0.08f
#define LOAD_OPEN_LOAD_LC_A         0.03f
#define LOAD_OPEN_LOAD_SCANS        3U

// A load that is off still reports about 1.9 - 3.5 mA on its sense line if something else is holding its output up
// (harness shorted to battery, back feed from another supply, a motor that is still spinning). Reported only.
#define LOAD_OFF_STATE_HIGH_COUNTS  2000.0f

// The grounded mux input has to read close to zero. If it does not, a mux select line or the ADC path is broken and
// no reading can be trusted: trip detection and wire protection are paused (the switches still protect themselves)
#define SENSE_ZERO_MAX_COUNTS       60.0f       // 48 mV
#define SENSE_ZERO_FAULT_SCANS      10U

typedef enum {
    LOAD_PROT_OK,           // nothing wrong
    LOAD_PROT_COOLDOWN,     // tripped: held off, will be switched on again by itself
    LOAD_PROT_LOCKED_OUT    // tripped too often: held off until the load is commanded off and then on again
} LoadProtState_t;

typedef enum {
    LOAD_FAULT_NONE,
    LOAD_FAULT_TRIPPED,     // the switch shut the load off by itself (short circuit, overload, over temperature)
    LOAD_FAULT_OVERCURRENT  // firmware wire protection (I2t)
} LoadFault_t;

typedef struct {
    float amps;                 // what is reported for the channel
    uint16_t raw;               // ADC counts of the sense line
    float limitAmps;            // wire protection limit
    uint8_t heatPercent;        // wire protection model, trips at 100
    LoadProtState_t state;
    LoadFault_t lastFault;      // most recent trip since boot
    uint8_t trips;              // trips counted towards the lockout
    bool openLoad;              // on, but (almost) no current
    bool offStateHigh;          // off, but something is holding the output up
} LoadChannelDiag_t;

/*********************************************************************************************************************/
/*------------------------------------------------Function Prototypes------------------------------------------------*/
/*********************************************************************************************************************/
// Look up a channel by its CLI label (case insensitive, len = length of the label string). Returns -1 if unknown.
int channelFromLabel(const char *label, size_t len);

// Force a channel to report a given current (for testing / HIL) instead of the measured one. While the load is on,
// the protection sees the forced current too, so this is also how the trip and wire protection logic is tested on
// the bench without a real fault. Returns false for an invalid channel.
bool loadSensorSetCurrentOverride(PDU_Channels_t channel, float amps);
void loadSensorClearCurrentOverride(PDU_Channels_t channel);
bool loadSensorIsCurrentOverridden(PDU_Channels_t channel);

// Protection state of one channel (CLI). Returns false for an invalid channel.
bool loadSensorGetChannelDiag(PDU_Channels_t channel, LoadChannelDiag_t *out);

// false while the current sense readings cannot be trusted (ADC3 not converting, or the zero reference is off)
bool loadSensorSenseValid(void);

// ADC counts read on the grounded mux input (filtered)
float loadSensorZeroCounts(void);

#endif /* LOAD_SENSOR_H_ */
