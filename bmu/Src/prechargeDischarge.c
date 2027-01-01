/**
  *****************************************************************************
  * @file    prechargeDischarge.c
  * @author  Richard Matthews
  * @brief   Controls the precharge and dishcarge procedures of the HV bus
  * @details The precharge and discharge procedure is repsonsible for safely
  * connecting and disconnecting the HV battery pack from the motor
  * controllers. It is controlled by the precharge discharge task (pcdcTask).
  * The main control state machine initiates precharge and discharge with
  * sendPcdcCommand, and discharge is initiated by the state machine in the case
  * of errors.
  *
  *****************************************************************************
  */

#include "prechargeDischarge.h"
#include "controlStateMachine.h"
#include "contactorControl.h"
#include "debug.h"
#include "FreeRTOS.h"
#include "task.h"
#include "math.h"
#include "bmu_can.h"
#include "bmu_dtc.h"
#include "batteries.h"
#include "canReceive.h"
#include "cmsis_os.h"
#include "ltc_chip.h"
#include "ltc_chip_interface.h"

/** Define this to enable contactor control, otherwise PCDC will always
 *  return successful.
 */
#define ENABLE_PRECHARGE_DISCHARGE

/**
 * Return types for precharge and discharge functions
 */
typedef enum Precharge_Discharge_Return_t {
    PCDC_DONE,    ///< Precharge/Discharge completed
    PCDC_STOPPED, ///< Precharge/Discharge stopped succesfully (as requested by task notification)
    PCDC_ERROR    ///< Error occured during Precharge/Discharge
} Precharge_Discharge_Return_t;

/**
 * Type of precharge to perform. This changes the checks performed during
 * precharge, due to different capacitance of motor controllers and chargers.
 */
typedef enum Precharge_Type_t {
    PC_MotorControllers, ///< Precharge motor controllers
    PC_Charger,          ///< Precharge charger
    PC_NumTypes,         ///< Must be defined last to accurately count enum
} Precharge_Type_t;


Precharge_Discharge_Return_t discharge();

HAL_StatusTypeDef pcdcInit()
{
    DEBUG_PRINT("PCDC Init\n");
    return HAL_OK;
}

#define PCDC_COMMAND_NUMBER_SHIFT 8

extern osThreadId PCDCHandle;

/// The number of the last command sent, and of the one the last finished precharge was for
static volatile uint32_t lastCommandNumber = 0;
static volatile uint32_t finishedCommandNumber = 0;

/// A command that stopped a precharge, for the pcdcTask to do next. 0 is none
static uint32_t pendingCommand = 0;

/**
 * @brief Send the pcdcTask a command
 */
void sendPcdcCommand(PCDC_Notifications_t command)
{
    taskENTER_CRITICAL();
    const uint32_t number = ++lastCommandNumber;
    taskEXIT_CRITICAL();
    xTaskNotify(PCDCHandle, (number << PCDC_COMMAND_NUMBER_SHIFT) | (1U << command), eSetValueWithOverwrite);
}

/**
 * @brief When EV_Precharge_Finished arrives, false if another command was sent since that precharge started
 */
bool isPrechargeStillWanted(void)
{
    return finishedCommandNumber == lastCommandNumber;
}

/**
 * @brief Wait during a precharge
 */
static bool waitOrNewCommand(uint32_t waitMs)
{
    uint32_t command = 0;
    if (xTaskNotifyWait(0, UINT32_MAX, &command, pdMS_TO_TICKS(waitMs)) != pdTRUE) {
        return false;
    }
    openAllContactors();
    pendingCommand = command;
    DEBUG_PRINT("Precharge Stopped\n");
    return true;
}

/**
 * @brief Refuse to precharge if any cell is already outside the voltage limits
 *
 * @return HAL_StatusTypeDef
 */
