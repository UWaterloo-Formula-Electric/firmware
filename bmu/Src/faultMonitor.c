/**
 *****************************************************************************
 * @file    faultMonitor.c
 * @author  Richard Matthews
 * @brief   Module monitoring status of IL
 * @details Contains fault monitor task which monitors the status of the
 * interlock loop (IL) and reports an error when it breaks. Also contains
 * functions for getting the status of various points along the IL.
 ******************************************************************************
 */

#include "faultMonitor.h"

#include "FreeRTOS.h"
#include "bmu_can.h"
#include "bmu_dtc.h"
#include "bsp.h"
#include "coilMonitor.h"
#include "contactorControl.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "ilCheck.h"
#include "imdDriver.h"
#include "task.h"
#include "tssi.h"
#include "watchdog.h"

// Task has the battery task's priority, else it would miss short breaks of the loop
#define FAULT_MEASURE_TASK_PERIOD 1
#define FAULT_TASK_WATCHDOG_MS 200
#define BRB_EVENT_SEND_TIMEOUT_MS 50
#define FAULT_TASK_ID 6
#define IL_STATUS_SEND_PERIOD_MS 100

// How long the state machine and the PCDC task get to open the contactors after a fault
#define FAULT_HANDLING_TIMEOUT_MS 500

#define ENABLE_IL_CHECKS

// #define CLEAR_FAULTS() (BMU_checkFailed = NO_FAULTS)
// #define LATCH_FAULT(fault) (BMU_checkFailed = fault)
// #define UNLATCH_FAULT(fault) (BMU_checkFailed = NO_FAULTS)

// When charging, some IL checks should be ignored since we are not plugged into vehicle harness
bool skip_il = false;

// IL A
bool getBOTS_Status() {
    if (CHARGE_CART_MODE) {
        return true;
    }
    return (HAL_GPIO_ReadPin(BOTS_SENSE_GPIO_Port, BOTS_SENSE_Pin) == GPIO_PIN_SET);
}

// IL B
// ACC interlock, out on BMU_TO_ACC_IL and back on ACC_TO_BMU_IL
bool getACC_Status() {
    return (HAL_GPIO_ReadPin(ACC_SENSE_GPIO_Port, ACC_SENSE_Pin) == GPIO_PIN_SET);
}

// IL C
bool getBSPD_Status() {
    if (CHARGE_CART_MODE) {
        return true;
    }
    return (HAL_GPIO_ReadPin(BSPD_SENSE_GPIO_Port, BSPD_SENSE_Pin) == GPIO_PIN_SET);
}

// IL D
bool getHVD_Status() {
    return (HAL_GPIO_ReadPin(HVD_SENSE_GPIO_Port, HVD_SENSE_Pin) == GPIO_PIN_SET);
}

// IL E
bool getAMS_Status() {
    return (HAL_GPIO_ReadPin(AMS_SENSE_GPIO_Port, AMS_SENSE_Pin) == GPIO_PIN_SET);
}

// IL F
// This will only read if the IMD has faulted, if the buttons have not been pressed it will return true
bool getIMD_Status() {
    return (HAL_GPIO_ReadPin(IMD_SENSE_GPIO_Port, IMD_SENSE_Pin) == GPIO_PIN_SET);
}

// IL G
// The first loop point after the IMD latch. The charge cart harness jumpers IL F to IL G in place of the cockpit
// BRB, so on the cart this reads low when the IMD latch is open
bool getCBRB_Status() {
    return (HAL_GPIO_ReadPin(COCKPIT_BRB_SENSE_GPIO_Port, COCKPIT_BRB_SENSE_Pin) == GPIO_PIN_SET || skip_il);
}

// IL H
// The charge cart wires TSMS through its breakout (J3), so this is a real point there too
bool getTSMS_Status() {
    return (HAL_GPIO_ReadPin(TSMS_SENSE_GPIO_Port, TSMS_SENSE_Pin) == GPIO_PIN_SET || skip_il);
}

// IL_I
// power going to contactors
bool getHwCheck_Status() {
    return (HAL_GPIO_ReadPin(HW_CHECK_SENSE_GPIO_Port, HW_CHECK_SENSE_Pin) == GPIO_PIN_SET);
}

// In faultMonitorBits_e order
static const char *const IL_POINT_NAMES[] = {"BOTS", "ACC", "BSPD", "HVD", "AMS", "IMD", "CBRB", "TSMS", "HW"};
#define NUM_IL_POINTS (sizeof(IL_POINT_NAMES) / sizeof(IL_POINT_NAMES[0]))
// The fewest ms between two "IL pins" prints, so a chattering pin can't fill the print queue
#define IL_PINS_PRINT_MIN_PERIOD_MS 500

