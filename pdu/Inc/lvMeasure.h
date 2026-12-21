#ifndef LV_MEASURE_H
#define LV_MEASURE_H

#include <stdint.h>
#include <stdbool.h>
#include "powerSupervisor.h"

/*
 * !!IMPORTANT!!
 * These are numbered to match which ADC channel they are connected to, don't
 * change the order or add channels unless you know what you're doing!!
 */

/* This enum is for the sense lines on ADC1, in the order of the ADC1 scan ranks */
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
    float I_Main_A;             // total LV bus current, sum of both power paths
} busMeas_t;

// This union allows us to print out the data easily
typedef union {
    busMeas_t meas_s;
    float busMeas_a[NUM_ADC1_CHANNELS];
} busMeas_u;

/* Filtered, in engineering units. Refreshed every LV_MEASURE_PERIOD_MS. */
extern busMeas_u busResults;
/* Raw counts of each channel, averaged over the last ADC1_SCANS_BUFFERED scans. Refreshed every LV_MEASURE_PERIOD_MS. */
extern volatile uint32_t ADC1_Buffer[NUM_ADC1_CHANNELS];
extern const char *diagnosticChannelNames[NUM_ADC1_CHANNELS];

/*********************************************************************************************************************/
/*------------------------------------------------------Timing-------------------------------------------------------*/
/*********************************************************************************************************************/
#define LV_MEASURE_PERIOD_MS            PS_STEP_PERIOD_MS   // measurement + power supervisor step (20 ms)
#define LV_MEASURE_WATCHDOG_TIMEOUT_MS  500U
#define LV_BUS_PUBLISH_PERIOD_MS        500U                // LV_Bus_Measurements
#define LV_POWER_STATUS_PERIOD_MS       1000U               // PDU_Power_Status, also sent when it changes ...
#define LV_POWER_STATUS_MIN_GAP_MS      100U                // ... but never closer together than this
#define LV_BATTERY_LOW_DTC_PERIOD_MS    60000U
#define LV_ADC_RESTART_DTC_PERIOD_MS    10000U
#define LV_STARTUP_BACKUP_RELEASE_MS    3000U               // see lvStartupBackupRelease()

#define PDU_PUBLISH_PERIOD_MS 1000

/*********************************************************************************************************************/
/*------------------------------------------------------Scaling------------------------------------------------------*/
/*********************************************************************************************************************/
/*
 * All from the as-built netlist (Dec 2026), with VREF+ = 3.300 V (LT1461) and 12 bit conversions:
 *   voltages   113k / 10k divider, 100 nF at the pin       12.3 V per V at the pin     100.91 counts / V
 *   currents   0.5 mOhm shunt, INA190A2 (gain 50, REF=GND) 40 A per V                   31.03 counts / A
 *   IMON       LM74930: V = 0.9 * Vsense * 2.74k / 51.1    41.4 A per V                 29.95 counts / A
 * IMON is the power path controller's own, coarser (about +-12 %) view of the same shunt. It is only reported.
 */
#define ADC1_TO_VOLTS_DIVIDER       100.9103f   // 1 / ((3.3/4096.0) / (10/(113+10)))
#define ADC1_TO_AMPS_DIVIDER        31.0303f    // 1 / ((3.3/4096.0) / (0.0005 * 50))
#define ADC1_IMON_TO_AMPS_DIVIDER   29.9535f    // 1 / ((3.3/4096.0) / (0.0005 * 0.9 * 2740 / 51.1))
// INA190 REF is GND so zero current reads about 0 (a few counts of offset at most). TODO: measure on the 2027 board
#define ADC1_CURRENT_ZERO_COUNTS    0.0f

/*
 * ADC reference check. The ADC also converts the MCU's internal 1.21 V reference, which with the factory calibration
 * value gives the real VREF+. If that is more than VREF_FAULT_MV away from 3.300 V every voltage and current above
 * would be off by the same percentage (a 3.0 V reference makes a 9.6 V battery read 10.6 V), so it is reported and
 * the readings are corrected with the measured value. Outside VREF_VALID_* the readings are not used at all.
 * The thermistors are ratiometric (pulled up to VREF+) and need no correction.
 */
#define VREF_NOMINAL_MV             3300.0f
#define VREF_FAULT_MV               100.0f
#define VREF_FAULT_CLEAR_MV         50.0f
#define VREF_FAULT_MS               1000U
#define VREF_VALID_MIN_MV           2500.0f
#define VREF_VALID_MAX_MV           3600.0f