static HAL_StatusTypeDef checkCellVoltages(void)
{
    float rawVoltage;
    float adjustedVoltage;
    for (int i = 0; i < NUM_VOLTAGE_CELLS; i++) {
        rawVoltage = VoltageCell[i];
        adjustedVoltage = AdjustedVoltageCell[i];
        if (rawVoltage > DEFAULT_LIMIT_OVERVOLTAGE) {
            ERROR_PRINT("Cell %d is overvoltage at %f Volts\n", i, rawVoltage);
            return HAL_ERROR;
        }
        if (adjustedVoltage < LIMIT_UNDERVOLTAGE_TO_START) {
            ERROR_PRINT("Cell %d is undervoltage at %f Volts\n", i, adjustedVoltage);
            return HAL_ERROR;
        }
    }
    return HAL_OK;
}

/**
 * @brief Update HV Bus measurements
 *
 * @param[out] VBus pointer to float to store HV Bus voltage measurement in
 * volts
 * @param[out] VBatt pointer to float to store HV Battery voltage measurement in
 * volts
 * @param[out] IBus pointer to float to store HV Bus current measurement in
 * amps
 *
 * @return HAL_StatusTypeDef
 */

HAL_StatusTypeDef updateMeasurements(float *VBus, float *VBatt, float *IBus)
{
    if (getVBatt(VBatt) != HAL_OK) {
        return HAL_ERROR;
    }
    if (getVBus(VBus) != HAL_OK) {
        return HAL_ERROR;
    }
    if (getIBus(IBus) != HAL_OK) {
        return HAL_ERROR;
    }

    return HAL_OK;
}

// Set by CLI to modify precharge so it succeeds on HITL
bool HITL_Precharge_Mode = false;
float HITL_VPACK = 0;

// PC_MotorControllers precharges into motor controllers, so assumes a high
// capacitance and therefore precharge current
// PC_Charger precharges into the charger, so assumes a low capacitance and
// therefore negligible current
/**
 * @brief Perform precharge. If succesful, bus voltage will equal battery
 * voltage.
 *
 * @param prechargeType @ref PC_MotorControllers precharges into motor controllers,
 * so assumes a high capacitance and therefore precharge current. @ref PC_Charger
 * precharges into the charger, so assumes a low capacitance and therefore
 * negligible current
 *
 * @return @ref Precharge_Discharge_Return_t
 */
