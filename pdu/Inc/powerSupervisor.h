/**
 *******************************************************************************
 * @file    powerSupervisor.h
 * @date    Dec 2026
 * @brief   Decision logic for the two power paths of the 2027 PDU: which source is feeding the bus, LiPo
 *          protection (low voltage and pack temperature cut-off), load shedding and power path faults.
 *
 * This file and powerSupervisor.c are plain C with no HAL or FreeRTOS in them on purpose: the same code is
 * compiled on a PC and run against scripted scenarios (pdu/Test/powerSupervisorTest.c). lvMeasure.c feeds it the
 * filtered measurements every PS_STEP_PERIOD_MS and acts on what it returns.
 *
 * Hardware it is written around (2027 PDU, as-built netlist Dec 2026):
 *   - DCDC path (U101 LM74930): UVLO on 9.00 V / off 8.25 V, OV off 15.54 V, breaker 79.6 A, retry 10.7 s
 *   - LiPo path (U201 LM74930): UVLO on 8.22 V / off 7.54 V, breaker 70.5 A, retry 10.7 s
 *   - Both are ideal diodes onto VBUS: the higher source feeds the bus, nothing flows backwards.
 *   - DCDC is 13.79 V (TDK i7A) and comes up about 1 s after HV. LiPo is 3S: 12.6 V full, 9.6 V = 3.2 V/cell.
 *   - LiPo is 3S 22 Ah. The DCDC limit is 720 W (52 A).
 *   - MCU_BAT_DISC opens the LiPo path. There is no latch: when the board dies, C220 keeps the path open for a
 *     few seconds, then it closes again and the board reboots. So a flat battery ends up in a slow hiccup
 *     (about 0.4 s on, a few seconds off, no loads, roughly 20 mA average) until someone turns GLVMS off.
 *     That is expected and is what the build spec describes.
 *******************************************************************************
 */
#ifndef POWER_SUPERVISOR_H_
#define POWER_SUPERVISOR_H_

#include <stdint.h>
#include <stdbool.h>

/*********************************************************************************************************************/
/*----------------------------------------------------Thresholds-----------------------------------------------------*/
/*********************************************************************************************************************/
#define PS_STEP_PERIOD_MS               20U

/* DCDC healthy: input at DCDC level with its fault flag clear (build spec: "> ~13 V with DCDC_FLT_N high") */
#define PS_DCDC_PRESENT_RISE_V          13.0f
#define PS_DCDC_PRESENT_FALL_V          12.5f
#define PS_DCDC_PRESENT_ON_MS           100U
#define PS_DCDC_PRESENT_OFF_MS          40U

/* A source counts as supplying when its path carries more than this (hysteresis) */
#define PS_SUPPLYING_ON_A               1.0f
#define PS_SUPPLYING_OFF_A              0.5f
/* A source input within this of VBUS is the one holding the bus up. The drop over the FETs and shunt is under 0.4 V
 * at 70 A and the two dividers can disagree by 0.2 V, so 1 V. The DCDC (13.79 V) sits 1.2 V above a full LiPo. */
#define PS_SOURCE_NEAR_BUS_V            1.0f
#define PS_SOURCE_MIN_V                 6.0f

/* LiPo protection (3S). Only acts while the LiPo is the source: with a healthy DCDC the LiPo cannot discharge.
 * The ESF describes this protection too: the cut-off voltage it quotes has to be PS_BATT_CUTOFF_V. */
