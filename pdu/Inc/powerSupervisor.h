/*
 * Keeps the LV system powered without damaging the LiPo. Called every 20 ms by lvMeasure.c, it makes two decisions:
 *   1. Is the LiPo safe to use? If not, turn all loads off and disconnect it
 *   2. Are we using too much power? If so, shed loads one level at a time
 * It only decides, lvMeasure.c and loadChannels.c do the switching. No hardware or RTOS calls in here, so it can be
 * tested on a PC (pdu/Test/powerSupervisorTest.c).
 *
 * The LM74930 power path controllers work without any of this: the higher source feeds the bus and nothing flows back.
 *   DCDC path: on above 9.00 V, off below 8.25 V or above 15.54 V, breaker 79.6 A, retry 10.7 s. DCDC is 13.79 V, 720 W
 *   LiPo path: on above 8.22 V, off below 7.54 V, breaker 70.5 A, retry 10.7 s. LiPo is 3S 22 Ah, 12.6 V when full
 * MCU_BAT_DISC opens the LiPo path but doesn't latch. With a flat LiPo and no DCDC the board loses power, C220 holds
 * the path open for a few seconds, then it boots again, until GLVMS is turned off.
 */
#ifndef POWER_SUPERVISOR_H_
#define POWER_SUPERVISOR_H_

#include <stdint.h>
#include <stdbool.h>

#define PS_STEP_PERIOD_MS               20      // psStep() has to be called this often, the time limits count on it

// Source
#define PS_DCDC_PRESENT_RISE_V          13.0f
#define PS_DCDC_PRESENT_FALL_V          12.5f
#define PS_DCDC_PRESENT_ON_MS           100
#define PS_DCDC_PRESENT_OFF_MS          40
#define PS_SUPPLYING_ON_A               1.0f    // a path carrying more than this is supplying the bus
#define PS_SUPPLYING_OFF_A              0.5f
#define PS_SOURCE_NEAR_BUS_V            1.0f    // an input this close to VBUS can be feeding it (path drop + divider error)
#define PS_SOURCE_MIN_V                 6.0f

// Pack temperature. Check against the pack's datasheet, and keep the ESF in step with these
#define PS_PACK_OVERTEMP_C              60.0f
#define PS_PACK_OVERTEMP_CLEAR_C        55.0f
#define PS_PACK_UNDERTEMP_C             (-20.0f)
#define PS_PACK_UNDERTEMP_CLEAR_C       (-15.0f)
#define PS_PACK_TEMP_TRIP_MS            5000
#define PS_PACK_TEMP_CLEAR_MS           10000
#define PS_PACK_SENSOR_LOST_MS          10000   // optional thermistor lost while tripped: clear the trip
#define PS_PACK_SENSOR_FAULT_MS         1000    // required thermistor missing: trip

// Startup, loads are held off until the battery has been checked
#define PS_STARTUP_SETTLE_MS            200     // readings have to be valid this long first
#define PS_STARTUP_NO_ADC_MS            1500    // no valid readings by then: turn the loads on without a check
#define PS_BATT_BOOT_MIN_V              9.9f    // below this with no DCDC, don't turn anything on

// Battery (3S), only while running on the LiPo. The cutoff voltage in the ESF has to match PS_BATT_CUTOFF_V
#define PS_BATT_LOW_V                   10.2f   // 3.4 V/cell, also sheds a level every PS_BATT_LOW_MS
#define PS_BATT_LOW_MS                  5000
#define PS_BATT_LOW_CLEAR_V             10.6f
#define PS_BATT_LOW_CLEAR_MS            5000
#define PS_BATT_CUTOFF_V                9.6f    // 3.2 V/cell
#define PS_BATT_CUTOFF_MS               2000
#define PS_CUTOFF_LOADS_OFF_MS          300     // loads are off this long before the LiPo path is opened
#define PS_BATT_RECONNECT_V             10.6f   // reconnect after a low voltage cutoff, only with the DCDC up
#define PS_BATT_RECONNECT_MS            10000
#define PS_BUS_ALIVE_MIN_V              9.0f    // bus above this and above the LiPo: another source is holding it up
#define PS_BUS_ALIVE_MS                 1000