Precharge_Discharge_Return_t precharge(Precharge_Type_t prechargeType)
{
    float VBatt, VBus, IBus;
    DEBUG_PRINT("precharge type %d\n", prechargeType);
    if (prechargeType >= PC_NumTypes) {
        ERROR_PRINT("Invalid precharge type %d\n", prechargeType);
        return PCDC_ERROR;
    }

    if (checkCellVoltages() != HAL_OK) {
        ERROR_PRINT("Cell voltages are out of bounds\n");
        return PCDC_ERROR;
    }

    float packVoltage;
    if (HITL_Precharge_Mode) {
        packVoltage = HITL_VPACK;
    } else {
        // Used to store the pack voltage before precharging (STEP 2), so we know
        // when we are done precharging
        // For step 1 and 2, get the value from the ams boards
        if (getPackVoltage(&packVoltage) != HAL_OK) {
            ERROR_PRINT("Failed to get pack voltage for precharge from queue\n");
            return PCDC_ERROR;
        }
        DEBUG_PRINT("pack voltage %f\n", packVoltage);
    }

    PrechargeState = 0; 
    sendCAN_PrechargeState();
    /*
     * Step 1:
     * IShunt == 0
     * VBUS = 0
     * VBATT = VPACK / 2
     */
    setPrechargeContactor(CONTACTOR_OPEN);
    setPosContactor(CONTACTOR_OPEN);
    setNegContactor(CONTACTOR_OPEN);

    // Delay for contactors to open and measurements to stabilize
    // Should already be the case for this step, but just in case
    if (waitOrNewCommand(PRECHARGE_STEP_1_WAIT_TIME_MS)) {
        return PCDC_STOPPED;
    }

    if (updateMeasurements(&VBus, &VBatt, &IBus) != HAL_OK) {
        DEBUG_PRINT("Update falied\r\n");
        return PCDC_ERROR;
    }

    if (VBus > packVoltage * PRECHARGE_STEP_1_VBUS_MAX_PERCENT_VPACK)
    {
        DEBUG_PRINT("Already precharged, discharging\n");
        if (discharge() != PCDC_DONE) {
            return PCDC_ERROR;
        }
        if (waitOrNewCommand(0)) {
            return PCDC_STOPPED;
        }
        if (updateMeasurements(&VBus, &VBatt, &IBus) != HAL_OK) {
            return PCDC_ERROR;
        }
    }

    DEBUG_PRINT("PC Step 1\n");
    ERROR_PRINT("INFO: VBUS %f\n", VBus);
    if (VBus > packVoltage * PRECHARGE_STEP_1_VBUS_MAX_PERCENT_VPACK)
    {
        ERROR_PRINT("ERROR: VBUS %f > %f\n", VBus,
                    packVoltage * PRECHARGE_STEP_1_VBUS_MAX_PERCENT_VPACK);
        return PCDC_ERROR;
    }

    ERROR_PRINT("INFO: IBus %f\n", IBus);
    if (IBus > PRECHARGE_STEP_1_CURRENT_MAX) {
        ERROR_PRINT("ERROR: IBus %f > %f\n", IBus, PRECHARGE_STEP_1_CURRENT_MAX);
        return PCDC_ERROR;
    }

    PrechargeState = 1; 
    sendCAN_PrechargeState();
    if (checkCellVoltages() != HAL_OK) {
        ERROR_PRINT("Cell voltages are out of bounds\n");
        return PCDC_ERROR;
    }
    /*
     * Step 2:
     * IShunt == 0
     * VBUS = 0
     * VBATT = 0.29*VPACK
     * Close Precharge contactor
     */
    setPrechargeContactor(CONTACTOR_CLOSED);
    setPosContactor(CONTACTOR_OPEN);
    setNegContactor(CONTACTOR_OPEN);

    uint32_t startTickCount = xTaskGetTickCount();
    do {
        // Delay for contactors to close and measurements to stabilize
        if (waitOrNewCommand(PRECHARGE_STEP_2_WAIT_TIME_MS)) {
            return PCDC_STOPPED;
        }

        if (updateMeasurements(&VBus, &VBatt, &IBus) != HAL_OK) {
            return PCDC_ERROR;
        }

        if (xTaskGetTickCount() - startTickCount > PRECHARGE_STEP_2_TIMEOUT) {
            ERROR_PRINT("Precharge step 2 timed out waiting for IBus to zero\n");
            ERROR_PRINT("INFO: VBUS %f\n", VBus);
            ERROR_PRINT("INFO: VBatt %f\n", VBatt);
            ERROR_PRINT("INFO: IBus %f\n", IBus);
            return PCDC_ERROR;
        }
    } while (IBus > PRECHARGE_STEP_2_CURRENT_MAX);

    DEBUG_PRINT("PC Step 2\n");
    ERROR_PRINT("INFO: VBUS %f\n", VBus);
    
    //Due to IMD bias
    if (VBus > packVoltage * PRECHARGE_STEP_2_VBUS_MAX_PERCENT_VPACK)
    {
        ERROR_PRINT("ERROR: VBUS %f > %f\n", VBus,
                    packVoltage * PRECHARGE_STEP_2_VBUS_MAX_PERCENT_VPACK);
        return PCDC_ERROR;
    }
    ERROR_PRINT("INFO: VBatt %f\n", VBatt);
    if (VBatt > packVoltage*PRECHARGE_STEP_2_PERCENT_VBATT_MAX) {
        ERROR_PRINT("ERROR: VBatt %f > %f\n", VBatt, packVoltage*PRECHARGE_STEP_2_PERCENT_VBATT_MAX);
        return PCDC_ERROR;
    }
    ERROR_PRINT("INFO: IBus %f\n", IBus);

    PrechargeState = 2; 
    sendCAN_PrechargeState();
    if (checkCellVoltages() != HAL_OK) {
        ERROR_PRINT("Cell voltages are out of bounds\n");
        return PCDC_ERROR;
    }
    /*
     * Step 3:
     * IShunt == 0
     * VBUS = 0
     * VBATT = VPACK / 2
     * Precharge open, neg contactor close, pos contactor open
     */

    // !!Need to open precharge before closing NEG contactor!!
    setPrechargeContactor(CONTACTOR_OPEN);
    setNegContactor(CONTACTOR_CLOSED);
    setPosContactor(CONTACTOR_OPEN);

    // Delay for contactors to close and measurements to stabilize
    if (waitOrNewCommand(PRECHARGE_STEP_3_WAIT_TIME_MS)) {
        return PCDC_STOPPED;
    }

    if (updateMeasurements(&VBus, &VBatt, &IBus) != HAL_OK) {
        return PCDC_ERROR;
    }

    DEBUG_PRINT("PC Step 3\n");
    ERROR_PRINT("INFO: VBUS %f\n", VBus);
    ERROR_PRINT("INFO: VBATT %f\n", VBatt);
    if (VBus > packVoltage * PRECHARGE_STEP_3_VBUS_MAX_PERCENT_VPACK)
    {
        ERROR_PRINT("ERROR: VBUS %f > %f\n", VBus,
                    packVoltage * PRECHARGE_STEP_3_VBUS_MAX_PERCENT_VPACK);
        return PCDC_ERROR;
    }
    ERROR_PRINT("INFO: VBatt %f\n", VBatt);
    if (VBatt < packVoltage * PRECHARGE_STEP_3_VBATT_MIN_PERCENT_VPACK) {
        ERROR_PRINT("ERROR: VBatt %f < %f\n", VBatt,
                    packVoltage * PRECHARGE_STEP_3_VBATT_MIN_PERCENT_VPACK);
        return PCDC_ERROR;
    }
    ERROR_PRINT("INFO: IBus %f\n", IBus);
    if (IBus > PRECHARGE_STEP_3_CURRENT_MAX) {
        ERROR_PRINT("ERROR: IBus %f > %f\n", IBus, PRECHARGE_STEP_3_CURRENT_MAX);
        return PCDC_ERROR;
    }

    PrechargeState = 3; 
    sendCAN_PrechargeState();
    if (checkCellVoltages() != HAL_OK) {
        ERROR_PRINT("Cell voltages are out of bounds\n");
        return PCDC_ERROR;
    }
    /*
     * Step 4:
     * IShunt >= 1
     * VBUS = 0
     * VBATT = VPACK
     * precharge closed, neg contactor closed, pos contactor open
     */

    DEBUG_PRINT("PC Step 4\n");

    float maxIBus = 0;
    DEBUG_PRINT("VPack %f\r\nTick, VBUS, VBATT, IBUS\n", packVoltage);
    startTickCount = xTaskGetTickCount();

    setPrechargeContactor(CONTACTOR_CLOSED);
    setNegContactor(CONTACTOR_CLOSED);
    setPosContactor(CONTACTOR_OPEN);

    do {
        if (updateMeasurements(&VBus, &VBatt, &IBus) != HAL_OK) {
            return PCDC_ERROR;
        }

        ERROR_PRINT("%lu, %f, %f, %f\r\n", xTaskGetTickCount(), VBus, VBatt, IBus);
        if (IBus > maxIBus) {
            maxIBus = IBus;
        }
        if (waitOrNewCommand(PRECHARGE_STEP_4_CURRENT_MEASURE_PERIOD_MS)) {
            return PCDC_STOPPED;
        }
        if (xTaskGetTickCount() - startTickCount > PRECHARGE_STEP_4_TIMEOUT) {
            ERROR_PRINT("Precharge timed out\n");
            ERROR_PRINT("INFO: VBUS %f\n", VBus);
            ERROR_PRINT("INFO: VBatt %f\n", VBatt);
            ERROR_PRINT("INFO: IBus %f\n", IBus);
            return PCDC_ERROR;
        }
    } while (VBus < (packVoltage*PRECHARGE_STEP_4_COMPLETE_PERCENT_VPACK));

    uint32_t prechargeTime = xTaskGetTickCount() - startTickCount;
    DEBUG_PRINT("Precharge took %lu ticks\n", prechargeTime);
    ERROR_PRINT("INFO: VBUS %f\n", VBus);
    ERROR_PRINT("INFO: VBatt %f\n", VBatt);
    ERROR_PRINT("INFO: IBus %f\n", IBus);

    if (prechargeType == PC_MotorControllers) {
        // Current starts at Vpack / 4700 R when the precharge contactor closes, the least the peak can be
        float minPrechargeCurrent = (packVoltage) / PRECHARGE_RESISTOR_STAGE_1_OHMS;
        minPrechargeCurrent *= MIN_PRECHARGE_PERCENT_IDEAL_CURRENT;
        DEBUG_PRINT("Info: Max IBus: %f, needed %f\n", maxIBus, minPrechargeCurrent);
        if (!HITL_Precharge_Mode && PRECHARGE_CURRENT_CHECK_ENABLED) {
            if (maxIBus < minPrechargeCurrent) {
            	ERROR_PRINT("Failed Step 4\n");
                ERROR_PRINT("Didn't detect precharge current!\n");
                ERROR_PRINT("Max IBus: %f, needed %f\n", maxIBus, minPrechargeCurrent);
                return PCDC_ERROR;
            }
        }
    }

    PrechargeState = 4; 
    sendCAN_PrechargeState();
    if (checkCellVoltages() != HAL_OK) {
        ERROR_PRINT("Cell voltages are out of bounds\n");
        return PCDC_ERROR;
    }
    /*
     * Step 5:
     * IShunt has spike due to closing pos contactor
     */


    DEBUG_PRINT("PC Step 5\n");

    float step4EndVBus = VBus;
    DEBUG_PRINT("Step4EndVBus: %f\n", step4EndVBus);

    setPrechargeContactor(CONTACTOR_CLOSED);
    setNegContactor(CONTACTOR_CLOSED);
    setPosContactor(CONTACTOR_CLOSED);

    startTickCount = xTaskGetTickCount();
    DEBUG_PRINT("Tick, VBUS, VBATT, IBUS\n");
    do {
        if (updateMeasurements(&VBus, &VBatt, &IBus) != HAL_OK) {
            return PCDC_ERROR;
        }
        ERROR_PRINT("%lu,", xTaskGetTickCount());
        ERROR_PRINT("%f,", VBus);
        ERROR_PRINT("%f,", VBatt);
        ERROR_PRINT("%f\n", IBus);
        if (IBus > maxIBus) {
            maxIBus = IBus;
        }
        if (waitOrNewCommand(PRECHARGE_STEP_5_CURRENT_MEASURE_PERIOD_MS)) {
            return PCDC_STOPPED;
        }
        if (xTaskGetTickCount() - startTickCount > PRECHARGE_STEP_5_TIMEOUT) {
            ERROR_PRINT("Precharge timed out\n");
            ERROR_PRINT("INFO: VBUS %f\n", VBus);
            ERROR_PRINT("INFO: VBatt %f\n", VBatt);
            ERROR_PRINT("INFO: IBus %f\n", IBus);
            return PCDC_ERROR;
        }
    } while (VBus < (packVoltage*PRECHARGE_STEP_5_COMPLETE_PERCENT_VPACK));

    DEBUG_PRINT("Precharge step 5 took %lu ticks\n", xTaskGetTickCount() - startTickCount);

    if (prechargeType == PC_MotorControllers) {
        // Step 4 ends above 300 V, so the second stage is in
        float minIBusSpike = (packVoltage - step4EndVBus) / PRECHARGE_RESISTOR_STAGE_2_OHMS;
        minIBusSpike *= PRECHARGE_STEP_5_PERCENT_IDEAL_CURRENT_REQUIRED;

        DEBUG_PRINT("Info: Max IBus: %f, needed %f\n", maxIBus, minIBusSpike);
        if (!HITL_Precharge_Mode && PRECHARGE_CURRENT_CHECK_ENABLED) {
            if (maxIBus < minIBusSpike) {
                ERROR_PRINT("IBus %f, required spike %f\n", maxIBus, minIBusSpike);
                return PCDC_ERROR;
            }
        }
    }

    ERROR_PRINT("INFO: VBUS %f\n", VBus);
    ERROR_PRINT("INFO: VBatt %f\n", VBatt);
    ERROR_PRINT("INFO: IBus %f\n", IBus);

    DEBUG_PRINT("Finished Precharge\n");

    PrechargeState = 5; 
    sendCAN_PrechargeState();
    return PCDC_DONE;
}