#define IL_PIN_BIT(port, pin, bit) ((HAL_GPIO_ReadPin((port), (pin)) == GPIO_PIN_SET) ? (1u << (bit)) : 0u)

uint16_t getIlRawPins(void) {
    return IL_PIN_BIT(BOTS_SENSE_GPIO_Port, BOTS_SENSE_Pin, BOTS_FAILED_BIT)
         | IL_PIN_BIT(ACC_SENSE_GPIO_Port, ACC_SENSE_Pin, ACC_FAILED_BIT)
         | IL_PIN_BIT(BSPD_SENSE_GPIO_Port, BSPD_SENSE_Pin, BSPD_FAILED_BIT)
         | IL_PIN_BIT(HVD_SENSE_GPIO_Port, HVD_SENSE_Pin, HVD_FAILED_BIT)
         | IL_PIN_BIT(AMS_SENSE_GPIO_Port, AMS_SENSE_Pin, AMS_FAILED_BIT)
         | IL_PIN_BIT(IMD_SENSE_GPIO_Port, IMD_SENSE_Pin, IMD_FAILED_BIT)
         | IL_PIN_BIT(COCKPIT_BRB_SENSE_GPIO_Port, COCKPIT_BRB_SENSE_Pin, CBRB_FAILED_BIT)
         | IL_PIN_BIT(TSMS_SENSE_GPIO_Port, TSMS_SENSE_Pin, TSMS_FAILED_BIT)
         | IL_PIN_BIT(HW_CHECK_SENSE_GPIO_Port, HW_CHECK_SENSE_Pin, HW_CHECK_FAILED_BIT);
}

void formatIlRawPins(uint16_t pins, char *buf, size_t len) {
    size_t used = 0;

    if (len == 0) {
        return;
    }
    buf[0] = '\0';
    for (size_t i = 0; i < NUM_IL_POINTS && used < len; i++) {
        int written = snprintf(buf + used, len - used, "%s%s %u", i ? " " : "", IL_POINT_NAMES[i],
                               (unsigned)((pins >> i) & 1u));
        if (written < 0) {
            break;
        }
        used += (size_t)written;
    }
}

static uint16_t getIlCheckedPins(void) {
    return ((uint16_t)getBOTS_Status() << BOTS_FAILED_BIT)
         | ((uint16_t)getACC_Status() << ACC_FAILED_BIT)
         | ((uint16_t)getBSPD_Status() << BSPD_FAILED_BIT)
         | ((uint16_t)getHVD_Status() << HVD_FAILED_BIT)
         | ((uint16_t)getAMS_Status() << AMS_FAILED_BIT)
         | ((uint16_t)getIMD_Status() << IMD_FAILED_BIT)
         | ((uint16_t)getCBRB_Status() << CBRB_FAILED_BIT)
         | ((uint16_t)getTSMS_Status() << TSMS_FAILED_BIT)
         | ((uint16_t)getHwCheck_Status() << HW_CHECK_FAILED_BIT);
}

static bool imdWasLowRecently(void) {
    static bool everLow = false;
    static TickType_t lastLowTick = 0;

    if (!getIMD_Status()) {
        everLow = true;
        lastLowTick = xTaskGetTickCount();
    }
    return everLow && xTaskGetTickCount() - lastLowTick <= pdMS_TO_TICKS(IL_IMD_LOOKBACK_MS);
}

