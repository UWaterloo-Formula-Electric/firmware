/**
  *****************************************************************************
  * @file    batteries.c
  * @author  Richard Matthews
  * @brief   Battery Monitoring, Charging, HV Bus Sense, IMD monitor
  * @details This file contains a number of tasks and related functions:
  *          - Battery Monitoring and Charging (batteryTask): Monitors the
  *          voltage and temperature of all cells by communicating with the AMS
  *          boards, performs balance charging and communicates with the
  *          charger over CAN
  *          - HV Bus Sense (HVMeasureTask): Measures the voltage and current
  *          on the HV Bus as well as the HV battery pack voltage
  *          - IMD Monitoring (imdTask): Measures the signals from the
  *          insulation monitoring device (IMD) to check for insulation faults
  *          - canSendCellTask: Sends the cell voltage and temperatures over
  *          CAN using the multiplexed CAN messages
  *
  *****************************************************************************
  */
#include "batteries.h"

#include "FreeRTOS.h"
#include "cmsis_os.h"
#include "task.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "math.h"
#include <stdlib.h>
#include "bmu_can.h"
#include "bmu_dtc.h"
#include "boardTypes.h"
#include "watchdog.h"
#include "canReceive.h"
#include "chargerControl.h"
#include "contactorControl.h"
#include "faultMonitor.h"
#include "state_of_charge.h"
#include "sense.h"
#include "bsp.h"
#include "mathUtils.h"
#include "tssi.h"

/*
 *
 * Platform specific includes
 *
 */
#if IS_BOARD_F7
#include "ltc_chip.h"
#include "ltc_chip_interface.h"
#include "imdDriver.h"
#endif


/*
 * Defines to enable/disable different functionality for testing purposes
 */

#define ENABLE_IMD
#define ENABLE_HV_MEASURE
#define ENABLE_AMS
#define ENABLE_CHARGER
#define ENABLE_BALANCE


extern osThreadId BatteryTaskHandle;

/// Charging current limit
float maxChargeCurrent = CHARGE_DEFAULT_MAX_CURRENT;

float adjustedCellIR = ADJUSTED_CELL_IR_DEFAULT;

/**
 * Charging voltage limit to be sent to charger. Charging is actually stopped based on cell SoC as specified by
 * @ref CHARGE_STOP_SOC, or when any cell reaches @ref CHARGE_MAX_CELL_VOLTAGE
 */
float maxChargeVoltage = CHARGE_MAX_CELL_VOLTAGE * NUM_VOLTAGE_CELLS;

// Limits for Under/Over Voltage - Can be overwritten from the CLI
volatile float limit_overvoltage = DEFAULT_LIMIT_OVERVOLTAGE;
volatile float limit_undervoltage = DEFAULT_LIMIT_UNDERVOLTAGE;


/**
 * Set to true if we've already sent a high temperature warning for this cell to
 * stop repeated warnings being sent. Reset to false on init or when cell
 * voltage increases above high temperature warning limit
 */
bool warningSentForChannelTemp[NUM_TEMP_CELLS];

/// Set once every thermistor channel has been measured at least once
static volatile bool thermistorSweepComplete = false;

bool isThermistorSweepComplete(void)
{
    return thermistorSweepComplete;
}

#define NUM_SOC_LOOKUP_VALS 101

/**
 * Lookup table to convert cell voltage to cell state of charge.
 * Values between points are linearly interpolated.
 *
 * Currently just a linear mapping. Substitute for a suitable non-linear
 * relationship when it has been developed.
 */
float voltageToSOCLookup[NUM_SOC_LOOKUP_VALS] = {
   0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20,
   21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
   41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60,
   61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80,
   81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 100
};

/*
 * HV Measure task Defines and Variables
 */
#define HV_MEASURE_TASK_PERIOD_MS 1
/// CAN send waits up to 10 ms when queue is full
#define HV_MEASURE_TASK_WATCHDOG_MS 50
#define STATE_BUS_HV_CAN_SEND_PERIOD_MS 100
static uint32_t StateBusHVSendPeriod = STATE_BUS_HV_CAN_SEND_PERIOD_MS;

/// Queue holding most recent bus current measurement
QueueHandle_t IBusQueue;
/// Queue holding most recent bus volage measurement
QueueHandle_t VBusQueue;
/// Queue holding most recent battery voltage measurement
QueueHandle_t VBattQueue;
/// Queue holding most recent battery  voltage (calculated from sum of cell voltages) measurement
QueueHandle_t PackVoltageQueue;
/// Queue holding most recent adjusted pack voltage (calculated from sum of filtered and adjusted cell voltages) measurement
QueueHandle_t AdjustedPackVoltageQueue;


/*
 * IMD Task defines and variables
 */
#define IMD_TASK_PERIOD_MS 100
/// Give the IMD this long to start before the system counts as up
#define IMD_START_DELAY_MS 3000
/// After power up, IMD keeps OK output low until first measurement (for up to 5s)
/// If still low, fault
#define IMD_OK_TIMEOUT_MS 10000
/// Sends IMD_Info_General every 100ms
#define IMD_DATA_MAX_AGE_MS 1000
/// How long a fault has to last before being reported here
/// IMD latch relay is separate from this. It will open as soon as the OK output is low
#define IMD_NOT_OK_FAULT_MS 200
#define IMD_CAN_FAULT_MS 500

/// Array is used to store the filtered voltages
float cellVoltagesFiltered[NUM_VOLTAGE_CELLS];

extern osThreadId stateOfChargeHandle;

/*
 * HV Measure
 */


// Filter constant for Filtered Cell Voltages
// Designed for 75 ms sample period and 1 Hz cutoff
#define CELL_FILTER_ALPHA 0.05 

/**
 * @brief Low pass filters the HV Bus current measurement
 * @param[in] IBus the measured HV Bus current
 * @return The filtered HV Bus current
 */

#define IBUS_HISTORY_SIZE 100
static float IBusHistory[IBUS_HISTORY_SIZE];

float filterIBus(float IBus)
{
    static uint8_t filterIndex = 0U;
    static float runningIBusHistorySum = 0.0f;

    runningIBusHistorySum -= IBusHistory[filterIndex];
    IBusHistory[filterIndex] = IBus;
    runningIBusHistorySum += IBus;
    filterIndex = (filterIndex + 1) % IBUS_HISTORY_SIZE;

    return runningIBusHistorySum / IBUS_HISTORY_SIZE;
}

/**
 * @brief Creates queues for HV Bus measurements
 * Queue overwrite, Queue peek, and queue size of 1 is used to ensure only the most recent
 * data is in the queue and read from the queue. Queues use Amps and Volts for
 * units
 */
HAL_StatusTypeDef initBusVoltagesAndCurrentQueues()
{
   IBusQueue = xQueueCreate(1, sizeof(float));
   VBusQueue = xQueueCreate(1, sizeof(float));
   VBattQueue = xQueueCreate(1, sizeof(float));

   if (IBusQueue == NULL || VBusQueue == NULL || VBattQueue == NULL) {
      ERROR_PRINT("Failed to create bus voltages and current queues!\n");
      return HAL_ERROR;
   }

   return HAL_OK;
}

/**
 * @brief Publishes the most recent HV Bus measurements to queues for other
 * tasks to read from Queue overwrite, Queue peek, and queue size of 1 is used
 * to ensure only the most recent data is in the queue and read from the queue
 *
 * @param[in] pIBus pointer to the HV bus current measurement (in Amps)
 * @param[in] pVBus pointer to the HV bus voltage measurement (in Volts)
 * @param[in] pVBatt pointer to the HV battery voltage measurement (in Volts)
 *
 * @return HAL_StatusTypeDef
 */
BaseType_t *higherPriorityTaskAwoken;

HAL_StatusTypeDef publishBusVoltage(float *pVBus)
{
    xQueueOverwriteFromISR(VBusQueue, pVBus, higherPriorityTaskAwoken);
    return HAL_OK;
}

HAL_StatusTypeDef publishBattVoltage(float *pVBatt)
{
    xQueueOverwriteFromISR(VBattQueue, pVBatt, higherPriorityTaskAwoken);
    return HAL_OK;
}

HAL_StatusTypeDef publishBusCurrent(float *pIBus)
{
    xQueueOverwriteFromISR(IBusQueue, pIBus, higherPriorityTaskAwoken);
    return HAL_OK;
}

/**
 * @brief Get the most recent bus current reading
 *
 * @param[out] IBus pointer to a float to store the IBus reading, in amps
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef getIBus(float *IBus)
{
    if (xQueuePeek(IBusQueue, IBus, 0) != pdTRUE) {
        ERROR_PRINT("Failed to receive IBus current from queue\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

/**
 * @brief Get the most recent battery voltage reading (from the HV ADC). Note:
 * this is only equal to the battery voltage when both contactors are closed.
 * to get the battery voltage in all times, use @ref getPackVoltage
 *
 * @param[out] VBatt pointer to a float to store the VBatt reading, in volts
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef getVBatt(float *VBatt)
{
    if (xQueuePeek(VBattQueue, VBatt, 0) != pdTRUE) {
        ERROR_PRINT("Failed to receive VBatt voltage from queue\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

/**
 * @brief Get the most recent HV Bus voltage reading (from the HV ADC)
 *
 * @param[out] VBus: pointer to a float to store the VBus reading, in volts
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef getVBus(float * VBus)
{
    if (xQueuePeek(VBusQueue, VBus, 0) != pdTRUE) {
        ERROR_PRINT("Failed to receive VBus voltage from queue\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

/**
 * @brief For nucleo testing, allows setting a dummy value for the VBatt
 * reading
 *
 * @param VBatt The value to set for VBatt, in volts
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef cliSetVBatt(float VBatt)
{
   xQueueOverwrite(VBattQueue, &VBatt);

   return HAL_OK;
}

/**
 * @brief For nucleo testing, allows setting a dummy value for the VBus
 * reading
 *
 * @param VBus The value to set for VBus, in volts
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef cliSetVBus(float VBus)
{
   xQueueOverwrite(VBusQueue, &VBus);

   return HAL_OK;
}

/**
 * @brief For nucleo testing, allows setting a dummy value for the IBus
 * reading
 *
 * @param IBus The value to set for IBus, in volts
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef cliSetIBus(float IBus)
{
   xQueueOverwrite(IBusQueue, &IBus);

   return HAL_OK;
}

/**
 * @brief Allows setting of the interval for sending state bus HV CAN messages
 *
 * @param period The period of time, in milliseconds
 */
void cliSetStateBusHVSendPeriod(uint32_t period)
{
    StateBusHVSendPeriod = period;
}

/**
 * @brief Allows getting of the interval for sending state bus HV CAN messages
 */
uint32_t cliGetStateBusHVSendPeriod() 
{
    return StateBusHVSendPeriod;
}


/**
 * Measures the voltage and current on the HV Bus as well as the HV battery
 * pack voltage.
 *
 * Note that the HV battery pack voltage (VBatt) is only equal to the actual
 * pack voltage in certain contactor states. See documentation on Precharge
 * / Discharge for more information. Instead, use @ref getPackVoltage which
 * bases it measurement on the sum of cell voltages
 */