/**
 * @brief Wait for the inverters to stop drawing or regenerating current
 */
static void waitForZeroCurrent(void)
{
    const uint32_t startTick = xTaskGetTickCount();
    float IBus = 0;

    while (1) {
        IvtResultRecord_t reading;
        ivtGetResult(IVT_RESULT_I, &reading);
        const int32_t readAfterMs = (int32_t)(reading.lastTick - startTick) * (int32_t)portTICK_PERIOD_MS;
        const bool isKnown = reading.frames > 0 && readAfterMs >= ZERO_CURRENT_READING_MIN_DELAY_MS;
        if (getIBus(&IBus) == HAL_OK && isKnown && fabsf(IBus) <= ZERO_CURRENT_MAX_AMPS) {
            return;
        }
        if (xTaskGetTickCount() - startTick > pdMS_TO_TICKS(CONTACTOR_OPEN_ZERO_CURRENT_TIMEOUT_MS)) {
            ERROR_PRINT("Timed out waiting for zero current before opening contactors\n");
            return;
        }
        IBus_Data = IBus;
        sendCAN_Discharge_Data();
        vTaskDelay(1);
    }
}

/**
 * @brief Discharges HV Bus. Opens contactors which connects in discharge
 * resistor to discharge bus voltage. This function sends out a warning DTC,
 * then waits (with timeout) for bus current to go to zero before opening
 * contactors. This attempts to avoid opening contactors under load which can
 * cause arcing/welding of contactors (very bad).
 *
 * @return @ref Precharge_Discharge_Return_t
 */