static bool isInitialized = false;
void faultMonitorSendStatusTask(void *pvParameters) {
    TickType_t xLastWakeTime = xTaskGetTickCount();
    BMU_checkFailed = NO_FAULTS;
    
    while (1) {
        BMU_InterlockInitialized = isInitialized;
        sendCAN_BMU_Interlock_Loop_Status();
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(IL_STATUS_SEND_PERIOD_MS));
        // DEBUG_PRINT("BOTS: %d, ACC: %d, BSPD: %d, HVD: %d, AMS: %d, IMD: %d, CBRB: %d, TSMS: %d, HW_CHECK: %d\n",
        //             getBOTS_Status(), getACC_Status(), getBSPD_Status(), getHVD_Status(),
        //             getAMS_Status(), getIMD_Status(), getCBRB_Status(), getTSMS_Status(),
        //             getHwCheck_Status());
        BMU_checkFailed = NO_FAULTS;
        if (getBOTS_Status() == false) {
            // DEBUG_PRINT("FIM: BOTS\n");
            BMU_checkFailed = BOTS_FAILED;
            continue;
        }

        if (getACC_Status() == false) {
            // DEBUG_PRINT("FIM: ACC\n");
            BMU_checkFailed = ACC_FAILED;
            continue;
        }

        if (getBSPD_Status() == false) {
            // DEBUG_PRINT("FIM: BSPD\n");
            BMU_checkFailed = BSPD_FAILED;
            continue;
        }

        if (getHVD_Status() == false) {
            // DEBUG_PRINT("FIM: HVD\n");
            BMU_checkFailed = HVD_FAILED;
            continue;
        }

        if (getAMS_Status() == false) {
            // DEBUG_PRINT("FIM: AMS\n");
            BMU_checkFailed = AMS_FAILED;
            continue;
        }

        if (getIMD_Status() == false) {
            // DEBUG_PRINT("FIM: IMD\n");
            BMU_checkFailed = IMD_FAILED;
            continue;
        }

        if (getCBRB_Status() == false) {
            // DEBUG_PRINT("FIM: CBRB\n");
            BMU_checkFailed = CBRB_FAILED;
            continue;
        }

        if (getTSMS_Status() == false) {
            // DEBUG_PRINT("FIM: TSMS\n");
            BMU_checkFailed = TSMS_FAILED;
            continue;
        }

        if (getHwCheck_Status() == false) {
            // DEBUG_PRINT("FIM: HW_CHECK\n");
            BMU_checkFailed = HW_CHECK_FAILED;
            continue;
        }

        // DEBUG_PRINT("FIM: PASSED\n");
    }
}

static void handleIlFault(int point) {
    // Broken IL already cut coil power, therefore no need to wait for zero current
    // If it closes again the contactors should not
    latchContactorsOpen();
    openAllContactors();

    if (point == IMD_FAILED_BIT) {
        imdReportFault(IMD_FAULTS_UNKNOWN);
        ERROR_PRINT("Fault Monitor: IMD latch opened!\n");
        return;
    }

    reportHvFault();
    if (point == AMS_FAILED_BIT && isAmsRelayLatchedOpen()) {
        return;
    }
    if (point == AMS_FAILED_BIT) {
        tssiSetFault();
        sendDTC_FATAL_AMS_Failure();
    }
    ERROR_PRINT("Fault Monitor: %s opened!\n", IL_POINT_NAMES[point]);
}

static void checkFaultWasHandled(void) {
    static TickType_t lastEventTick = 0;
    uint32_t latchedForMs = 0;

    if (!areContactorsLatchedOpen(&latchedForMs) || latchedForMs < FAULT_HANDLING_TIMEOUT_MS) {
        return;
    }
    if (isAnyContactorCommandedClosed()) {
        openAllContactors();
        ERROR_PRINT("Fault Monitor: contactors still closed %lu ms after a fault, opened them\n",
                    (unsigned long)latchedForMs);
    }
    if (fsmGetState(&fsmHandle) != STATE_Failure_Fatal
        && xTaskGetTickCount() - lastEventTick >= pdMS_TO_TICKS(FAULT_HANDLING_TIMEOUT_MS)) {
        lastEventTick = xTaskGetTickCount();
        reportHvFault();
    }
}

/**
 * Task to continuously monitor the IL.
 */