#define PS_STARTUP_SETTLE_MS            200U    // measurements must have been valid this long before the boot check
#define PS_STARTUP_NO_ADC_MS            1500U   // no valid measurements by then: run unprotected rather than not at all
#define PS_BATT_BOOT_MIN_V              9.9f    // below this at boot with no DCDC: do not turn anything on
#define PS_BATT_CUTOFF_V                9.6f    // 3.2 V/cell
#define PS_BATT_CUTOFF_MS               2000U
#define PS_BATT_LOW_V                   10.2f   // 3.4 V/cell: warn and shed one level, again every PS_BATT_LOW_MS it stays there
#define PS_BATT_LOW_MS                  5000U
#define PS_BATT_LOW_CLEAR_V             10.6f
#define PS_BATT_LOW_CLEAR_MS            5000U
#define PS_CUTOFF_LOADS_OFF_MS          300U    // loads off (and the DTC out) this long before the LiPo path is opened
#define PS_BATT_RECONNECT_V             10.6f   // close the LiPo path again if the DCDC is carrying the bus and the pack
#define PS_BATT_RECONNECT_MS            10000U  // has recovered to this
#define PS_BUS_ALIVE_MIN_V              9.0f    // after a disconnect: bus still up and above the LiPo = another source
#define PS_BUS_ALIVE_MS                 1000U

/*
 * Pack temperature (thermistor on the pack, J3-19/20). A LiPo may typically be discharged between -20 C and 60 C;
 * outside that the pack is taken off the bus. Check both limits against the data sheet of the pack that is fitted.
 * The ESF describes this protection (the draft of Dec 2026 said -20 to 60 C), so keep the two in step.
 */
#define PS_PACK_OVERTEMP_C              60.0f
#define PS_PACK_OVERTEMP_CLEAR_C        55.0f
#define PS_PACK_UNDERTEMP_C             (-20.0f)
#define PS_PACK_UNDERTEMP_CLEAR_C       (-15.0f)
#define PS_PACK_TEMP_TRIP_MS            5000U
#define PS_PACK_TEMP_CLEAR_MS           10000U
#define PS_PACK_SENSOR_LOST_MS          10000U  // optional sensor went invalid while tripped: nothing to judge by, release
// A required thermistor (packSensorRequired) with no reading for this long is a trip of its own. At boot the loads
// are held off until it reads or this runs out, so PS_STARTUP_NO_ADC_MS plus this must stay under
// LV_STARTUP_BACKUP_RELEASE_MS (checked in lvMeasure.c).
#define PS_PACK_SENSOR_FAULT_MS         1000U

/*
 * Load shedding (build spec: "ADC_I_DCDC > 48 A, or LiPo supplying while the DCDC is present").
 * One level is shed each time one of these holds for its time: DCDC over PS_DCDC_SHED_A, LiPo over PS_LIPO_SHED_A,
 * both sources feeding the bus at once (the DCDC cannot carry the load alone), LiPo alone below PS_BATT_LOW_V,
 * power path FETs over PS_PATH_OVERTEMP_C.
 * One level is given back after PS_SHED_RESTORE_MS of calm. If giving it back trips again within PS_SHED_RETRIP_MS,
 * the wait doubles (up to PS_SHED_RESTORE_MAX_MS), so a load the source cannot carry is not retried every 10 s.
 */
#define PS_SHED_MAX_LEVEL               3U      // must match LOAD_SHED_MAX_LEVEL in loadChannels.h
#define PS_DCDC_SHED_A                  48.0f
#define PS_DCDC_SHED_MS                 1000U
#define PS_LIPO_ASSIST_A                2.0f
#define PS_LIPO_ASSIST_MS               2000U
#define PS_LIPO_SHED_A                  60.0f   // LiPo path breaker is 70.5 A
#define PS_LIPO_SHED_MS                 500U
#define PS_DCDC_RESTORE_A               35.0f
#define PS_LIPO_RESTORE_A               40.0f
#define PS_SHED_RESTORE_MS              10000U  // calm for this long before one level is given back
#define PS_SHED_RESTORE_MAX_MS          160000U // each re-trip within PS_SHED_RETRIP_MS doubles the wait, up to this
#define PS_SHED_RETRIP_MS               30000U
#define PS_SHED_BACKOFF_RESET_MS        60000U

/*
 * Power path FETs too hot (the two NTCs next to the ideal diode FETs): shed one level each PS_PATH_OVERTEMP_MS it
 * stays there, the same way as for an overload. Less load is the only thing that cools them.
 */