Precharge_Discharge_Return_t discharge()
{
    sendDTC_WARNING_CONTACTOR_OPEN_IMPENDING();
    DEBUG_PRINT("Discharge start, waiting for zero current\n");
    float IBus, VBus, VBatt;

    //Reset the can logs signals
    DischargeState = 0;
    VBus_Data = 0;
    VBatt_Data = 0;
    IBus_Data = 0;

    waitForZeroCurrent();
    openAllContactors();

    //Publish Discharge state for can logs
    DischargeState = 1;
    IBus_Data = 0;
    sendCAN_Discharge_Data();

    DEBUG_PRINT("Tick, VBUS, VBATT, IBUS\n");
    const uint32_t startTick = xTaskGetTickCount();
    while (1) {
        if (updateMeasurements(&VBus, &VBatt, &IBus) != HAL_OK) {
            return PCDC_ERROR;
        }

        ERROR_PRINT("%lu,", xTaskGetTickCount());
        ERROR_PRINT("%f,", VBus);
        ERROR_PRINT("%f,", VBatt);
        ERROR_PRINT("%f\n", IBus);

        VBus_Data = VBus;
        VBatt_Data = VBatt;
        IBus_Data = IBus;
        sendCAN_Discharge_Data();

        if (VBus <= DISCHARGE_DONE_BUS_VOLTAGE) {
            break;
        }
        if (xTaskGetTickCount() - startTick > pdMS_TO_TICKS(DISCHARGE_TIMEOUT_MS)) {
            if (VBus <= DISCHARGE_TIMEOUT_MAX_BUS_VOLTAGE) {
                break; // The voltage reading has an offset, or something feeds the bus a little
            }
            ERROR_PRINT("Bus still at %f V after %d s, check the discharge relay and resistor, and the IVT\n", VBus,
                        DISCHARGE_TIMEOUT_MS / 1000);
            return PCDC_ERROR;
        }
        vTaskDelay(pdMS_TO_TICKS(DISCHARGE_MEASURE_PERIOD_MS));
    }

    ERROR_PRINT("INFO: VBUS %f\n", VBus);
    ERROR_PRINT("INFO: VBatt %f\n", VBatt);
    ERROR_PRINT("INFO: IBus %f\n", IBus);

    DEBUG_PRINT("Discharge done\n");

    VBus_Data = 0;
    VBatt_Data = 0;
    IBus_Data = 0;
    DischargeState = 2;
    sendCAN_Discharge_Data();
    return PCDC_DONE;
}