void faultMonitorTask(void *pvParameters) {
#ifdef ENABLE_IL_CHECKS

    DEBUG_PRINT("Fault Monitor: IL Started.\n");
    if (CHARGE_CART_MODE) {
        DEBUG_PRINT("Fault Monitor: CHARGE_CART_MODE is 1, not checking BOTS, BSPD\r\n");
    }

    if (getBOTS_Status() == false) {
        DEBUG_PRINT("Fault Monitor: BOTS is down!\r\n");
        DEBUG_PRINT("Fault Monitor: -- help --\r\n");
        DEBUG_PRINT("Fault Monitor: This is BOTS_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: Check BOTS is flipped towards pedal.\r\n");
    }

    while (getBOTS_Status() == false) {
        vTaskDelay(10);
    }

    DEBUG_PRINT("Fault Monitor: BOTS OK.\n");

    if (getACC_Status() == false) {
        DEBUG_PRINT("Fault Monitor: ACC interlock is down!\r\n");
        DEBUG_PRINT("Fault Monitor: -- help --\r\n");
        DEBUG_PRINT("Fault Monitor: This is ACC_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: Check the accumulator connectors are pushed all the way in.\r\n");
    }

    while (getACC_Status() == false) {
        vTaskDelay(10);
    }

    DEBUG_PRINT("Fault Monitor: ACC OK.\n");

    /* BSPD Status */
    if (getBSPD_Status() == false) {
        DEBUG_PRINT("Fault Monitor: BSPD is down!\r\n");
        DEBUG_PRINT("Fault Monitor: Waiting for BSPD OK.\r\n");
        DEBUG_PRINT("Fault Monitor: This is BSPD_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: -- help --\r\n");
        DEBUG_PRINT("Fault Monitor: Make sure reset buttons are pressed\r\n");
    }

    while (getBSPD_Status() == false) {
        vTaskDelay(10);
    }


    DEBUG_PRINT("Fault Monitor: BSPD OK.\n");

    /* HVD Status */
    if (getHVD_Status() == false) {
        DEBUG_PRINT("Fault Monitor: HVD is down!\r\n");
        DEBUG_PRINT("Fault Monitor: Waiting for HVD OK.\r\n");
        DEBUG_PRINT("Fault Monitor: This is HVD_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: -- help --\r\n");
        DEBUG_PRINT("Fault Monitor: Things to check:\r\n");
        DEBUG_PRINT("Fault Monitor:  * HVD is plugged in.\r\n");
    }

    while (getHVD_Status() == false) {
        vTaskDelay(10);
    }

    DEBUG_PRINT("Fault Monitor: HVD OK.\n");

    // Battery task closes AMS relay once it has a good reading of every cell and thermistor
    if (getAMS_Status() == false) {
        DEBUG_PRINT("Fault Monitor: AMS is down!\r\n");
        DEBUG_PRINT("Fault Monitor: This is AMS_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: -- help --\r\n");
        DEBUG_PRINT("Fault Monitor: Things to check:\r\n");
        DEBUG_PRINT("Fault Monitor: * Cell voltages and temps\r\n");
        DEBUG_PRINT("Fault Monitor: * AMS reset button was pressed, after the BMU had read all of those\r\n");
    }

    while (getAMS_Status() == false) {
        vTaskDelay(10);
    }

    DEBUG_PRINT("Fault Monitor: AMS OK.\n");

    if (getIMD_Status() == false) {
        DEBUG_PRINT("Fault Monitor: IMD is down!\r\n");
        DEBUG_PRINT("Fault Monitor: This is IMD_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: -- help --\r\n");
        DEBUG_PRINT("Fault Monitor: IMD is returning a fault!.\r\n");
        DEBUG_PRINT("Fault Monitor: Things to check:\n");
        DEBUG_PRINT("Fault Monitor: * isolation \r\n");
        DEBUG_PRINT("Fault Monitor: * all IMD connections are secure\r\n");
    }

    while (getIMD_Status() == false) {
        vTaskDelay(10);
    }

    DEBUG_PRINT("Fault Monitor: IMD OK.\n");

    // There is no sense at output of IMD, only checks if IMD has faulted
    // if IMD has not faulted but reset button was not pressed this can return false
    // even if CBRB is not pressed in
    if (getCBRB_Status() == false) {
        DEBUG_PRINT("Fault Monitor: CBRB is down!\r\n");
        DEBUG_PRINT("Fault Monitor: This is CBRB_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: Things to check:\n");
        DEBUG_PRINT("Fault Monitor: * CBRB is not pressed in\r\n");
        DEBUG_PRINT("Fault Monitor: * IMD reset button was pressed\r\n");
        if (CHARGE_CART_MODE) {
            DEBUG_PRINT("Fault Monitor: * Charge cart: IMD latch LED is on, IL F-G jumper is in the cart harness\r\n");
        }
    }

    while (getCBRB_Status() == false) {
        vTaskDelay(10);
    }


    DEBUG_PRINT("Fault Monitor: CBRB OK.\n");

    if (getTSMS_Status() == false) {
        DEBUG_PRINT("Fault Monitor: TSMS is down!\r\n");
        DEBUG_PRINT("Fault Monitor: This is TSMS_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: Things to check:\n");
        DEBUG_PRINT("Fault Monitor: * TSMS is switched on\r\n");
    }

    while (getTSMS_Status() == false) {
        vTaskDelay(10);
    }


    DEBUG_PRINT("Fault Monitor: TSMS OK.\n");

    if (getHwCheck_Status() == false) {
        DEBUG_PRINT("Fault Monitor: HW check is down!\r\n");
        DEBUG_PRINT("Fault Monitor: This is TSMS_SENSE in the 2027 BMU schematic.\r\n");
        DEBUG_PRINT("Fault Monitor: This is power going to contactors\r\n");
    }

    while (getHwCheck_Status() == false) {
        vTaskDelay(10);
    }


    DEBUG_PRINT("Fault Monitor: HW check ok\r\n");

    // State machine only takes the event once its self check is done
    while (fsmGetState(&fsmHandle) == STATE_Self_Check) {
        vTaskDelay(10);
    }
    fsmSendEvent(&fsmHandle, EV_FaultMonitorReady, portMAX_DELAY);
    isInitialized = true;

    while (fsmGetState(&fsmHandle) == STATE_Wait_System_Up) {
        vTaskDelay(10);
    }

    if (registerTaskToWatch(FAULT_TASK_ID, pdMS_TO_TICKS(FAULT_TASK_WATCHDOG_MS), false, NULL) != HAL_OK) {
        ERROR_PRINT("Fault Monitor: Failed to register fault monitor task with watchdog!\n");
        Error_Handler();
    }

    IlState_t ilState = IL_STATE_INIT;
    TickType_t xLastWakeTime = xTaskGetTickCount();
    TickType_t lastDipPrintTick = 0;
    uint16_t lastPrintedIlPins = 0xffff; // Not a valid pin set, so the first pass prints them
    TickType_t lastIlPinsPrintTick = 0;

    while (1) {
        watchdogTaskCheckIn(FAULT_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(FAULT_MEASURE_TASK_PERIOD));

        taskENTER_CRITICAL();
        const TickType_t now = xTaskGetTickCount();
        const uint16_t pins = getIlCheckedPins();
        taskEXIT_CRITICAL();

        checkFaultWasHandled();

        if (CHARGE_CART_MODE) {
            // BOTS and BSPD read OK here no matter what, so log the raw pins whenever they change. The log then
            // shows which loop point drops, e.g. when a contactor closes
            uint16_t ilPins = getIlRawPins();
            if (ilPins != lastPrintedIlPins &&
                (lastPrintedIlPins == 0xffff || now - lastIlPinsPrintTick >= pdMS_TO_TICKS(IL_PINS_PRINT_MIN_PERIOD_MS))) {
                char pinsText[80];
                formatIlRawPins(ilPins, pinsText, sizeof(pinsText));
                ERROR_PRINT("IL pins: %s\n", pinsText);
                lastPrintedIlPins = ilPins;
                lastIlPinsPrintTick = now;
            }
        }

        const IlInputs_t inputs = {
            .nowMs = now * portTICK_PERIOD_MS,
            .pins = pins,
            .msSinceContactorSwitched = msSinceContactorSwitched(),
            .coilsPowered = areClosedCoilsPowered(),
            .imdWasLow = imdWasLowRecently(),
            .hasCockpitBrb = !CHARGE_CART_MODE,
        };
        int point = 0;
        switch (ilCheck(&ilState, &inputs, &point)) {
            case IL_FAULT:
                handleIlFault(point);
                break;
            case IL_BRB_PRESSED:
                openAllContactors();
                if (fsmSendEventUrgent(&fsmHandle, EV_Cockpit_BRB_Pressed, BRB_EVENT_SEND_TIMEOUT_MS) != HAL_OK) {
                    reportHvFault();
                }
                ERROR_PRINT("Fault Monitor: Cockpit BRB pressed!\n");
                break;
            case IL_BRB_RELEASED:
                DEBUG_PRINT("Fault Monitor: Cockpit BRB released!\n");
                fsmSendEvent(&fsmHandle, EV_Cockpit_BRB_Unpressed, portMAX_DELAY);
                break;
            case IL_DIPPED:
                coilPowerDipped();
                if (now - lastDipPrintTick >= pdMS_TO_TICKS(IL_PINS_PRINT_MIN_PERIOD_MS)) {
                    lastDipPrintTick = now;
                    ERROR_PRINT("Fault Monitor: %s dipped low for a moment, ignored\n", IL_POINT_NAMES[point]);
                }
                break;
            default:
                break;
        }
    }

#else

    fsmSendEvent(&fsmHandle, EV_FaultMonitorReady, portMAX_DELAY);
    while (1) {
        vTaskDelay(FAULT_MEASURE_TASK_PERIOD);
    }

#endif
}