#define PS_PATH_OVERTEMP_C              105.0f  // same as NTC_FET_CRITICAL_C in tempSensor.h
#define PS_PATH_OVERTEMP_MS             5000U
#define PS_PATH_OVERTEMP_CLEAR_C        95.0f   // nothing is given back above this

/* Power path fault flags. FLT is also low in UVLO/OV, so it only counts as a trip with the input in range. */
#define PS_PATH_FLT_MS                  100U
#define PS_DCDC_FLT_VALID_MIN_V         9.5f
#define PS_DCDC_FLT_VALID_MAX_V         15.0f
#define PS_LIPO_FLT_VALID_MIN_V         8.6f
#define PS_DCDC_OVERVOLTAGE_V           15.6f
#define PS_DCDC_OVERVOLTAGE_MS          100U
// HV on this long with no DCDC. The BMU enables the DCDC when it reports HV on; stage 1 then waits 0.5 to 1.7 s and
// the PDU needs another 0.12 s to call it present, so the slowest good start is about 1.8 s.
#define PS_DCDC_MISSING_MS              3000U

/*********************************************************************************************************************/
/*------------------------------------------------------Types--------------------------------------------------------*/
/*********************************************************************************************************************/
/* Values match the VAL_ table of PDU_Power_Source in the DBC */
typedef enum {
    PS_SOURCE_UNKNOWN = 0,
    PS_SOURCE_LIPO_ONLY = 1,
    PS_SOURCE_DCDC = 2,
    PS_SOURCE_DCDC_AND_LIPO = 3,    // DCDC is sagging and the LiPo is helping
} PsSource_t;

/* Values match the VAL_ table of PDU_Battery_State in the DBC */
typedef enum {
    PS_BATT_STARTUP = 0,                // boot: loads held off until the battery has been checked
    PS_BATT_OK = 1,
    PS_BATT_LOW = 2,                    // on the LiPo alone and below PS_BATT_LOW_V: loads are being shed
    PS_BATT_CUTOFF_PENDING = 3,         // every load off, LiPo path about to be opened
    PS_BATT_DISCONNECTED = 4,           // LiPo path open (low voltage)
    PS_BATT_TEMP_DISCONNECTED = 5,      // LiPo path open (pack temperature protection, see PsPackTemp_t)
} PsBattery_t;

/* Why the pack temperature protection has tripped. Values match the VAL_ table of PDU_Pack_Temp_Trip in the DBC
 * and the data of the PDU_Pack_Temp_Critical DTC */
typedef enum {
    PS_PACK_TEMP_OK = 0,
    PS_PACK_TEMP_HOT = 1,               // at or above PS_PACK_OVERTEMP_C
    PS_PACK_TEMP_COLD = 2,              // at or below PS_PACK_UNDERTEMP_C
    PS_PACK_TEMP_NO_SENSOR = 3,         // the thermistor is required and gives no reading
} PsPackTemp_t;

/* One shot events returned by psStep(), for DTCs and logging */
#define PS_EVENT_BATTERY_LOW            (1UL << 0)
#define PS_EVENT_CUTOFF_LOW_BATTERY     (1UL << 1)
#define PS_EVENT_CUTOFF_PACK_TEMP       (1UL << 2)  // the reason is in PsOutputs_t.packTrip
#define PS_EVENT_LIPO_RECONNECTED       (1UL << 3)
#define PS_EVENT_SHED_CHANGED           (1UL << 4)
#define PS_EVENT_DCDC_PATH_FAULT        (1UL << 5)
#define PS_EVENT_LIPO_PATH_FAULT        (1UL << 6)
#define PS_EVENT_DCDC_OVERVOLTAGE       (1UL << 7)
#define PS_EVENT_DCDC_MISSING           (1UL << 8)
#define PS_EVENT_STARTUP_UNCHECKED      (1UL << 9)  // start-up hold released without ever seeing a valid measurement
#define PS_EVENT_DCDC_PRESENT           (1UL << 10)
#define PS_EVENT_DCDC_LOST              (1UL << 11)
#define PS_EVENT_STARTUP_DONE           (1UL << 12)
#define PS_EVENT_DISCONNECT_FAILED      (1UL << 13) // LiPo path commanded open, pack still delivering: loads now off