/**
 * @brief Discharge, and fault if the bus doesn't come down
 *
 * @return true if the bus is discharged
 */
static bool dischargeOrFault(void)
{
#ifdef ENABLE_PRECHARGE_DISCHARGE
    if (discharge() != PCDC_DONE) {
        openAllContactors();
        fsmSendEvent(&fsmHandle, EV_PrechargeDischarge_Fail, portMAX_DELAY);
        sendDTC_FATAL_DischargeFailed((uint32_t)DischargeState);
        ERROR_PRINT("Failed to discharge\n");
        return false;
    }
#endif
    return true;
}

static void doPrecharge(Precharge_Type_t type, uint32_t commandNumber)
{
    PrechargeState = 0; // The last step that was done, also for an error before the first one
#ifdef ENABLE_PRECHARGE_DISCHARGE
    const Precharge_Discharge_Return_t rc = precharge(type);
#else
    const Precharge_Discharge_Return_t rc = PCDC_DONE;
#endif

    if (rc == PCDC_DONE) {
        DEBUG_PRINT("Precharge done\n");
        finishedCommandNumber = commandNumber;
        fsmSendEvent(&fsmHandle, EV_Precharge_Finished, portMAX_DELAY);
    } else if (rc == PCDC_ERROR) {
        // Open the contactors and report before next discharge
        openAllContactors();
        fsmSendEvent(&fsmHandle, EV_PrechargeDischarge_Fail, portMAX_DELAY);
        sendDTC_FATAL_PrechargeFailed((uint32_t)PrechargeState + 1);
        DEBUG_PRINT("Precharge Error\n");
        PrechargeState = 6;
        sendCAN_PrechargeState();
        dischargeOrFault();
    }
}

