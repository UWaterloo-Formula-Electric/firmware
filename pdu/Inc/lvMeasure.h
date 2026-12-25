/*
 * Measures the LV power system on ADC1 (bus, DCDC and LiPo voltages and currents) and acts on it. Every 20 ms it:
 *   1. averages, converts and filters the readings
 *   2. gives them to powerSupervisor.c, which decides what to do
 *   3. does it: turns loads off, sheds loads, connects or disconnects the LiPo
 *   4. reports it (lvReport.c)
 */
#ifndef LV_MEASURE_H
#define LV_MEASURE_H

#include <stdint.h>
#include <stdbool.h>
#include "powerSupervisor.h"

// Sense lines on ADC1. The order has to match the scan ranks in CubeMX and busMeas_t below, don't change it
typedef enum PDU_ADC1_Channels_t {
    V_Bus_Channel,              // ADC Channel 0
    V_DCDC_Channel,             // ADC Channel 1
    V_Lipo_Channel,             // ADC Channel 2
    I_DCDC_Channel,             // ADC Channel 4
    I_Lipo_Channel,             // ADC Channel 5
    IMon_DCDC_Channel,          // ADC Channel 6
    IMon_Lipo_Channel,          // ADC Channel 7
    NTC_FET_D_Channel,          // ADC Channel 11
    NTC_FET_B_Channel,          // ADC Channel 12
    NTC_Charger_Channel,        // ADC Channel 13
    Lipo_Therm_Channel,         // ADC Channel 15
    NUM_ADC1_CHANNELS           // Total = 11
} PDU_ADC1_Channels_t;

typedef struct {
    float V_Bus_Channel_V;
    float V_DCDC_Channel_V;
    float V_Lipo_Channel_V;
    float I_DCDC_Channel_A;
    float I_Lipo_Channel_A;
    float IMon_DCDC_Channel_A;
    float IMon_Lipo_Channel_A;
    float NTC_FET_D_Channel_C;      // -100 = no valid reading
    float NTC_FET_B_Channel_C;
    float NTC_Charger_Channel_C;
    float Lipo_Therm_Channel_C;
    float I_Main_A;                 // total LV bus current, sum of both power paths
} busMeas_t;

// This union allows us to print out the data easily
typedef union {
    busMeas_t meas_s;
    float busMeas_a[NUM_ADC1_CHANNELS];
} busMeas_u;

extern busMeas_u busResults;                                // filtered volts, amps and C
extern volatile uint32_t ADC1_Buffer[NUM_ADC1_CHANNELS];    // averaged ADC counts
extern const char *diagnosticChannelNames[NUM_ADC1_CHANNELS];

// Timing
#define LV_MEASURE_PERIOD_MS            PS_STEP_PERIOD_MS   // 20 ms
#define LV_MEASURE_WATCHDOG_TIMEOUT_MS  500
#define LV_ADC_RESTART_DTC_PERIOD_MS    10000
#define LV_STARTUP_BACKUP_RELEASE_MS    3000                // see lvStartupBackupRelease()

/*
 * ADC counts per volt or amp, from the 2027 schematic with a 3.3 V reference and a 12 bit ADC
 *   voltages: 113k / 10k divider
 *   currents: 0.5 mOhm shunt, INA190A2 with a gain of 50
 *   IMON:     the power path controller's own reading of the same shunt, about 12% accurate so it is only reported
 */
#define ADC1_TO_VOLTS_DIVIDER       100.9103f   // 1 / ((3.3/4096.0) / (10/(113+10)))
#define ADC1_TO_AMPS_DIVIDER        31.0303f    // 1 / ((3.3/4096.0) / (0.0005 * 50))
#define ADC1_IMON_TO_AMPS_DIVIDER   29.9535f    // 1 / ((3.3/4096.0) / (0.0005 * 0.9 * 2740 / 51.1))
#define ADC1_CURRENT_ZERO_COUNTS    0.0f        // counts at 0 A. TODO: measure on the 2027 board