void HVMeasureTask(void *pvParamaters)
{

    if (registerTaskToWatch(HV_MEASURE_TASK_ID, pdMS_TO_TICKS(HV_MEASURE_TASK_WATCHDOG_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register hv measure task with watchdog!\n");
        Error_Handler();
    }

    uint32_t lastStateBusHVSend = 0;

    float VBus;
    float VBatt;
    float IBus;
    TickType_t xLastWakeTime = xTaskGetTickCount();
    while (1) {
        carCanDropStuckFrames();

        getIBus(&IBus);
        getVBus(&VBus);
        getVBatt(&VBatt);

        if (xTaskGetTickCount() - lastStateBusHVSend
            > pdMS_TO_TICKS(StateBusHVSendPeriod))
        {
            CurrentBusHV = IBus;
            VoltageBusHV = VBus;
            sendCAN_BMU_stateBusHV();
            vTaskDelay(2); // Added to prevent CAN mailbox full
            getAdjustedPackVoltage((float*)&AMS_PackVoltage);
            sendCAN_BMU_AmsVBatt();
            lastStateBusHVSend = xTaskGetTickCount();
        }
        integrate_bus_current(IBus, (float)HV_MEASURE_TASK_PERIOD_MS);
    
        watchdogTaskCheckIn(HV_MEASURE_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, HV_MEASURE_TASK_PERIOD_MS);
    }
}

/*
 * IMD
 */

/**
 * @brief Monitors the Insulation Monitoring Device (IMD). Raises error if IMD
 * reports fault
 */
void imdTask(void *pvParamaters)
{
#if IS_BOARD_F7 && defined(ENABLE_IMD)
    vTaskDelay(pdMS_TO_TICKS(IMD_START_DELAY_MS));

    // Notify control fsm that IMD is ready
    fsmSendEvent(&fsmHandle, EV_IMD_Ready, portMAX_DELAY);

    if (registerTaskToWatch(IMD_TASK_ID, 5*pdMS_TO_TICKS(IMD_TASK_PERIOD_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register imd task with watchdog!\n");
        Error_Handler();
    }

    bool isStarted = false;
    bool isReported = false;
    bool warnedNoData = false;
    uint32_t notOkMs = 0;
    uint32_t canFaultMs = 0;
    TickType_t xLastWakeTime = xTaskGetTickCount();
    while (1) {
        const bool isOk = getIMD_Status(); // IMD OK output
        if (isOk || xTaskGetTickCount() >= pdMS_TO_TICKS(IMD_OK_TIMEOUT_MS)) {
            isStarted = true;
        }

        ImdData_s imdData;
        uint32_t dataAgeMs;
        const bool hasData = getImdData(&imdData, &dataAgeMs) && dataAgeMs <= IMD_DATA_MAX_AGE_MS;
        const bool hasCanFault = hasData && imdData.deviceStatus != IMD_INITIALIZATION && imdData.faults != 0;

        notOkMs = isOk ? 0 : notOkMs + IMD_TASK_PERIOD_MS;
        canFaultMs = hasCanFault ? canFaultMs + IMD_TASK_PERIOD_MS : 0;
        if (isStarted && !isReported && (notOkMs >= IMD_NOT_OK_FAULT_MS || canFaultMs >= IMD_CAN_FAULT_MS)) {
            isReported = true;
            const uint16_t faults = hasData ? imdData.faults : IMD_FAULTS_UNKNOWN;
            imdReportFault(faults);
            ERROR_PRINT("IMD faulted! OK output %s, fault bits 0x%X (0 if not known)\n", isOk ? "high" : "low", faults);
        }

        if (isStarted && !hasData && !warnedNoData) {
            ERROR_PRINT("WARN: no CAN messages from the IMD\n");
        }
        warnedNoData = isStarted && !hasData;

        watchdogTaskCheckIn(IMD_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(IMD_TASK_PERIOD_MS));
    }
#else
   // Notify control fsm that IMD is ready
   fsmSendEvent(&fsmHandle, EV_IMD_Ready, portMAX_DELAY);
   while (1) {
      vTaskDelay(IMD_TASK_PERIOD_MS);
   }
#endif
}


/*
 * Battery cell Monitoring and Charging
 */

/**
 * @brief Reads the cell voltages and temperatures from the AMS boards. The
 * battery temperature and cell voltages are stored in the global arrays which
 * are also used for sending them over CAN.
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef readCellVoltagesAndTemps()
{
#if IS_BOARD_F7 && defined(ENABLE_AMS)
   HAL_StatusTypeDef rc = batt_read_cell_voltages_and_temps((float *)VoltageCell, (float *)TempChannel);
   return rc;
#elif IS_BOARD_NUCLEO_F7 || !defined(ENABLE_AMS)
   // For nucleo, cell voltages and temps can be manually changed via CLI for
   // testing, so we don't do anything here
   return HAL_OK;
#else
#error Unsupported board type
#endif
}

/*
 * Adjusts cell voltages based on cell internal resistance and current
 * */
void enterAdjustedCellVoltages(void)
{
    static bool filter = false;
    float bus_current_A;
    if (getIBus(&bus_current_A) != HAL_OK || ivtResultIsStale(IVT_RESULT_I))
    {
        bus_current_A = 0.0f;
    }
    for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++)
    {
        float adjusted_cell_v = VoltageCell[cell] + (bus_current_A * adjustedCellIR);
        if(filter)
        {
            AdjustedVoltageCell[cell] = CELL_FILTER_ALPHA*adjusted_cell_v + (1-CELL_FILTER_ALPHA)*AdjustedVoltageCell[cell];
        }
        else
        {
            AdjustedVoltageCell[cell] = adjusted_cell_v;
        }
    }
    filter = true;
}
/**
 * @brief This functions sets all cell voltages and temps to known values.
 * This is necessary for testing on Nucleo so it doesn't immediately error
 * before the user can manually set the Voltages and Temperatures
 */
HAL_StatusTypeDef initVoltageAndTempArrays()
{
#if IS_BOARD_F7 && defined(ENABLE_AMS)
   // For F7 just zero out the array
   float initVoltage = 3.5;
   float initTemp = 0;
#elif IS_BOARD_NUCLEO_F7 || !defined(ENABLE_AMS)
   float initVoltage = limit_overvoltage - 0.1;
   float initTemp = CELL_OVERTEMP - 20;
#else
#error Unsupported board type
#endif

   for (int i=0; i < NUM_VOLTAGE_CELLS; i++)
   {
      VoltageCell[i] = initVoltage;
   }
   for (int i=0; i < NUM_TEMP_CELLS; i++)
   {
      TempChannel[i] = initTemp;
      warningSentForChannelTemp[i] = false;
   }
   for (int i=0; i < IBUS_HISTORY_SIZE; ++i)
   {
        IBusHistory[i] = 0.0f;
   }

   return HAL_OK;
}

HAL_StatusTypeDef stopBalance();

/**
 * @brief Called if an error with batteries is detected. Raises error and stops
 * battery task execution (without tripping watchdog)
 */
void BatteryTaskError()
{
    // Open the shutdown loop first, print and DTC can wait
    amsRelayLatchOpen();
    tssiSetFault();
    reportHvFault();
    ERROR_PRINT("Battery Error occured!\n");
    sendDTC_FATAL_AMS_Failure();

#if IS_BOARD_F7 && defined(ENABLE_AMS)
    // rules don't allow balancing with shutdown loop open (EV.8.3.3)
    batt_ams_claim();
    stopBalance();
    batt_ams_unlock(); // CLI commands can have the AMS from here on
#endif

    TickType_t xLastWakeTime = xTaskGetTickCount();
    while (1) {
        // Suspend this task while still updating watchdog
        watchdogTaskCheckIn(BATTERY_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(BATTERY_TASK_PERIOD_MS));
    }
}


/// Battery task watchdog outside of charging. A pass takes about 200 ms, or 300 ms with the AMS chain read from both ends
#define BATTERY_TASK_WATCHDOG_MS 500

/// Maximum number of errors battery task can encounter before reporting error
#define MAX_ERROR_COUNT 5

static uint32_t errorCounter = 0;

/**
 * @brief This is NOT for a red car state and can be used for places we should go hv down. Called by battery task in an error is encountered that is not
 * immediately fatal. This causes the task to retry its readings/whatever else
 * failed MAX_ERROR_COUNT times, then fail and send error event.
 *
 * @return true if errorCounter is below or equal to max error count, false otherwise
 */
bool boundedContinue()
{
    static bool isReported = false;
    if ((++errorCounter) > MAX_ERROR_COUNT) {
        if (!isReported) {
            isReported = true;
            reportHvFault();
            ERROR_PRINT("Battery Error occured!\n");
            sendDTC_FATAL_BMU_ERROR();
        }
        return false;
    } else {
        DEBUG_PRINT("Error counter %d\n", (int)errorCounter);
        watchdogTaskCheckIn(BATTERY_TASK_ID);
        vTaskDelay(pdMS_TO_TICKS(BATTERY_TASK_PERIOD_MS));
        return true;
    }
}


/**
 * @brief Call on a succesful run through main loop.
 * Decrements error counter on succesful run through main loop
 */
void ERROR_COUNTER_SUCCESS()
{
  if (errorCounter > 0)
  {
    errorCounter--;
  }
}


static uint32_t errorCounterRed = 0;

/**
 * @brief This is for RED CAR ONLY. Called by battery task if an error is encountered that is not
 * immediately fatal. This causes the task to retry its readings/whatever else
 * failed MAX_ERROR_COUNT times, then fail and send error event.
 * TODO: ensure this is max 500 ms to meet rules for cell reading times
 *
 * @return true if errorCounterRed is below or equal to max error count, false otherwise
 */
bool boundedContinueRedCar()
{
    if ((++errorCounterRed) > MAX_ERROR_COUNT) {
        BatteryTaskError();
        return false;
    } else {
        DEBUG_PRINT("Error counter %d\n", (int)errorCounterRed);
        watchdogTaskCheckIn(BATTERY_TASK_ID);
        vTaskDelay(pdMS_TO_TICKS(BATTERY_TASK_PERIOD_MS));
        return true;
    }
}

#if IS_BOARD_F7 && defined(ENABLE_AMS) && LTC_CHIP == ADBMS_CHIP_6830B
/**
 * @brief Restores any AMS chip that reset, and reports each reset over CAN without faulting: a warning DTC naming the
 * chip, and the count since boot in BMU_BatteryChecks. A failed read here shows up in the reads that follow
 */
static void recoverResetAmsChips(void)
{
    static uint32_t totalResets = 0;
    chip_reset_t resets[NUM_DEVICES];
    (void)batt_recover_reset_chips(resets);

    bool anyReset = false;
    for (int dev = 0; dev < NUM_DEVICES; dev++) {
        if (resets[dev] == CHIP_THERMAL_SHUTDOWN) {
            sendDTC_WARNING_AMS_Chip_Thermal_Shutdown(dev);
        } else if (resets[dev] == CHIP_RESET) {
            sendDTC_WARNING_AMS_Chip_Reset(dev);
        } else {
            continue;
        }
        totalResets++;
        anyReset = true;
    }
    if (anyReset) {
        AmsChipResetCount = (totalResets > UINT8_MAX) ? UINT8_MAX : totalResets;
        sendCAN_BMU_BatteryChecks();
    }
}

/// How often to repeat the broken link warning, so it isn't missed if it broke before the other boards were up
#define AMS_CHAIN_BREAK_DTC_PERIOD_MS 10000

/**
 * @brief Picks the end(s) of the AMS isoSPI ring to use for this pass, and warns over CAN while a link is broken. Not a
 * fault: every cell is still read, from the other end of the ring. A break that leaves a chip unreachable fails the
 * reads that follow instead, and faults the AMS
 */
static void rollCallAmsChips(void)
{
    batt_roll_call();

    static int lastBreak = CHAIN_NOT_BROKEN;
    static TickType_t lastSendTick = 0;
    const int chainBreak = chain_get_break();
    const TickType_t now = xTaskGetTickCount();

    if (chainBreak != CHAIN_NOT_BROKEN
        && (chainBreak != lastBreak || now - lastSendTick >= pdMS_TO_TICKS(AMS_CHAIN_BREAK_DTC_PERIOD_MS))) {
        sendDTC_WARNING_AMS_Link_Broken(chainBreak);
        lastSendTick = now;
    }
    lastBreak = chainBreak;
}
#endif

/**
 * @brief Called when the AMS boards couldn't be read. Faults the AMS like @ref boundedContinueRedCar, or only takes HV
 * down like @ref boundedContinue when AMS_READ_FAIL_HV_DOWN_ONLY_ENABLED is 1
 *
 * @return true if the battery task should retry, false otherwise
 */
static bool boundedContinueAmsReadFail()
{
    return AMS_READ_FAIL_HV_DOWN_ONLY_ENABLED ? boundedContinue() : boundedContinueRedCar();
}

/**
 * @brief Call on a succesful run through main loop.
 * Decrements error counter on succesful run through main loop
 */
void ERROR_COUNTER_RED_SUCCESS()
{
  if (errorCounterRed > 0)
  {
    errorCounterRed--;
  }
}

/**
 * @brief Current battery task error counters, for the status CLI command
 */
void getBatteryErrorCounts(uint32_t *errors, uint32_t *redErrors)
{
  *errors = errorCounter;
  *redErrors = errorCounterRed;
}


/**
 * Alpha value for cell voltage filter
 * For a 10-90 rise time of 1 sec, set the bandwidth to 0.35 Hz
 * See: https://www.edn.com/electronics-blogs/bogatin-s-rules-of-thumb/4424573/Rule-of-Thumb--1--The-bandwidth-of-a-signal-from-its-rise-time
 * This cuttoff, with a sampling frequency of 100 ms gives an alpha of 0.18
 * See the wikipedia page for the alpha calculation: https://en.wikipedia.org/wiki/Low-pass_filter#Simple_infinite_impulse_response_filter
 */
#define CELL_VOLTAGE_FILTER_ALPHA 0.18



/**
 * @brief This takes an array of the instantaneous cell volages, and filters
 * them on an ongoing basis using the cellVoltagesFiltered array.
 *
 * For check cell voltages, a filtered version of cell voltages is needed to
 * eliminate noise due to bad contact with AMS boards. The hypothesis is that
 * the pogo pins make bad contact with the AMS boards when the motors spin,
 * thus the need for filtering. This hasn't been proven however, but the
 * filtering fixed the errors we saw before (info up to date as of May 2020)
 * NB: Filter voltages shouldn't be sent over CAN, only used with error
 * checking
 *
 * @param[in] cellVoltages Unfiltered cell voltage readings
 * @param[out] cellVoltages Filtered filtered cell voltage readings
 */
void filterCellVoltages(float *cellVoltages, float *cellVoltagesFiltered)
{
    static bool first_run = true;
    if(first_run)
    {
        for(int i = 0; i < NUM_VOLTAGE_CELLS; i++)
        {
            cellVoltagesFiltered[i] = cellVoltages[i];
        }
        first_run = false;
    }
    for (int i = 0; i < NUM_VOLTAGE_CELLS; i++) {
        cellVoltagesFiltered[i] = CELL_VOLTAGE_FILTER_ALPHA*cellVoltages[i]
                                + (1-CELL_VOLTAGE_FILTER_ALPHA)*cellVoltagesFiltered[i];
    }
}

// Dead thermistors that report fake temps (about 88 C or -17 C), ignored when DEAD_THERMISTOR_SKIP_ENABLED is 1.
// 0-based channel numbers, so battInfo's temp index minus 1
static const uint16_t DEAD_THERMISTOR_CHANNELS[] = {2, 3, 15, 17, 20, 23, 24, 28, 29, 49, 51, 59, 90, 92, 93, 112, 116, 124};

// The voltage to temp conversion bottoms out at -17 C when the thermistor input is at 0 V (thermistor open or
// shorted to ground), so a reading this low is never a real temperature. It's a missing measurement, which has to fault
// the AMS (EV.8.3.4). With THERMISTOR_AT_0V_SKIP_ENABLED set to 1 those channels are skipped like dead ones instead
#define THERMISTOR_INPUT_AT_0V_TEMP_C (-16.0F)

/// Set once a warning was printed for a channel at 0 V that isn't in DEAD_THERMISTOR_CHANNELS
static bool warnedThermistorAt0V[NUM_TEMP_CELLS];

static bool isThermistorAt0V(int channel) {
   return THERMISTOR_AT_0V_SKIP_ENABLED && TempChannel[channel] <= THERMISTOR_INPUT_AT_0V_TEMP_C;
}

static bool isDeadThermistorChannel(int channel) {
   if (!DEAD_THERMISTOR_SKIP_ENABLED) {
      return false;
   }
   for (size_t i = 0; i < sizeof(DEAD_THERMISTOR_CHANNELS) / sizeof(DEAD_THERMISTOR_CHANNELS[0]); i++) {
      if (DEAD_THERMISTOR_CHANNELS[i] == channel) {
         return true;
      }
   }
   return false;
}

/**
 * @brief Average temp over all thermistor channels, excluding dead ones and ones at 0 V
 *
 * @return Average temp in deg C, or 0 if every channel is dead
 */
float getAvgValidTemp(void)
{
   float sum = 0.0f;
   int count = 0;
   for (int i = 0; i < NUM_TEMP_CELLS; i++) {
      if (isDeadThermistorChannel(i) || isThermistorAt0V(i)) {
         continue;
      }
      sum += TempChannel[i];
      count++;
   }
   return (count > 0) ? (sum / count) : 0.0f;
}

#if IS_BOARD_F7 && LTC_CHIP == ADBMS_CHIP_6830B
/*
 * Each chip picks its thermistor with a MUX on GPIO1-4 (batt_set_temp_config). A stuck or bridged select line makes
 * the channels whose addresses differ only in that line read the same thermistor, so their raw ADC codes come out
 * identical. Different thermistors at the same temperature match now and then, so a line is only suspect when
 * THERMISTOR_MUX_MIN_MATCHING_PAIRS or more of its channel pairs match in one sweep, and only reported once that held
 * for THERMISTOR_MUX_SUSPECT_SWEEPS sweeps in a row. A warning only, never a fault
 */
#define THERMISTORS_PER_CHIP SEGMENT_THERMISTORS_AMS1
#define THERMISTOR_MUX_SELECT_LINES 4
/// Raw codes (150 uV each, about 0.005 C) that count as the same reading. A bridged S0/S1 gave identical codes
#define THERMISTOR_MUX_MATCH_TOLERANCE_CODES 1
#define THERMISTOR_MUX_MIN_MATCHING_PAIRS 3
#define THERMISTOR_MUX_SUSPECT_SWEEPS 10
/// An open thermistor input sits at the pull-up and converts to about 89 C. Like inputs at 0 V, those all read alike
#define THERMISTOR_INPUT_AT_PULLUP_TEMP_C (85.0F)

/// Sweeps in a row each chip's select line has looked stuck or bridged, up to THERMISTOR_MUX_SUSPECT_SWEEPS
static uint8_t thermistorMuxSuspectSweeps[NUM_DEVICES][THERMISTOR_MUX_SELECT_LINES];

static bool isThermistorUsableForMuxCheck(int channel) {
   const float temp = TempChannel[channel];
   return !isDeadThermistorChannel(channel) && temp > THERMISTOR_INPUT_AT_0V_TEMP_C
          && temp < THERMISTOR_INPUT_AT_PULLUP_TEMP_C;
}

static void checkThermistorMuxSelectLines(void)
{
   for (int dev = 0; dev < NUM_DEVICES; dev++) {
      const int firstChannel = dev * THERMISTORS_PER_CHIP;
      for (int line = 0; line < THERMISTOR_MUX_SELECT_LINES; line++) {
         const int lineBit = 1 << line;
         int matchingPairs = 0;
         for (int ch = 0; ch < THERMISTORS_PER_CHIP; ch++) {
            const int partner = ch | lineBit;
            if ((ch & lineBit) || partner >= THERMISTORS_PER_CHIP) {
               continue;
            }
            const int a = firstChannel + ch;
            const int b = firstChannel + partner;
            if (isThermistorUsableForMuxCheck(a) && isThermistorUsableForMuxCheck(b)
                && abs(batt_get_thermistor_code(a) - batt_get_thermistor_code(b))
                   <= THERMISTOR_MUX_MATCH_TOLERANCE_CODES) {
               matchingPairs++;
            }
         }

         uint8_t *suspectSweeps = &thermistorMuxSuspectSweeps[dev][line];
         if (matchingPairs >= THERMISTOR_MUX_MIN_MATCHING_PAIRS) {
            if (*suspectSweeps < THERMISTOR_MUX_SUSPECT_SWEEPS) {
               (*suspectSweeps)++;
               if (*suspectSweeps == THERMISTOR_MUX_SUSPECT_SWEEPS) {
                  ERROR_PRINT("WARN: AMS board %d chip %d: temp MUX line GPIO%d stuck/bridged? %d pairs match\n",
                              dev / NUM_LTC_CHIPS_PER_BOARD, dev % NUM_LTC_CHIPS_PER_BOARD, line + 1,
                              matchingPairs);
               }
            }
         } else {
            if (*suspectSweeps >= THERMISTOR_MUX_SUSPECT_SWEEPS) {
               ERROR_PRINT("AMS board %d chip %d: temp MUX line GPIO%d readings differ again\n",
                           dev / NUM_LTC_CHIPS_PER_BOARD, dev % NUM_LTC_CHIPS_PER_BOARD, line + 1);
            }
            *suspectSweeps = 0;
         }
      }
   }
}
#endif

// Battery task passes needed to read every thermistor mux channel once. Each pass reads the
// same channels on every chip at once, so this does not scale with NUM_LTC_CHIPS_PER_BOARD.
#define THERMISTOR_PASSES_PER_SWEEP ((THERMISTORS_PER_SEGMENT + NUM_THERMISTOR_MEASUREMENTS_PER_CYCLE - 1) / NUM_THERMISTOR_MEASUREMENTS_PER_CYCLE)
// The first sweep after power up reads an unsettled mux and ADC, so it is discarded and
// temperature checks start once the second full sweep is in
#define THERMISTOR_SWEEPS_BEFORE_CHECK (2)
// Temps are read before this check in the same pass, so the counter lags the sweep count by one
#define THERMISTOR_LAG_PASSES ((THERMISTOR_SWEEPS_BEFORE_CHECK * THERMISTOR_PASSES_PER_SWEEP) - 1)
#define MAX_LIMIT_REPORTS_PER_PASS 5

/**
 * @brief Checks cell voltages and temperatures to ensure they are within safe
 * limits, as well as sending out warnings when the values get close to their
 * limits and updating max/min voltages/temps and calculated pack voltage
 *
 * @param[out] maxVoltage The cell voltage of the cell with the max voltage
 * @param[out] minVoltage The cell voltage of the cell with the min voltage
 * @param[out] maxTemp The cell temperature of the cell with the max temperature
 * @param[out] minTemp The cell temperature of the cell with the min temperature
 * @param[out] packVoltage The sum of all the cell voltages, which should be
 * the output voltage of the pack
 * @param[out] cellVoltageOutOfLimits Set if any cell is under or overvoltage
 *
 * @return HAL_ERROR if any cell is overtemp or its thermistor reads 0 V, or under or overvoltage unless
 * CELL_VOLTAGE_LIMITS_HV_DOWN_ONLY_ENABLED is 1 (an AMS fault), HAL_OK otherwise
 */
HAL_StatusTypeDef checkCellVoltagesAndTemps(float *maxVoltage, float *minVoltage, float *maxTemp, float *minTemp, float *packVoltage, float* adjustedPackVoltage, bool *cellVoltageOutOfLimits)
{
   HAL_StatusTypeDef rc = HAL_OK;
   float measure;
   float measure_high;
   float measure_low;
   
   *maxVoltage = 0;
   *minVoltage = limit_overvoltage;
   *maxTemp = -100; // Cells shouldn't get this cold right??
   *minTemp = CELL_OVERTEMP;
   *packVoltage = 0;
   *adjustedPackVoltage = 0;
   *cellVoltageOutOfLimits = false;

   // Unfortunately the thermistors may run slower than the cell voltage measurements
   static uint8_t thermistor_lag_counter = 0;
   enterAdjustedCellVoltages();

   static bool warning_dtc_sent = false;
   int numCellsOutOfLimits = 0;
   for (int i=0; i < NUM_VOLTAGE_CELLS; i++)
   {
      // We have 2 basically confidence measurements
      // We have an adjusted cell measurement which probably overestimates the cell voltage a little at high current
      // We have our standard cell measurement which probably underestimates the cell voltage a little at high current
      measure_high = AdjustedVoltageCell[i];
      measure_low = VoltageCell[i];

      // Check it is within bounds
      if (measure_high < limit_undervoltage || (UNDERVOLTAGE_CHECK_MEASURED_ENABLED && measure_low < limit_undervoltage)) {
         if (++numCellsOutOfLimits <= MAX_LIMIT_REPORTS_PER_PASS) {
            ERROR_PRINT("Cell %d is undervoltage at %f Volts, measured %f\n", i, measure_high, measure_low);
            sendDTC_CRITICAL_CELL_VOLTAGE_LOW(i);
         }
      } else if (measure_low > limit_overvoltage) {
         if (++numCellsOutOfLimits <= MAX_LIMIT_REPORTS_PER_PASS) {
            ERROR_PRINT("Cell %d is overvoltage at %f Volts\n", i, measure_low);
            sendDTC_CRITICAL_CELL_VOLTAGE_HIGH(i);
         }
      } else if (!warning_dtc_sent && measure_high < LIMIT_LOWVOLTAGE_WARNING) {
         ERROR_PRINT("WARN: Cell %d is low voltage at %f Volts\n", i, measure_high);
         sendDTC_WARNING_CELL_VOLTAGE_LOW(i);
         warning_dtc_sent = true;
      }

      // Update max voltage
      if (measure_low > (*maxVoltage)) {(*maxVoltage) = measure_low;}
      if (measure_high < (*minVoltage)) {(*minVoltage) = measure_high;}

      // Sum up cell voltages to get overall pack voltage
      (*adjustedPackVoltage) += measure_high; /*This is our adjusted cell voltage*/
      (*packVoltage) += measure_low;
   }

   *cellVoltageOutOfLimits = numCellsOutOfLimits > 0;
   if (numCellsOutOfLimits > MAX_LIMIT_REPORTS_PER_PASS) {
      ERROR_PRINT("%d cells are out of limits, only the first %d were printed\n", numCellsOutOfLimits,
                  MAX_LIMIT_REPORTS_PER_PASS);
   }
   if (*cellVoltageOutOfLimits && !CELL_VOLTAGE_LIMITS_HV_DOWN_ONLY_ENABLED) {
      rc = HAL_ERROR;
   }

   if(thermistor_lag_counter >= THERMISTOR_LAG_PASSES)
   {
       thermistorSweepComplete = true;
       int numTempsOutOfLimits = 0;
       for (int i=0; i < NUM_TEMP_CELLS; i++)
       {
            // Dead thermistors would trip false temp faults and skew max/min temps
            if (isDeadThermistorChannel(i)) {
                continue;
            }

            // A thermistor that newly reads 0 V: warn once and skip it, instead of counting -17 C as a real temp
            if (isThermistorAt0V(i)) {
                if (!warnedThermistorAt0V[i]) {
                    ERROR_PRINT("WARN: Temp ch %d (battInfo #%d) reads %.1f C, input at 0 V, ignoring it\n",
                                i, i + 1, TempChannel[i]);
                    warnedThermistorAt0V[i] = true;
                }
                continue;
            }
            warnedThermistorAt0V[i] = false;

            measure = TempChannel[i];

            // Check it is within bounds
            if (measure <= THERMISTOR_INPUT_AT_0V_TEMP_C) {
                if (++numTempsOutOfLimits <= MAX_LIMIT_REPORTS_PER_PASS) {
                    ERROR_PRINT("Temp Channel %d (battInfo #%d): input at 0 V, thermistor open or shorted\n", i, i + 1);
                    sendDTC_ERROR_CELL_TEMP_LOW(i);
                }
                continue;
            } else if (measure > CELL_OVERTEMP) {
                if (++numTempsOutOfLimits <= MAX_LIMIT_REPORTS_PER_PASS) {
                    ERROR_PRINT("Temp Channel %d is overtemp at %f deg C\n", i, measure);
                    sendDTC_CRITICAL_CELL_TEMP_HIGH(i);
                }
            } else if (measure > CELL_OVERTEMP_WARNING) {
                if (!warningSentForChannelTemp[i]) {
                    ERROR_PRINT("WARN: Temp Channel %d is high temp at %f deg C\n", i, measure);
                    sendDTC_WARNING_CELL_TEMP_HIGH(i);
                    warningSentForChannelTemp[i] = true;
                }
            } else if(measure > 0 && measure < CELL_UNDERTEMP){
                ERROR_PRINT("Cell %d is undertemp at %f deg C\n", i, measure);
                sendDTC_WARNING_CELL_TEMP_LOW(i);
            } else if(measure > 0 && measure < CELL_UNDERTEMP_WARNING){
                if(!warningSentForChannelTemp[i]) {
                    ERROR_PRINT("WARN: Cell %d is low temp at %f deg C\n", i, measure);
                    sendDTC_WARNING_CELL_TEMP_LOW(i);
                    warningSentForChannelTemp[i] = true;
                }
            } else if (warningSentForChannelTemp[i] == true) {
                warningSentForChannelTemp[i] = false;
            }

            // Update max voltage
            if (measure > (*maxTemp)) {
                (*maxTemp) = measure;
                HighestTempThermistor = i;
            }
            if (measure < (*minTemp)) {(*minTemp) = measure;}
        }
        if (numTempsOutOfLimits > MAX_LIMIT_REPORTS_PER_PASS) {
            ERROR_PRINT("%d temp channels are out of limits, only the first %d were printed\n", numTempsOutOfLimits,
                        MAX_LIMIT_REPORTS_PER_PASS);
        }
        if (numTempsOutOfLimits > 0) {
            rc = HAL_ERROR;
        }

#if IS_BOARD_F7 && LTC_CHIP == ADBMS_CHIP_6830B
        // NUM_THERMISTOR_MEASUREMENTS_PER_CYCLE reads every channel each pass, so each pass is one sweep
        checkThermistorMuxSelectLines();
#endif
   }
   else
   {
        thermistor_lag_counter++;
   }

   return rc;
}


/**
 * @brief Calculates the state of power of the battery pack. TODO: this
 * calculation is from 2017, so should be updated for the 2021 pack
 *
 * @return The state of power of the battery pack (in Watts?)
 */
float calculateStateOfPower()
{
   float maxCurrent =  sqrt((((CELL_MAX_TEMP_C - TempCellMax)/CELL_TIME_TO_FAILURE_ALLOWABLE) * (CELL_HEAT_CAPACITY*CELL_MASS))/CELL_DCR);

   return maxCurrent;
}


/**
 * @brief Calculates the state of charge of the battery pack. This is a measure
 * of how much capacity the pack has left on its current charge. Currently its
 * implemented as a simple ratio of min cell voltage versus safe limits
 *
 * @return State of Charge (percent)
 */
float calculateStateOfCharge()
{
    return 100 *((VoltageCellMin - LIMIT_LOWVOLTAGE) / (LIMIT_HIGHVOLTAGE - LIMIT_LOWVOLTAGE));
}

/**
 * @brief Initializes the battery task
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef batteryStart()
{
#if IS_BOARD_F7 && defined(ENABLE_AMS)
    return batt_init();
#elif IS_BOARD_NUCLEO_F7 || !defined(ENABLE_AMS)
   // For nucleo, cell voltages and temps can be manually changed via CLI for
   // testing, so we don't do anything here
    return HAL_OK;
#else
#error Unsupported board type
#endif
}

/**
 * @brief Publishes the current pack voltage value to the queue for other tasks
 * to read from
 *
 * @param packVoltage The current pack voltage in volts
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef publishPackVoltage(float packVoltage)
{
   xQueueOverwrite(PackVoltageQueue, &packVoltage);

   return HAL_OK;
}

HAL_StatusTypeDef publishAdjustedPackVoltage(float adjustedPackVoltage)
{
   xQueueOverwrite(AdjustedPackVoltageQueue, &adjustedPackVoltage);

   return HAL_OK;
}


/**
 * @brief Gets the current pack voltage. This returns the pack voltage as
 * calculated by summing all the cell voltages.
 *
 * @param packVoltage pointer to a float to return the pack voltage (in volts)
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef getPackVoltage(float *packVoltage)
{
    if (xQueuePeek(PackVoltageQueue, packVoltage, 0) != pdTRUE) {
        ERROR_PRINT("Failed to receive Pack Voltage from queue\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

HAL_StatusTypeDef getAdjustedPackVoltage(float *adjustedPackVoltage)
{
    if (xQueuePeek(AdjustedPackVoltageQueue, adjustedPackVoltage, 0) != pdTRUE) {
        // ERROR_PRINT("Failed to receive Adjusted Pack Voltage from queue\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

/**
 * @brief Creates the pack voltage queues. Needs to be called before RTOS starts
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef initPackVoltageQueues()
{
   PackVoltageQueue = xQueueCreate(1, sizeof(float));

   if (PackVoltageQueue == NULL) {
      ERROR_PRINT("Failed to create pack voltage queue!\n");
      return HAL_ERROR;
   }
   
   AdjustedPackVoltageQueue = xQueueCreate(1, sizeof(float));

   if (AdjustedPackVoltageQueue == NULL) {
      ERROR_PRINT("Failed to create adjusted pack voltage queue!\n");
      return HAL_ERROR;
   }

   return HAL_OK;
}


/**
 * @brief Sets the maximum current for the charger
 *
 * @param maxCurrent The maximum current, in Amps
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef setMaxChargeCurrent(float maxCurrent)
{
  // Range check, arbitrary max that probable will never need to be changed
  if (maxCurrent <= 0 || maxCurrent >= 100)
  {
    return HAL_ERROR;
  }

  maxChargeCurrent = maxCurrent;

  return HAL_OK;
}

/// Time the charger gets after its first start command to report that it sees the battery (StartingState 0) with no
/// faults. On the charge cart it took about 4 s, and 3 s wasn't enough
#define CHARGER_START_TIMEOUT_MS 10000
/// The charger sends ChargeStatus about every second, so a status older than this means it has stopped sending
#define CHARGER_STATUS_MAX_AGE_MS 3000
/// How often the charger's status is printed, while waiting for it to start and while charging
#define CHARGER_PRINT_PERIOD_MS 1000
/// How often balanceCharge prints every AMS chip's die temperature
#define DIE_TEMP_PRINT_PERIOD_MS 10000
/// Added to maxChargeCurrent in every start command, as the old continueCharging always did
#define CHARGER_CURRENT_COMMAND_OFFSET_A 0.2f

/// One charging session's charger state, see serviceCharger
typedef struct {
    TickType_t startTick;     ///< When the session's first start command was sent
    TickType_t lastPrintTick; ///< When the charger's status was last printed
    bool ready;               ///< Has reported that it sees the battery with no faults since startTick
} ChargerSession_t;

typedef enum {
    CHARGER_STARTING,        ///< Not ready yet, and still inside CHARGER_START_TIMEOUT_MS
    CHARGER_RUNNING,         ///< Ready, and its latest status is recent with no faults
    CHARGER_FAILED,          ///< Was ready, but now reports a fault or has stopped sending status
    CHARGER_START_TIMED_OUT, ///< Never got ready within CHARGER_START_TIMEOUT_MS
} ChargerServiceResult_t;

/**
 * @brief Sends the charger a start command with the charge limits. It needs one at least every second to keep
 * charging, so balanceCharge sends one twice a pass
 */
static void sendChargerStartCommand(void)
{
#if IS_BOARD_F7 && defined(ENABLE_CHARGER)
    sendChargerCommand(maxChargeVoltage, maxChargeCurrent + CHARGER_CURRENT_COMMAND_OFFSET_A,
                       true /* start charging */);
#endif
}

/**
 * @brief Starts a charging session: sends the first start command and starts the charger's start timeout. Doesn't
 * wait for the charger, so the cells keep being read while it starts up
 */
static void startChargerSession(ChargerSession_t *session)
{
    DEBUG_PRINT("Starting charge, the charger has %lu s to start\n", (unsigned long)(CHARGER_START_TIMEOUT_MS / 1000));
    session->startTick = xTaskGetTickCount();
    session->lastPrintTick = session->startTick;
    session->ready = false;
    sendChargerStartCommand();
}

#if IS_BOARD_F7 && defined(ENABLE_CHARGER)
/**
 * @brief Prints the charger's latest status in two lines, the first starting with what
 */
static void printChargerSessionStatus(const char *what, const ChargerStatus *status, bool statusSinceStart,
                                      uint32_t statusAgeMs, uint32_t sessionMs)
{
    const unsigned long seconds = sessionMs / 1000;
    const unsigned long tenths = (sessionMs % 1000) / 100;
    if (!statusSinceStart) {
        DEBUG_PRINT("%s, %lu.%lu s in: no status from the charger since the first command\n", what, seconds, tenths);
        return;
    }
    DEBUG_PRINT("%s, %lu.%lu s in: %.1f V, %.1f A (status %lu ms old)\n", what, seconds, tenths, status->voltage,
                status->current, (unsigned long)statusAgeMs);
    DEBUG_PRINT("  StartingState %u, CommunicationState %u, HWFail %u, OverTemp %u, InputVoltage %u\n",
                (unsigned)status->StartingStatus, (unsigned)status->CommunicationState, (unsigned)status->HWFail,
                (unsigned)status->OverTemp, (unsigned)status->InputVoltageStatus);
}
#endif

/**
 * @brief Sends the charger its start command and checks its latest status. Until the charger first reports that it
 * sees the battery with no faults, a bad status only means it's still starting, for up to CHARGER_START_TIMEOUT_MS
 *
 * @return @ref ChargerServiceResult_t
 */
static ChargerServiceResult_t serviceCharger(ChargerSession_t *session)
{
#if IS_BOARD_F7 && defined(ENABLE_CHARGER)
    sendChargerStartCommand();

    ChargerStatus status;
    checkChargerStatus(&status);
    const uint32_t statusAgeMs = chargerStatusAgeMs(); // UINT32_MAX if none has ever arrived
    // After the status age, so a status that arrived since startTick is never older than the session
    const TickType_t now = xTaskGetTickCount();
    const uint32_t sessionMs = (now - session->startTick) * portTICK_PERIOD_MS;
    // Only a status that arrived since the first command counts. The status starts out zeroed, which reads as OK, and
    // one left over from before says nothing about the charger now
    const bool statusSinceStart = statusAgeMs <= sessionMs;
    const bool ok = statusSinceStart && statusAgeMs <= CHARGER_STATUS_MAX_AGE_MS && status.OverallState == CHARGER_OK;
    const bool printDue = (now - session->lastPrintTick) >= pdMS_TO_TICKS(CHARGER_PRINT_PERIOD_MS);

    if (!session->ready) {
        if (ok) {
            session->ready = true;
            session->lastPrintTick = now;
            printChargerSessionStatus("Charger ready", &status, statusSinceStart, statusAgeMs, sessionMs);
            return CHARGER_RUNNING;
        }
        if (sessionMs >= CHARGER_START_TIMEOUT_MS) {
            ERROR_PRINT("Charger didn't start within %lu s\n", (unsigned long)(CHARGER_START_TIMEOUT_MS / 1000));
            printChargerSessionStatus("Charger", &status, statusSinceStart, statusAgeMs, sessionMs);
            if (statusSinceStart && status.StartingStatus) {
                ERROR_PRINT("  StartingState 1: the charger doesn't see the battery at its output\n");
            }
            return CHARGER_START_TIMED_OUT;
        }
        if (printDue) {
            session->lastPrintTick = now;
            printChargerSessionStatus("Waiting for charger", &status, statusSinceStart, statusAgeMs, sessionMs);
        }
        return CHARGER_STARTING;
    }

    if (!ok) {
        ERROR_PRINT("Charger failed while charging\n");
        printChargerSessionStatus("Charger", &status, statusSinceStart, statusAgeMs, sessionMs);
        return CHARGER_FAILED;
    }
    if (printDue) {
        session->lastPrintTick = now;
        printChargerSessionStatus("Charging", &status, statusSinceStart, statusAgeMs, sessionMs);
    }
    return CHARGER_RUNNING;
#else
    (void)session;
    return CHARGER_RUNNING;
#endif
}

/**
 * @brief Sends a command to the charger to stop charging
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef stopCharging()
{
    DEBUG_PRINT("stopping charge\n");
#if IS_BOARD_F7 && defined(ENABLE_CHARGER)
    sendChargerCommand(0, 0, false /* stop charing */);
#endif
    return HAL_OK;
}

/**
 * @brief Stops all cells balancing by sending command to AMS boards
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef stopBalance()
{
#if IS_BOARD_F7 && defined(ENABLE_BALANCE)
    batt_unset_balancing_all_cells();
#endif
    
#if IS_BOARD_F7 && defined(ENABLE_AMS) && defined(ENABLE_BALANCE)
    if (batt_spi_wakeup(false) != HAL_OK) {
        ERROR_PRINT("Failed to wake up boards\n");
        return HAL_ERROR;
    }
    if (batt_write_balancing_config() != HAL_OK) {
        return HAL_ERROR;
    }
#endif

    return HAL_OK;
}

/// Array to store if a cell is balancing
bool isCellBalancing[NUM_VOLTAGE_CELLS] = {0};

/**
 * Set by the balanceNow CLI command. Only used in balancing sessions without the charger: balances
 * right away and ends the session once no cell needs balancing
 */
static volatile bool balanceNowRequested = false;

void setBalanceNow(bool enable)
{
    balanceNowRequested = enable;
}

/**
 * @brief Stops all cells balancing, but stores which cells were balancing to
 * allowing resuming of balance for cells that were balancing
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef pauseBalance()
{
#if IS_BOARD_F7 && defined(ENABLE_BALANCE)
    for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++) {
        if (batt_is_cell_balancing(cell)) {
            isCellBalancing[cell] = true;
        } else {
            isCellBalancing[cell] = false;
        }
    }

    if (stopBalance() != HAL_OK) {
        ERROR_PRINT("Failed to stop balance\n");
        return HAL_ERROR;
    }
#endif

    return HAL_OK;
}

/**
 * @brief Resumes balancing after call to @ref pauseBalance
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef resumeBalance()
{
#if IS_BOARD_F7 && defined(ENABLE_BALANCE)
    for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++) {
        if (isCellBalancing[cell]) {
            batt_balance_cell(cell);
        }
    }
#endif

#if IS_BOARD_F7 && defined(ENABLE_AMS) && defined(ENABLE_BALANCE)
    if (batt_spi_wakeup(false) != HAL_OK) {
        ERROR_PRINT("Failed to wake up boards\n");
        return HAL_ERROR;
    }
    if (batt_write_balancing_config() != HAL_OK) {
        return HAL_ERROR;
    }
#endif

    return HAL_OK;
}

/**
 * @brief Control the balance state of an individual cell. NB: this is
 * inneficient if balancing multiple cells, as he entire balance config is sent
 * to the AMS boards every time this is called. Instead, use the lower level
 * batt_balance_cell/batt_stop_balance_cell to change state for all cells, then
 * call batt_write_config to send the new balance config
 *
 * @param cell The cell to change the balance state of
 * @param set True if should balance cell
 *
 * @return HAL_StatusTypeDef
 */
HAL_StatusTypeDef balance_cell(int cell, bool set)
{
#if IS_BOARD_F7 && defined(ENABLE_BALANCE)
  if (set) batt_balance_cell(cell);
  else batt_stop_balance_cell(cell);
#endif
#if IS_BOARD_F7 && defined(ENABLE_AMS) && defined(ENABLE_BALANCE)
    if (batt_spi_wakeup(false) != HAL_OK) {
        ERROR_PRINT("Failed to wake up boards\n");
        return HAL_ERROR;
    }
    if (batt_write_balancing_config() != HAL_OK) {
        return HAL_ERROR;
    }
#endif
    return HAL_OK;
}


/**
 * @brief Calculates the SoC of a cell from the cell's voltage
 *
 * @param cellVoltage The cell voltage
 *
 * @return the SoC of the cell in percent (0-100)
 */
float getSOCFromVoltage(float cellVoltage)
{
    // mV per step 11.88
    // Use the fixed SOC range, not the fault limits, so changing a limit doesn't rescale SOC
    float VoltsPerLookup = (LIMIT_HIGHVOLTAGE - LIMIT_LOWVOLTAGE) / (NUM_SOC_LOOKUP_VALS-1);
    float lookupIndex = (cellVoltage - LIMIT_LOWVOLTAGE) / VoltsPerLookup;
    if (lookupIndex < 0) { lookupIndex = 0;}
    if (lookupIndex > (NUM_SOC_LOOKUP_VALS-1)) { lookupIndex = (NUM_SOC_LOOKUP_VALS-1);}
    int lookupIndexInt = (int)lookupIndex;

    // linear interpolation
    float soc;
    if (lookupIndex == 0) {
        soc = voltageToSOCLookup[0];
    } else if (lookupIndexInt >= (NUM_SOC_LOOKUP_VALS-1)) {
        soc = voltageToSOCLookup[NUM_SOC_LOOKUP_VALS-1];
    } else {
        soc = map_range_float(lookupIndex, lookupIndexInt, lookupIndexInt+1,
                              voltageToSOCLookup[lookupIndexInt],
                              voltageToSOCLookup[lookupIndexInt+1]);
    }
    return soc;
}

/// The last BMU_ChargeEN_State sent, for the carCanStatus CLI command
static volatile bool chargeEnEverSent = false;
static volatile bool chargeEnLastOn = false;
static volatile bool chargeEnLastQueued = false;
static volatile TickType_t chargeEnLastTick = 0;

/**
 * @brief Sends BMU_ChargeEN_State, which tells the charge cart whether the BMU is charging, and records what was sent
 */
static void sendChargeEnState(bool on)
{
    ChargeEN_State = on ? ChargeEN_State_On : ChargeEN_State_Off;
    const bool queued = (sendCAN_BMU_ChargeEN_State() == HAL_OK);
    chargeEnLastOn = on;
    chargeEnLastQueued = queued;
    chargeEnLastTick = xTaskGetTickCount();
    chargeEnEverSent = true;
}

bool getLastChargeEnSend(bool *on, bool *queued, uint32_t *ageMs)
{
    if (!chargeEnEverSent) {
        return false;
    }
    *on = chargeEnLastOn;
    *queued = chargeEnLastQueued;
    *ageMs = (xTaskGetTickCount() - chargeEnLastTick) * portTICK_PERIOD_MS;
    return true;
}

/**
 * @brief Performs balance charging.
 *
 * @return @ref ChargeReturn
 */
ChargeReturn balanceCharge(Balance_Type_t using_charger)
{
    // Start charge. The charger gets its start window while this loop keeps reading the cells
    ChargerSession_t charger = {0};
    if (using_charger) {
        startChargerSession(&charger);
    }

    bool balancingCells = false; // Are we balancing any cell currently?
    uint32_t lastBalanceCheck = 0;
    bool balanceNowActive = false; // balanceNow override is being applied this loop
    uint32_t dbwTaskNotifications;
    float packVoltage;
    float adjustedPackVoltage;
#if IS_BOARD_F7 && defined(ENABLE_AMS) && LTC_CHIP == ADBMS_CHIP_6830B
    TickType_t lastDieTempPrintTick = xTaskGetTickCount() - pdMS_TO_TICKS(DIE_TEMP_PRINT_PERIOD_MS); // Print on pass 1
#endif

    while (1) {
#if IS_BOARD_F7 && defined(ENABLE_AMS)
       // Let go of the AMS if the last loop left early with it locked, and let a waiting CLI command have it
       batt_ams_unlock_and_yield();
#endif
       /*
        * The charger needs a start command at least every second to keep charging. One is sent here and one at the
        * end of the pass, so the gaps are the end of pass delay, or the cell relaxation plus the AMS reads, not both
        */
       if (using_charger) {
          const ChargerServiceResult_t chargerResult = serviceCharger(&charger);
          if (chargerResult == CHARGER_START_TIMED_OUT) {
             stopCharging();
             stopBalance();
             return CHARGE_ERROR;
          }
          if (chargerResult == CHARGER_FAILED) {
             sendDTC_FATAL_BMU_Charger_ERROR();
             if (boundedContinue()) { continue; }
          }
       }
       /*
         * Print out the cell voltages and temperatures
         */
        float avgTemp = getAvgValidTemp();
        DEBUG_PRINT("Pack Voltage: %f\n", AMS_PackVoltage);
        DEBUG_PRINT("Max Cell Voltage: %f\n", VoltageCellMax);
        DEBUG_PRINT("Min Cell Voltage: %f\n", VoltageCellMin);
        DEBUG_PRINT("Max Cell Temp: %f\n", TempCellMax);
        DEBUG_PRINT("Avg Cell Temp: %f\n", avgTemp);
        DEBUG_PRINT("Min Cell Temp: %f\n", TempCellMin);
#if IS_BOARD_F7 && defined(ENABLE_AMS) && LTC_CHIP == ADBMS_CHIP_6830B
        if (xTaskGetTickCount() - lastDieTempPrintTick >= pdMS_TO_TICKS(DIE_TEMP_PRINT_PERIOD_MS)) {
            char dieTemps[72];
            batt_format_die_temps(dieTemps, sizeof(dieTemps));
            DEBUG_PRINT("Die temps C (* = no balancing): %s\n", dieTemps);
            lastDieTempPrintTick = xTaskGetTickCount();
        }
#endif
        DEBUG_PRINT("__________________________________\n");
        /*
         * Perform cell reading, need to pause any ongoing balance in order to
         * get good voltage readings
         * After we have read, we can re-enable balancing on cells
         */
#if IS_BOARD_F7 && defined(ENABLE_AMS)
        batt_ams_claim();
#endif
        if (pauseBalance() != HAL_OK) {
            ERROR_PRINT("Failed to pause balance!\n");
            if (boundedContinue()) { continue; }
        }
#if IS_BOARD_F7 && defined(ENABLE_AMS)
        // CLI commands can use the AMS while the cells relax
        batt_ams_unlock();
#endif

        // Check in before delay
        watchdogTaskCheckIn(BATTERY_TASK_ID);
        vTaskDelay(pdMS_TO_TICKS(CELL_RELAXATION_TIME_MS));

#if IS_BOARD_F7 && defined(ENABLE_AMS)
        batt_ams_claim();
#endif

#if IS_BOARD_F7 && defined(ENABLE_AMS) && LTC_CHIP == ADBMS_CHIP_6830B
        // Before anything else in the pass, so all of it goes through the right end(s) of the chain
        rollCallAmsChips();
        // Finding a break can take as long as the rest of the pass
        watchdogTaskCheckIn(BATTERY_TASK_ID);
        // Restore any chip that reset, before this pass's conversions
        recoverResetAmsChips();
#endif

        if (readCellVoltagesAndTemps() != HAL_OK) {
            BatteryTaskFailure = READ_CELL_VOLTAGE_TEMPS_FAIL_BIT;
            sendCAN_BMU_BatteryChecks();
            ERROR_PRINT("Failed to read cell voltages and temperatures!\n");
            if (boundedContinueAmsReadFail()) { continue; }
        }

#if IS_BOARD_F7 && defined(ENABLE_AMS) && LTC_CHIP == ADBMS_CHIP_6830B
        bool diagnosticReadFailed;
        if (batt_check_diagnostic_flags(&diagnosticReadFailed) != HAL_OK) {
            BatteryTaskFailure = AMS_DIAGNOSTIC_FLAGS_FAIL_BIT;
            sendCAN_BMU_BatteryChecks();
            ERROR_PRINT("AMS diagnostic flags check failed!\n");
            // A set flag only faults the AMS if its *_FAULT_ENABLED is 1 (ltc_chip.h)
            if (diagnosticReadFailed ? boundedContinueAmsReadFail() : boundedContinueRedCar()) { continue; }
        }
#endif

#if IS_BOARD_F7 && defined(ENABLE_AMS)
        bool openWireReadFailed;
        if (checkForOpenCircuit(&openWireReadFailed) != HAL_OK) {
            ERROR_PRINT("Open wire test failed!\n");
            // A detected open wire always faults the AMS
            if (openWireReadFailed ? boundedContinueAmsReadFail() : boundedContinueRedCar()) { continue; }
        }
#endif

        if (resumeBalance() != HAL_OK) {
            ERROR_PRINT("Failed to resume balance!\n");
            if (boundedContinue()) { continue; }
        }


        /*
         * Safety checks for cells
         */
        bool cellVoltageOutOfLimits;
        HAL_StatusTypeDef cellCheckRc = checkCellVoltagesAndTemps(
                ((float *)&VoltageCellMax), ((float *)&VoltageCellMin),
                ((float *)&TempCellMax), ((float *)&TempCellMin),
                &packVoltage, &adjustedPackVoltage, &cellVoltageOutOfLimits);
        // With CELL_VOLTAGE_LIMITS_HV_DOWN_ONLY_ENABLED, an under or overvoltage cell stops charging and takes HV down
        // without faulting the AMS
        if (CELL_VOLTAGE_LIMITS_HV_DOWN_ONLY_ENABLED && cellVoltageOutOfLimits) {
            if (boundedContinue()) { continue; }
        }
        if (cellCheckRc != HAL_OK) {
            if (boundedContinueRedCar()) { continue; }
        }

        /*
         * Check if we should balance any cells
         * Only balance above a minimum voltage
         */
        // balanceNow only applies without the charger. When just requested, skip the recheck wait
        bool forceBalanceCheck = !using_charger && balanceNowRequested && !balanceNowActive;
        balanceNowActive = !using_charger && balanceNowRequested;

        if (using_charger && !BALANCE_WHILE_CHARGING_ENABLED)
        {
            // Balancing while charging is disabled, make sure nothing is left balancing
            balancingCells = false;
            if (stopBalance() != HAL_OK) {
                ERROR_PRINT("Failed to stop balance\n");
                if (boundedContinue()) { continue; }
            }
        }
        else if (VoltageCellMin >= BALANCE_START_VOLTAGE || !using_charger)
        {
            if (forceBalanceCheck || xTaskGetTickCount() - lastBalanceCheck
                > pdMS_TO_TICKS(BALANCE_RECHECK_PERIOD_MS))
            {
                balancingCells = false;

                /*DEBUG_PRINT("Starting balance\n");*/
                /*DEBUG_PRINT("Voltages:\n");*/
                /*for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++) {*/
                    /*DEBUG_PRINT("%d: %f,", cell, VoltageCell[cell]);*/
                /*}*/
                /*DEBUG_PRINT("\n");*/
                float minCellSOC = getSOCFromVoltage(VoltageCellMin);
                float maxCellSOC = getSOCFromVoltage(VoltageCellMax);
                DEBUG_PRINT("Voltage min %f (SOC %f), max %f (SOC %f)\n\n", VoltageCellMin, minCellSOC, VoltageCellMax, maxCellSOC);
                for (int cell=0; cell < NUM_VOLTAGE_CELLS; cell++) {
                    float cellSOC = getSOCFromVoltage(AdjustedVoltageCell[cell]);
                    watchdogTaskCheckIn(BATTERY_TASK_ID);
#if PRINT_PER_CELL_BALANCE_STATE
                    DEBUG_PRINT("Cell %d Min SOC: %f, Current Voltage: %f, Current SOC: %f\n", cell, minCellSOC, AdjustedVoltageCell[cell], cellSOC);
#endif
                    // Cells without a discharge path, or next to a bad sense tap, are never balanced
                    if (cellSOC - minCellSOC > BALANCE_MIN_SOC_DELTA && batt_cell_can_balance(cell)) {
#if PRINT_PER_CELL_BALANCE_STATE
                        DEBUG_PRINT("Balancing cell %d\n", cell);
#endif
#if IS_BOARD_F7
                        batt_balance_cell(cell);
#endif
                        balancingCells = true;
                    } else {
#if PRINT_PER_CELL_BALANCE_STATE
                      DEBUG_PRINT("Not balancing cell %d\n", cell);
#endif
#if IS_BOARD_F7
                      batt_stop_balance_cell(cell);
#endif
                    }
                }
#if IS_BOARD_F7 && defined(ENABLE_AMS)
                batt_set_disharge_timer(DT_30_SEC);
#endif
                if (batt_spi_wakeup(false) != HAL_OK) {
                    ERROR_PRINT("Failed to wake up boards\n");
                    stopBalance();
                    return CHARGE_ERROR;
                }
                if (batt_write_balancing_config() != HAL_OK) {
                    stopBalance();
                    return CHARGE_ERROR;
                }
                DEBUG_PRINT("Sent config to AMS boards\n");

                lastBalanceCheck = xTaskGetTickCount();

                // balanceNow stops by itself once every cell that can be balanced is within
                // BALANCE_MIN_SOC_DELTA of the lowest cell
                if (balanceNowActive && !balancingCells) {
                    DEBUG_PRINT("balanceNow: cells balanced, stopping\n");
                    balanceNowRequested = false;
                    stopBalance();
                    return CHARGE_DONE;
                }
            }
        } else {
            balancingCells = false;
            DEBUG_PRINT("Can't balance cells as VoltageCellMin (%f) < BALANCE_START_VOLTAGE (%f)\n", VoltageCellMin, BALANCE_START_VOLTAGE);
            if (stopBalance() != HAL_OK) {
                ERROR_PRINT("Failed to stop balance\n");
                if (boundedContinue()) { continue; }
            }
        }

        /*
         * Check if we are done charging/balancing
         * If any cell can't be balanced, nothing can bring it back down, so stop as soon as the
         * highest cell is full instead of waiting for the lowest cell and for balancing to finish
         */
        bool canBalanceAllCells = BALANCE_WHILE_CHARGING_ENABLED && !NO_DISCHARGE_CELLS_ENABLED
                                  && !DO_NOT_BALANCE_CELLS_ENABLED;
        float chargeStopCellVoltage = canBalanceAllCells ? VoltageCellMin : VoltageCellMax;
        bool reachedStopSOC = getSOCFromVoltage(chargeStopCellVoltage) >= CHARGE_STOP_SOC
                              && (!balancingCells || !canBalanceAllCells);
        // Hard cap on the highest cell, whatever the balancing mode
        bool reachedMaxCellVoltage = VoltageCellMax >= CHARGE_MAX_CELL_VOLTAGE;
        if (using_charger && (reachedStopSOC || reachedMaxCellVoltage)) {
            DEBUG_PRINT("Done charging\n");
            if (reachedMaxCellVoltage) {
                DEBUG_PRINT("Max cell %f V reached charge limit %f V\n", VoltageCellMax, CHARGE_MAX_CELL_VOLTAGE);
            }
            // Partial balancing may still be running when we stop on the highest cell
            stopBalance();
            if (using_charger && stopCharging() != HAL_OK) {
                return CHARGE_ERROR;
            }
            break;
        }

        /*
         * Check if we should stop charge mode
         */
        BaseType_t rc = xTaskNotifyWait( 0x00, /* Don't clear any notification bits on entry. */
                         UINT32_MAX, /* Reset the notification value to 0 on exit. */
                         &dbwTaskNotifications, /* Notified value pass out in
                                                   dbwTaskNotifications. */
                         0);                    /* Timeout */

        if (rc == pdTRUE) {
            if (dbwTaskNotifications & (1<<BATTERY_STOP_NOTIFICATION)) {
                /*
                 * A stop ends the session right away, balancing included. It used to keep balancing until the cells
                 * were balanced, in the charging state with HV up, and with 100 ohm bleed resistors that can take
                 * days. Balancing doesn't need HV, so a balance session from HV disable is the way to keep going.
                 * If the stop write fails, the next config write ends the balancing. There's one for every therm
                 */
                DEBUG_PRINT("Stopping charge\n");
                if (using_charger) {
                    stopCharging();
                }
                if (stopBalance() != HAL_OK) {
                    ERROR_PRINT("Failed to stop balance, the next config write will\n");
                }
                // A charge has to end in CHARGE_DONE: the FSM answers CHARGE_STOPPED with another stop request and
                // stays in the charging state
                return using_charger ? CHARGE_DONE : CHARGE_STOPPED;
            } else if (dbwTaskNotifications & (1<<CHARGE_START_NOTIFICATION)) {
                DEBUG_PRINT("Received charge start, but already charging\n");
            } else {
                DEBUG_PRINT("Received invalid notification\n");
            }
        }

        StateBatteryPowerHV = calculateStateOfPower();
        StateBMS = fsmGetState(&fsmHandle);


        /* This sends the following data, all of which get updated each time
         * through the loop
         * - State of Charge
         * - State of Health (not yet implemented)
         * - State of power
         * - TempCellMax
         * - TempCellMin
         * - StateBMS
         * - HighestTempThermistor
         */
        if (sendCAN_BMU_batteryStatusHV() != HAL_OK) {
            ERROR_PRINT("Failed to send batter status HV\n");
            if (boundedContinue()) { continue; }
        }

        publishPackVoltage(packVoltage);
        publishAdjustedPackVoltage(adjustedPackVoltage);

        // Succesfully reach end of loop, update error counter to reflect that
        ERROR_COUNTER_RED_SUCCESS();
        ERROR_COUNTER_SUCCESS();
        /* !!! Change the check in in bounded continue as well if you change
         * this */
        watchdogTaskCheckIn(BATTERY_TASK_ID);
#if IS_BOARD_F7 && defined(ENABLE_AMS)
        batt_ams_unlock();
#endif
        // The pass's second charger command, see the top of the loop
        if (using_charger) {
            sendChargerStartCommand();
        }
        vTaskDelay(pdMS_TO_TICKS(BATTERY_CHARGE_TASK_PERIOD_MS));
    }

    return CHARGE_DONE;
}

/**
 * @brief Check if the cell parameters are close to the red car according to rules
 * @param maxCell Maximum cell voltage
 * @param minCell Minimum cell voltage
 * @param maxTemp Maximum cell temperature
 * @return true if close to red zone, false otherwise
 */
bool hvDownCloseToRed(float maxCell, float minCell, float maxTemp) {
    if (maxCell > CLOSE_TO_RED_MAX_CELL_VOLTAGE) {
        DEBUG_PRINT("max cell");
        return true;
    }

    if (minCell < CLOSE_TO_RED_MIN_CELL_VOLTAGE) {
        DEBUG_PRINT("min cell");
        return true;
    }

    if (maxTemp > CELL_MAX_TEMP_C - 2) {
        DEBUG_PRINT("max temp");
        return true;
    }
    
    return false;
}
/**
 * @brief Task to monitor cell voltages and temperatures, as well as perform
 * balance charging
 */
void batteryTask(void *pvParameter)
{
    DEBUG_PRINT("Starting battery task\n");
    if (initVoltageAndTempArrays() != HAL_OK)
    {
       Error_Handler();
    }

#if IS_BOARD_F7 && defined(ENABLE_AMS)
    // Before the CLI can run a command: it's low priority, this task is realtime
    batt_ams_lock_init();
    batt_ams_claim();
    DEBUG_PRINT("Starting battery init\n");
    const TickType_t startTick = xTaskGetTickCount();
    HAL_StatusTypeDef startRc = batteryStart();
    while (startRc != HAL_OK && xTaskGetTickCount() - startTick < pdMS_TO_TICKS(AMS_START_TIMEOUT_MS))
    {
        vTaskDelay(pdMS_TO_TICKS(AMS_START_RETRY_PERIOD_MS));
        startRc = batteryStart();
    }
    batt_ams_unlock();
    if (startRc != HAL_OK)
    {
        ERROR_PRINT("No answer from the AMS boards in %d ms\n", AMS_START_TIMEOUT_MS);
        BatteryTaskFailure = BATTERY_START_FAIL_BIT;
        sendCAN_BMU_BatteryChecks();
        BatteryTaskError();
    }
#endif

    if (registerTaskToWatch(BATTERY_TASK_ID, pdMS_TO_TICKS(BATTERY_TASK_WATCHDOG_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register battery task with watchdog!\n");
        Error_Handler();
    }

    TickType_t xLastWakeTime = xTaskGetTickCount();

    float packVoltage;
    float adjustedPackVoltage;
    uint32_t dbwTaskNotifications;
    while (1)
    {
#if IS_BOARD_F7 && defined(ENABLE_AMS)
        // Let go of the AMS if a pass, or balanceCharge, left early with it locked, and let a waiting CLI command
        // have it
        batt_ams_unlock_and_yield();
#endif
        bool amsChecksPassed = true; // In this pass
        /*
         * Check if we should start charging
         */
        BaseType_t rc = xTaskNotifyWait( 0x00, /* Don't clear any notification bits on entry. */
                         UINT32_MAX, /* Reset the notification value to 0 on exit. */
                         &dbwTaskNotifications, /* Notified value pass out in
                                                   dbwTaskNotifications. */
                         0);                    /* Timeout */

        if (rc == pdTRUE) {
            if (dbwTaskNotifications & ((1<<CHARGE_START_NOTIFICATION) | (1<<BALANCE_START_NOTIFICATION))) {
                
                if (dbwTaskNotifications & (1<<CHARGE_START_NOTIFICATION))
                {
                    sendChargeEnState(true);
                }
                if (HAL_OK != watchdogTaskChangeTimeout(BATTERY_TASK_ID,
                                                        2*BATTERY_CHARGE_TASK_PERIOD_MS))
                {
                    ERROR_PRINT("Failed to change watchdog timeout for battery task\n");
                } else {
                    ChargeReturn chargeRc;
                    
                    if (dbwTaskNotifications & (1<<CHARGE_START_NOTIFICATION))
                    {
                        chargeRc = balanceCharge(USING_CHARGER);
                    }
                    else if (dbwTaskNotifications & (1<<BALANCE_START_NOTIFICATION))
                    {
                        chargeRc = balanceCharge(USING_CLI);
                    }
                    else
                    {
                        ERROR_PRINT("Processing unknown notification in batteryTask\n");
                        chargeRc = CHARGE_ERROR;
                    }

                    // balanceNow only lasts for one charge/balance session
                    setBalanceNow(false);

                    if (HAL_OK != watchdogTaskChangeTimeout(BATTERY_TASK_ID,
                                                            pdMS_TO_TICKS(BATTERY_TASK_WATCHDOG_MS)))
                    {
                        ERROR_PRINT("Failed to change watchdog timeout for battery task\n");
                    }

                    if (chargeRc == CHARGE_ERROR) {
                        ERROR_PRINT("Failed to balance charge\n");
                        fsmSendEvent(&fsmHandle, EV_Charge_Error, portMAX_DELAY);
                    } else if (chargeRc == CHARGE_DONE) {
                        DEBUG_PRINT("Finished charge/balancing\n");
                        fsmSendEvent(&fsmHandle, EV_Notification_Done, 20);
                    } else if (chargeRc == CHARGE_STOPPED) {
                        DEBUG_PRINT("Stopped charge/balancing\n");
                        fsmSendEvent(&fsmHandle, EV_Notification_Stop, 20);
                    } else {
                        ERROR_PRINT("Unknown charge return code %d\n", chargeRc);
                        fsmSendEvent(&fsmHandle, EV_Charge_Error, portMAX_DELAY);
                    }
                }
                if (dbwTaskNotifications & (1<<CHARGE_START_NOTIFICATION))
                {
                    sendChargeEnState(false);
                }
            }
            else if (dbwTaskNotifications & (1<<BATTERY_STOP_NOTIFICATION)) {
                DEBUG_PRINT("Received charge stop, but not charging\n");
            } else {
                DEBUG_PRINT("Received invalid notification\n");
            }
        }

#if IS_BOARD_F7 && defined(ENABLE_AMS)
        // Keep CLI commands off the AMS until this pass's reads are done
        batt_ams_claim();
#endif

#if IS_BOARD_F7 && defined(ENABLE_AMS) && LTC_CHIP == ADBMS_CHIP_6830B
        // Before anything else in the pass, so all of it goes through the right end(s) of the chain
        rollCallAmsChips();
        // Finding a break can take as long as the rest of the pass
        watchdogTaskCheckIn(BATTERY_TASK_ID);
        // Restore any chip that reset, before this pass's conversions
        recoverResetAmsChips();
#endif

#if IS_BOARD_F7 && defined(ENABLE_AMS)
        bool openWireReadFailed;
        if (checkForOpenCircuit(&openWireReadFailed) != HAL_OK) {
            amsChecksPassed = false;
            BatteryTaskFailure = OPEN_CIRCUIT_FAIL_BIT;
            sendCAN_BMU_BatteryChecks();
            ERROR_PRINT("Open wire test failed!\n");
            // A detected open wire always faults the AMS
            if (openWireReadFailed ? boundedContinueAmsReadFail() : boundedContinueRedCar()) { continue; }
        }
#endif

#if IS_BOARD_F7 && defined(ENABLE_AMS)
        if (readCellVoltagesAndTemps() != HAL_OK) {
            amsChecksPassed = false;
            BatteryTaskFailure = READ_CELL_VOLTAGE_TEMPS_FAIL_BIT;
            sendCAN_BMU_BatteryChecks();
            ERROR_PRINT("Failed to read cell voltages and temperatures!\n");
            if (boundedContinueAmsReadFail()) { continue; }
        }
#endif

#if IS_BOARD_F7 && defined(ENABLE_AMS) && LTC_CHIP == ADBMS_CHIP_6830B
        bool diagnosticReadFailed;
        if (batt_check_diagnostic_flags(&diagnosticReadFailed) != HAL_OK) {
            amsChecksPassed = false;
            BatteryTaskFailure = AMS_DIAGNOSTIC_FLAGS_FAIL_BIT;
            sendCAN_BMU_BatteryChecks();
            ERROR_PRINT("AMS diagnostic flags check failed!\n");
            // A set flag only faults the AMS if its *_FAULT_ENABLED is 1 (ltc_chip.h)
            if (diagnosticReadFailed ? boundedContinueAmsReadFail() : boundedContinueRedCar()) { continue; }
        }
#endif
#if IS_BOARD_F7 && defined(ENABLE_AMS)
        batt_ams_unlock();
#endif
        //  read the voltages and temps for close to red checks
        bool cellVoltageOutOfLimits;
        HAL_StatusTypeDef ret = checkCellVoltagesAndTemps(
              ((float *)&VoltageCellMax), ((float *)&VoltageCellMin),
              ((float *)&TempCellMax), ((float *)&TempCellMin),
              &packVoltage, &adjustedPackVoltage, &cellVoltageOutOfLimits);

        // check if the voltages and temps are within safe limits
        if (ret != HAL_OK) {
            amsChecksPassed = false;
            BatteryTaskFailure = CHECK_CELL_VOLTAGE_TEMPS_FAIL_BIT;
            sendCAN_BMU_BatteryChecks();
            ERROR_PRINT("Failed check of battery cell voltages and temps\n");
            if (boundedContinueRedCar()) { continue; }
        }

        // With CELL_VOLTAGE_LIMITS_HV_DOWN_ONLY_ENABLED, an under or overvoltage cell takes HV down (or keeps it from
        // coming up) like close to red, without faulting the AMS
        if ((CELL_VOLTAGE_LIMITS_HV_DOWN_ONLY_ENABLED && cellVoltageOutOfLimits)
            || hvDownCloseToRed(VoltageCellMax, VoltageCellMin, TempCellMax)){
            BatteryTaskFailure = CLOSE_TO_RED_FAIL_BIT;
            sendCAN_BMU_BatteryChecks();
            ERROR_PRINT("Going HV Down close to edge\n");
            if (boundedContinue()) { continue; }
        }

        if (publishPackVoltage(packVoltage) != HAL_OK) {
            BatteryTaskFailure = PACK_VOLTAGE_FAIL_BIT;
            sendCAN_BMU_BatteryChecks();
            ERROR_PRINT("Failed to publish pack voltage\n");
            if (boundedContinue()) { continue; }
        }
        // Adjusted Pack Voltage not critical
        publishAdjustedPackVoltage(adjustedPackVoltage);

        StateBatteryPowerHV = calculateStateOfPower();
        StateBMS = fsmGetState(&fsmHandle);


        /* This sends the following data, all of which get updated each time
         * through the loop
         * - State of Charge
         * - State of Health (not yet implemented)
         * - State of power
         * - TempCellMax
         * - TempCellMin
         * - StateBMS
         * - HighestTempThermistor
         */
        if (sendCAN_BMU_batteryStatusHV() != HAL_OK) {
            ERROR_PRINT("Failed to send battery status HV\n");
            if (boundedContinue()) { continue; }
        }

        static bool released_soc = false;
        if(!released_soc)
        {
            xTaskNotifyGive(stateOfChargeHandle);
            released_soc = true;
        }
#if IS_BOARD_F7 && defined(ENABLE_AMS)
\        if (amsChecksPassed && isThermistorSweepComplete()) {
            amsRelayClose();
        }
#else
        (void)amsChecksPassed;
#endif

        // Succesfully reach end of loop, update error counter to reflect that
        ERROR_COUNTER_RED_SUCCESS();
        ERROR_COUNTER_SUCCESS();
        /*!!! Change the check in in bounded continue as well if you change
         * this */
        watchdogTaskCheckIn(BATTERY_TASK_ID);
#if IS_BOARD_F7 && defined(ENABLE_AMS)
        // A pass takes longer than BATTERY_TASK_PERIOD_MS, so the delay below often doesn't sleep at all. Step aside
        // here if a CLI command is waiting for the AMS
        batt_ams_unlock_and_yield();
#endif
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(BATTERY_TASK_PERIOD_MS));
    }
}

/*
 * CAN Send task for cell voltages and temperatures
 */

/// The period to send cell voltage and temperature CAN messages
#define CAN_CELL_SEND_PERIOD_MS 50

bool sendOneCellVoltAndTemp = false;
int cellToSend;

/**
 * @brief Repeatedly send the cell voltage and temperature for a specific cell.
 * This is instead of the normal behaviour which cycles through all the cells
 * sending a message every @ref CAN_CELL_SEND_PERIOD_MS. Useful for battery
 * testing to monitor a cell at higher frequency
 *
 * @param cellIdx The cell to repeatedly send (note, this uses firmwares 0
 * based indexing, instead of electricals 1 based indexing of cell numbers)
 */
void setSendOnlyOneCell(int cellIdx)
{
  sendOneCellVoltAndTemp = true;
  cellToSend = cellIdx;
}

/**
 * @brief Stop sending only one cell repeatedly, and go back to sending all
 * cells over CAN
 */
void clearSendOnlyOneCell()
{
  sendOneCellVoltAndTemp = false;
}

// Round up input to the nearest multiple. 
// ex. roundUpNearestMultiple(7, 100) = 100
//     roundUpNearestMultiple(117, 100) = 200
//     roundUpNearestMultiple(70, 3) = 72 (our use case for cell indexing)
static inline uint8_t roundUpNearestMultiple(uint8_t input, uint8_t multiple)
{
    return (multiple <= 1 || input % multiple == 0) ? input : input + (multiple - (input % multiple));
}

/**
 * @brief Sends the cell voltages and temperatures over CAN
 *
 */
void canSendCellTask(void *pvParameters)
{

    uint32_t cellIdxToSend = 0;
    TickType_t xLastWakeTime = xTaskGetTickCount();

    if (registerTaskToWatch(CAN_CELL_SEND_TASK_ID, 5*pdMS_TO_TICKS(CAN_CELL_SEND_PERIOD_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("ERROR: Failed to register canSendCellTask with watchdog\n");
    }
    while (1) {
        if (sendOneCellVoltAndTemp) {
            // The cell index for sending should be a multiple of 3, as the cells are
            // sent in groups of 3
            cellIdxToSend = cellToSend - (cellToSend % CAN_TX_CELL_GROUP_LEN);
        }

        sendCAN_BMU_CellVoltage(cellIdxToSend);
        vTaskDelay(2); // Added to prevent CAN mailbox full
        sendCAN_BMU_CellVoltage_Adjusted(cellIdxToSend);
        vTaskDelay(2); // Added to prevent CAN mailbox full
        sendCAN_BMU_ChannelTemp(cellIdxToSend);

        // Move on to next cells
        // 3 Cells per CAN message
        cellIdxToSend += CAN_TX_CELL_GROUP_LEN;
        if(cellIdxToSend >= NUM_VOLTAGE_CELLS)
        {
            cellIdxToSend = 0;
        }
        watchdogTaskCheckIn(CAN_CELL_SEND_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(CAN_CELL_SEND_PERIOD_MS));
    }
}