/**
 * @brief Task to control precharge and discharge
 */
void pcdcTask(void *pvParameter)
{
    if (pcdcInit() != HAL_OK) {
        Error_Handler();
    }

    while (1)
    {
        uint32_t command = pendingCommand;
        pendingCommand = 0;
        uint32_t newCommand;
        if (xTaskNotifyWait(0, UINT32_MAX, &newCommand, command ? 0 : portMAX_DELAY) == pdTRUE) {
            command = newCommand;
        }
        const uint32_t commandNumber = command >> PCDC_COMMAND_NUMBER_SHIFT;

        if (command & (1U << STOP_NOTIFICATION)) {
            if (isAnyContactorCommandedClosed()) {
                dischargeOrFault();
            }
        } else if (command & (1U << DISCHARGE_NOTIFICATION)) {
            if (dischargeOrFault()) {
                fsmSendEvent(&fsmHandle, EV_Discharge_Finished, portMAX_DELAY);
            }
        } else if (command & (1U << PRECHARGE_NOTIFICATION_MOTOR_CONTROLLERS)) {
            doPrecharge(PC_MotorControllers, commandNumber);
        } else if (command & (1U << PRECHARGE_NOTIFICATION_CHARGER)) {
            doPrecharge(PC_Charger, commandNumber);
        } else {
            ERROR_PRINT("Unkown notification received 0x%lX\n", command);
        }
    }
}