typedef struct {
    uint32_t nowMs;         // free running millisecond counter (wrap is fine)
    bool valid;             // false = ADC not running or reference implausible: hold every decision
    float vBus;             // filtered, volts
    float vDcdc;
    float vLipo;
    float iDcdc;            // filtered, amps
    float iLipo;
    bool dcdcFlt;           // true = DCDC_FLT_N pin is low
    bool lipoFlt;           // true = LIPO_FLT_N pin is low
    bool hvOn;              // HV_Power_State from the BMU
    bool packTempValid;
    float packTempC;
    bool packSensorRequired; // true: no pack temperature reading is itself a reason to take the pack off the bus
    bool pathTempValid;     // hottest of the power path FET thermistors
    float pathTempC;
} PsInputs_t;

typedef struct {
    PsBattery_t battery;
    PsSource_t source;
    uint8_t shedLevel;      // 0..PS_SHED_MAX_LEVEL
    bool cutoffLoads;       // hold every load off (start-up hold and cut-off)
    bool openLipoPath;      // drive MCU_BAT_DISC high
    bool dcdcPresent;
    bool dcdcSupplying;
    bool lipoSupplying;
    bool dcdcPathFault;
    bool lipoPathFault;
    bool dcdcOvervoltage;
    bool dcdcMissing;
    PsPackTemp_t packTrip;  // not PS_PACK_TEMP_OK: the pack is (being) taken off the bus for its temperature
    bool pathOvertemp;      // power path FETs over PS_PATH_OVERTEMP_C (loads are being shed for it)
    uint32_t events;        // PS_EVENT_* that happened during this step
} PsOutputs_t;

typedef struct {
    bool active;
    uint32_t sinceMs;
} PsTimer_t;

/* Internal state. Treat as opaque, psInit() it once. */
typedef struct {
    bool started;
    bool everValid;             // measurements have been valid without a break since firstValidMs
    uint32_t startMs;
    uint32_t firstValidMs;

    PsBattery_t battery;
    bool packTempCutoff;        // the pending / active disconnect is for pack temperature, not voltage
    uint32_t pendingSinceMs;
    bool busAlive;              // in a disconnected state: something else is holding the bus up, loads may run

    bool dcdcPresent;
    bool dcdcSupplying;
    bool lipoSupplying;
    PsPackTemp_t packTrip;
    bool dcdcPathFault;
    bool lipoPathFault;
    bool dcdcOvervoltage;
    bool dcdcMissing;
    bool pathOvertemp;

    uint8_t overloadShed;
    uint32_t restoreMs;
    bool haveRestored;
    uint32_t lastRestoreMs;

    PsTimer_t tDcdcOn, tDcdcOff;
    PsTimer_t tLow, tLowClear, tCutoff, tReconnect, tBusAlive;
    PsTimer_t tPackHot, tPackCold, tPackSensor, tPackClear, tPackLost;
    PsTimer_t tDcdcOver, tLipoAssist, tLipoOver, tLowShed, tPathHot, tCalm, tBackoffReset;
    PsTimer_t tDcdcFlt, tLipoFlt, tDcdcOv, tDcdcMissing;
} PsState_t;

void psInit(PsState_t *state);
void psStep(PsState_t *state, const PsInputs_t *in, PsOutputs_t *out);

const char *psBatteryName(PsBattery_t battery);
const char *psPackTempName(PsPackTemp_t packTrip);
const char *psSourceName(PsSource_t source);

#endif /* POWER_SUPERVISOR_H_ */