// ADC reference check. If VREF+ isn't 3.3 V every voltage and current is off by the same percentage
#define VREF_NOMINAL_MV             3300.0f
#define VREF_FAULT_MV               100.0f      // this far off: send a DTC and correct the readings
#define VREF_FAULT_CLEAR_MV         50.0f
#define VREF_FAULT_MS               1000
#define VREF_VALID_MIN_MV           2500.0f     // outside of these the readings aren't used at all
#define VREF_VALID_MAX_MV           3600.0f

// Bits of the PDU_Power_Flags signal in PDU_Power_Status
#define PDU_POWER_FLAG_DCDC_PRESENT         (1 << 0)    // DCDC input at DCDC level with no fault
#define PDU_POWER_FLAG_DCDC_SUPPLYING       (1 << 1)
#define PDU_POWER_FLAG_LIPO_SUPPLYING       (1 << 2)
#define PDU_POWER_FLAG_DCDC_PATH_FAULT      (1 << 3)    // DCDC path breaker tripped
#define PDU_POWER_FLAG_LIPO_PATH_FAULT      (1 << 4)    // LiPo path breaker tripped
#define PDU_POWER_FLAG_DCDC_OVERVOLTAGE     (1 << 5)
#define PDU_POWER_FLAG_DCDC_MISSING         (1 << 6)    // HV is on but there is no DCDC
#define PDU_POWER_FLAG_LIPO_PATH_OPEN       (1 << 7)    // MCU_BAT_DISC is high
#define PDU_POWER_FLAG_DCDC_PATH_OFF        (1 << 8)    // MCU_DCDC_PATH_OFF is high (bench test switch)
#define PDU_POWER_FLAG_VREF_FAULT           (1 << 9)
#define PDU_POWER_FLAG_ADC_FAULT            (1 << 10)   // bus measurements or load currents can't be used
#define PDU_POWER_FLAG_CLOCK_FALLBACK       (1 << 11)   // crystal failed, running on the internal oscillator
#define PDU_POWER_FLAG_PACK_TEMP_TRIP       (1 << 12)   // pack too hot, too cold or (if required) thermistor lost
#define PDU_POWER_FLAG_PATH_OVERTEMP        (1 << 13)   // power path FETs too hot, loads are being shed for it
#define PDU_POWER_FLAG_LOADS_HELD           (1 << 14)   // every load is off (startup, cutoff or after a crash)
#define PDU_POWER_FLAG_WATCHDOG_RESET       (1 << 15)   // the PDU crashed before this boot

// Everything about the power system in one cycle, for the CLI and CAN
typedef struct {
    bool adcValid;              // the measurements can be used
    bool vrefFault;
    float vrefMv;               // measured VREF+
    uint32_t adcRestarts;       // since boot
    busMeas_t meas;

    bool dcdcFltPin;            // true = DCDC_FLT_N is low
    bool lipoFltPin;            // true = LIPO_FLT_N is low
    bool lipoPathOpen;          // MCU_BAT_DISC is high
    bool lipoPathForcedOpen;    // ... because of the CLI
    bool dcdcPathOff;           // MCU_DCDC_PATH_OFF is high
    bool loadsHeld;             // every load is being held off
    bool supervisorRunning;     // psStep() has run at least once

    PsOutputs_t supervisor;     // what the power supervisor last decided (events are not kept)
    uint16_t flags;             // PDU_POWER_FLAG_*
} LvPowerStatus_t;

uint16_t lvGetAdcRaw(PDU_ADC1_Channels_t channel);  // averaged counts
bool lvAdcDataValid(void);                          // false while ADC1 has no usable data
void lvGetPowerStatus(LvPowerStatus_t *out);
void printRawADCVals(void);

// "path" CLI command. true disconnects the LiPo, false lets the power supervisor decide again
void lvSetLipoPathForcedOpen(bool forcedOpen);

// Called from the main task. Turns the loads on without a battery check if the lvMeasure task isn't running 3 s after boot
void lvStartupBackupRelease(void);

#endif /* LV_MEASURE_H */