/*********************************************************************************************************************/
/*-----------------------------------------------------Status--------------------------------------------------------*/
/*********************************************************************************************************************/
/* Bits of the PDU_Power_Flags signal in PDU_Power_Status */
#define PDU_POWER_FLAG_DCDC_PRESENT         (1U << 0)   // DCDC input at DCDC level with no fault
#define PDU_POWER_FLAG_DCDC_SUPPLYING       (1U << 1)
#define PDU_POWER_FLAG_LIPO_SUPPLYING       (1U << 2)
#define PDU_POWER_FLAG_DCDC_PATH_FAULT      (1U << 3)   // DCDC path breaker tripped
#define PDU_POWER_FLAG_LIPO_PATH_FAULT      (1U << 4)   // LiPo path breaker tripped
#define PDU_POWER_FLAG_DCDC_OVERVOLTAGE     (1U << 5)
#define PDU_POWER_FLAG_DCDC_MISSING         (1U << 6)   // HV is on but there is no DCDC
#define PDU_POWER_FLAG_LIPO_PATH_OPEN       (1U << 7)   // MCU_BAT_DISC is high
#define PDU_POWER_FLAG_DCDC_PATH_OFF        (1U << 8)   // MCU_DCDC_PATH_OFF is high (bench test switch)
#define PDU_POWER_FLAG_VREF_FAULT           (1U << 9)
#define PDU_POWER_FLAG_ADC_FAULT            (1U << 10)  // bus measurements (supervisor frozen) or load currents unusable
#define PDU_POWER_FLAG_CLOCK_FALLBACK       (1U << 11)  // crystal failed, running on the internal oscillator
#define PDU_POWER_FLAG_PACK_TEMP_TRIP       (1U << 12)  // pack too hot, too cold or (if required) thermistor lost
#define PDU_POWER_FLAG_PATH_OVERTEMP        (1U << 13)  // power path FETs too hot, loads are being shed for it
#define PDU_POWER_FLAG_LOADS_HELD           (1U << 14)  // every load is being held off (start-up, cut-off, watchdog)
#define PDU_POWER_FLAG_WATCHDOG_RESET       (1U << 15)  // this boot follows a watchdog reset of the PDU

/* Snapshot of the power system for the CLI and the slower CAN messages */
typedef struct {
    bool adcValid;              // measurements below are usable
    bool vrefFault;
    float vrefMv;               // measured VREF+
    uint32_t adcRestarts;       // times ADC1 had to be restarted since boot

    float vBus;                 // filtered
    float vDcdc;
    float vLipo;
    float iDcdc;
    float iLipo;
    float imonDcdc;
    float imonLipo;

    bool dcdcFltPin;            // true = DCDC_FLT_N is low
    bool lipoFltPin;            // true = LIPO_FLT_N is low
    bool lipoPathOpen;          // MCU_BAT_DISC is high
    bool lipoPathForcedOpen;    // ... because of the CLI override
    bool dcdcPathOff;           // MCU_DCDC_PATH_OFF is high
    bool loadsHeld;             // every load is being held off
    bool supervisorRunning;     // psStep() has run at least once

    PsOutputs_t supervisor;     // what the power supervisor last decided (events are not kept)
    uint16_t flags;             // PDU_POWER_FLAG_*
} LvPowerStatus_t;

/*********************************************************************************************************************/
/*-------------------------------------------------------API---------------------------------------------------------*/
/*********************************************************************************************************************/
float readCurrent(PDU_ADC1_Channels_t channel);     // filtered amps, for the four current channels
float readVoltage(PDU_ADC1_Channels_t channel);     // filtered volts, for the three voltage channels
uint16_t lvGetAdcRaw(PDU_ADC1_Channels_t channel);  // averaged counts
bool lvAdcDataValid(void);                          // false while ADC1 is not delivering usable data

void lvGetPowerStatus(LvPowerStatus_t *out);

/*
 * Bench test override for the LiPo power path ("path" CLI command). true holds MCU_BAT_DISC high. false hands the
 * pin back to the power supervisor, it does NOT force the path closed: nothing can override the battery protection.
 */
void lvSetLipoPathForcedOpen(bool forcedOpen);

/*
 * Backup, called from the main task. If the power supervisor has not finished its start-up check
 * LV_STARTUP_BACKUP_RELEASE_MS after boot (its task is stuck or was never created), release the start-up hold so the
 * boards are powered and the fault can be seen, rather than leaving the car dark. Does nothing once the supervisor
 * has finished that check, which takes it 1.7 s at the very most (2.5 s with a required pack thermistor missing).
 */
void lvStartupBackupRelease(void);

void printRawADCVals(void);

#endif /* end of include guard: LV_MEASURE_H */