// Load shedding, one level each time one of these lasts long enough
#define PS_SHED_MAX_LEVEL               3       // must match LOAD_SHED_MAX_LEVEL in loadChannels.h
#define PS_DCDC_SHED_A                  48.0f
#define PS_DCDC_SHED_MS                 1000
#define PS_LIPO_SHED_A                  60.0f   // breaker is 70.5 A
#define PS_LIPO_SHED_MS                 500
#define PS_LIPO_ASSIST_A                2.0f    // LiPo helping the DCDC: the DCDC can't carry the load alone
#define PS_LIPO_ASSIST_MS               2000
#define PS_PATH_OVERTEMP_C              105.0f  // power path FETs, same as NTC_FET_CRITICAL_C in tempSensor.h
#define PS_PATH_OVERTEMP_MS             5000
#define PS_PATH_OVERTEMP_CLEAR_C        95.0f

// Giving a level back
#define PS_DCDC_RESTORE_A               35.0f
#define PS_LIPO_RESTORE_A               40.0f
#define PS_SHED_RESTORE_MS              10000   // everything fine for this long
#define PS_SHED_RETRIP_MS               30000   // shed again this soon after giving one back: double the wait ...
#define PS_SHED_RESTORE_MAX_MS          160000  // ... up to this
#define PS_SHED_BACKOFF_RESET_MS        60000   // nothing shed and fine for this long: back to PS_SHED_RESTORE_MS

// Faults, only reported. FLT is also low for under/over voltage, so it only counts with the input in range
#define PS_PATH_FLT_MS                  100
#define PS_DCDC_FLT_VALID_MIN_V         9.5f
#define PS_DCDC_FLT_VALID_MAX_V         15.0f
#define PS_LIPO_FLT_VALID_MIN_V         8.6f
#define PS_DCDC_OVERVOLTAGE_V           15.6f
#define PS_DCDC_OVERVOLTAGE_MS          100
#define PS_DCDC_MISSING_MS              3000    // HV on with no DCDC, the slowest good start takes about 1.8 s
#define PS_SOURCE_FAULT_MS              1000    // voltages don't explain where the power comes from

// Values match PDU_Power_Source in the DBC
typedef enum {
    PS_SOURCE_UNKNOWN = 0,
    PS_SOURCE_LIPO_ONLY = 1,
    PS_SOURCE_DCDC = 2,
    PS_SOURCE_DCDC_AND_LIPO = 3,    // DCDC is sagging and the LiPo is helping
} PsSource_t;

// Values match PDU_Battery_State in the DBC
typedef enum {
    PS_BATT_STARTUP = 0,            // loads held off until the battery has been checked
    PS_BATT_OK = 1,
    PS_BATT_LOW = 2,
    PS_BATT_CUTOFF_PENDING = 3,     // loads off, LiPo path about to be opened
    PS_BATT_DISCONNECTED = 4,       // LiPo path open for low voltage
    PS_BATT_TEMP_DISCONNECTED = 5,  // LiPo path open for pack temperature
} PsBattery_t;

// Values match PDU_Pack_Temp_Trip in the DBC and the data of the PDU_Pack_Temp_Critical DTC
typedef enum {
    PS_PACK_TEMP_OK = 0,
    PS_PACK_TEMP_HOT = 1,
    PS_PACK_TEMP_COLD = 2,
    PS_PACK_TEMP_NO_SENSOR = 3,     // the thermistor is required and gives no reading
} PsPackTemp_t;

// What happened during a step (bitmask), for DTCs and logging
#define PS_EVENT_BATTERY_LOW            (1UL << 0)
#define PS_EVENT_CUTOFF_LOW_BATTERY     (1UL << 1)
#define PS_EVENT_CUTOFF_PACK_TEMP       (1UL << 2)  // the reason is in packTrip
#define PS_EVENT_LIPO_RECONNECTED       (1UL << 3)
#define PS_EVENT_SHED_CHANGED           (1UL << 4)
#define PS_EVENT_DCDC_PATH_FAULT        (1UL << 5)
#define PS_EVENT_LIPO_PATH_FAULT        (1UL << 6)
#define PS_EVENT_DCDC_OVERVOLTAGE       (1UL << 7)
#define PS_EVENT_DCDC_MISSING           (1UL << 8)
#define PS_EVENT_STARTUP_UNCHECKED      (1UL << 9)  // loads turned on without a battery check
#define PS_EVENT_DCDC_PRESENT           (1UL << 10)
#define PS_EVENT_DCDC_LOST              (1UL << 11)
#define PS_EVENT_STARTUP_DONE           (1UL << 12)
#define PS_EVENT_DISCONNECT_FAILED      (1UL << 13) // LiPo path commanded open but still delivering, loads now off
#define PS_EVENT_SOURCE_FAULT           (1UL << 14) // voltages don't explain where the power comes from

typedef struct {
    uint32_t nowMs;
    bool valid;                 // false = readings can't be used, hold every decision
    float vBus;                 // filtered volts
    float vDcdc;
    float vLipo;
    float iDcdc;                // filtered amps
    float iLipo;
    bool dcdcFlt;               // DCDC_FLT_N is low
    bool lipoFlt;               // LIPO_FLT_N is low
    bool hvOn;                  // HV_Power_State from the BMU
    bool packTempValid;
    float packTempC;
    bool packSensorRequired;    // a missing pack thermistor is a reason to disconnect the pack
    bool pathTempValid;
    float pathTempC;            // hottest of the power path FET thermistors
} PsInputs_t;

typedef struct {
    PsBattery_t battery;
    PsSource_t source;
    uint8_t shedLevel;          // 0 to PS_SHED_MAX_LEVEL
    bool cutoffLoads;           // turn every load off
    bool openLipoPath;          // drive MCU_BAT_DISC high
    bool dcdcPresent;
    bool dcdcSupplying;
    bool lipoSupplying;
    bool dcdcPathFault;
    bool lipoPathFault;
    bool dcdcOvervoltage;
    bool dcdcMissing;
    PsPackTemp_t packTrip;
    bool pathOvertemp;
    uint32_t events;            // PS_EVENT_*
} PsOutputs_t;

// How long each condition has been true for, in ms
typedef struct {
    uint32_t dcdcOn;            // DCDC looks healthy
    uint32_t dcdcOff;           // DCDC doesn't look healthy
    uint32_t packHot;
    uint32_t packCold;
    uint32_t packNoSensor;      // required thermistor missing
    uint32_t packRecovered;     // back inside the limits after a trip
    uint32_t packSensorLost;    // optional thermistor missing after a trip
    uint32_t batteryLow;        // under PS_BATT_LOW_V
    uint32_t batteryRecovered;  // back over PS_BATT_LOW_CLEAR_V
    uint32_t cutoff;            // under PS_BATT_CUTOFF_V
    uint32_t reconnect;         // LiPo good enough to connect again
    uint32_t busAlive;          // another source holding the bus up, or no longer doing so
    uint32_t dcdcOver;          // shedding: DCDC over PS_DCDC_SHED_A
    uint32_t lipoOver;          // shedding: LiPo over PS_LIPO_SHED_A
    uint32_t lipoAssist;        // shedding: LiPo helping the DCDC
    uint32_t lowShed;           // shedding: battery low, starts over for every level
    uint32_t pathHot;           // shedding: power path FETs too hot
    uint32_t calm;              // room to give a level back
    uint32_t backoffReset;      // nothing shed and still calm
    uint32_t dcdcFlt;
    uint32_t lipoFlt;
    uint32_t dcdcOvervoltage;
    uint32_t dcdcMissing;
    uint32_t sourceFault;
} PsCounters_t;

// Only used by powerSupervisor.c, set up with psInit()
typedef struct {
    bool started;
    uint32_t startMs;           // first step
    bool wasValid;              // readings were valid in the last step
    uint32_t firstValidMs;      // when they became valid

    PsSource_t source;
    bool lipoFeeding;           // LiPo voltage is at the bus voltage
    bool onLipo;                // running on the LiPo, no healthy DCDC
    bool dcdcPresent;
    bool dcdcSupplying;
    bool lipoSupplying;
    PsPackTemp_t packTrip;

    PsBattery_t battery;
    bool packTempCutoff;        // disconnecting for pack temperature, not low voltage
    uint32_t pendingSinceMs;    // when the loads were turned off for a cutoff
    bool busAlive;              // LiPo disconnected, but another source is holding the bus up

    uint8_t shedLevel;
    bool pathOvertemp;
    uint32_t restoreMs;         // how long it has to be calm before a level is given back
    bool haveRestored;
    uint32_t lastRestoreMs;

    bool dcdcPathFault;
    bool lipoPathFault;
    bool dcdcOvervoltage;
    bool dcdcMissing;
    bool sourceFault;

    uint32_t events;
    PsCounters_t count;
} PsState_t;

void psInit(PsState_t *state);
void psStep(PsState_t *state, const PsInputs_t *in, PsOutputs_t *out);

const char *psBatteryName(PsBattery_t battery);
const char *psPackTempName(PsPackTemp_t packTrip);
const char *psSourceName(PsSource_t source);

#endif /* POWER_SUPERVISOR_H_ */
