#include "cooling.h"

#include <stdbool.h>
#include "FreeRTOS.h"
#include "task.h"
#include "cmsis_os.h"
#include "state_machine.h"
#include "controlStateMachine.h"
#include "FreeRTOS_CLI.h"
#include "debug.h"
#include "pdu_can.h"
#include "watchdog.h"
#include "canReceive.h"
#include "pdu_dtc.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define SCALE_TEMP_PERCENT(temp, max_temp) (((temp) - COOLING_AMBIENT_TEMP_C) / ((max_temp) - COOLING_AMBIENT_TEMP_C))

#define CASCADIA_CM200_DERATING_TEMP_C (45.0f) // Inverter can operate for 30s before derating performance
#define INVERTER_OVERHEAT_CLEAR_MARGIN_C (3.0f) // The overheat warning is armed again this far below the limit
#define EMRAX_228_LC_MAX_TEMP_C (120.0f) 

volatile uint8_t acc_fan_command_override = 0;

extern osThreadId coolingHandle;

// Toggled by the dash cooling button. It can only add cooling: with the motors on, cooling stays on either way
static volatile bool coolingForcedOn = false;

// Called from the CAN receive interrupt. coolingOn() waits between loads, so the cooling task does the switching
void coolingToggleForcedOnISR(void)
{
    BaseType_t higherPriorityTaskWoken = pdFALSE;

    coolingForcedOn = !coolingForcedOn;
    DEBUG_PRINT_ISR("Cooling button: forced %s\n", coolingForcedOn ? "on" : "off");

    vTaskNotifyGiveFromISR(coolingHandle, &higherPriorityTaskWoken);
    portYIELD_FROM_ISR(higherPriorityTaskWoken);
}

void coolingOff(void) {
    DEBUG_PRINT("Turning cooling off\n");
    PUMP_1_DISABLE;
    PUMP_2_DISABLE;
    RADIATOR_1_DISABLE;
    RADIATOR_2_DISABLE;
    ACC_FANS_1_DISABLE;
    ACC_FANS_2_DISABLE;
    ACC_FANS_3_DISABLE;
}

void coolingOn(void) {
    DEBUG_PRINT("Turning cooling on\n");
    PUMP_1_EN;
    PUMP_2_EN;
    vTaskDelay(pdMS_TO_TICKS(10)); // Lessen in-rush current by introducing a delay
    RADIATOR_1_EN;
    RADIATOR_2_EN;
    vTaskDelay(pdMS_TO_TICKS(10));
    ACC_FANS_1_EN;
    ACC_FANS_2_EN;
    ACC_FANS_3_EN;
}

bool inverterOverheated(void)
{
    return INV_Hot_Spot_Temp > CASCADIA_CM200_DERATING_TEMP_C;
}

bool inverterDeratingPower(void)
{
    return INV_Limit_Coolant_Derating;
}

bool motorOverheated(void)
{
    return INV_Motor_Temp > EMRAX_228_LC_MAX_TEMP_C - 20.0f;
}

void coolingTask(void *pvParameters) {
    if (registerTaskToWatch(COOLING_TASK_ID, 2*COOLING_TASK_PERIOD_MS, false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register cooling task with watchdog!\n");
        Error_Handler();
    }

    bool isCoolingEnabled = false;
    coolingOff();

    while(1)
    {
        // Only cool if motor controller on and EM enabled, or if the driver forced it on
        // Should we check if MC is on?
        if (fsmGetState(&mainFsmHandle) == STATE_Motors_On) {
            if (!isCoolingEnabled) {
                isCoolingEnabled = true;
                coolingOn();
            }
            

            /*
             * Each warning is sent once, when its condition appears, and is armed again when the condition has gone.
             * (The overheat warning used to be sent on every other pass for as long as the inverter stayed hot, and
             * the derating warning could stay disarmed for good.)
             */
            static bool sentInvOverheatWarning = false;
            static bool sentInvDeratingWarning = false;

            if (!sentInvOverheatWarning)
            {
                if (inverterOverheated())
                {
                    sentInvOverheatWarning = true;
                    sendDTC_WARNING_PDU_Inverter_Overheat();
                    DEBUG_PRINT("Inverter Overheating!\r\n");
                }
            }
            else if (INV_Hot_Spot_Temp < (CASCADIA_CM200_DERATING_TEMP_C - INVERTER_OVERHEAT_CLEAR_MARGIN_C))
            {
                sentInvOverheatWarning = false;
            }

            if (inverterDeratingPower())
            {
                if (!sentInvDeratingWarning)
                {
                    sentInvDeratingWarning = true;
                    DEBUG_PRINT("Inverter is Derating Power\r\n");
                    sendDTC_WARNING_PDU_Inverter_Derating_Power();
                }
            }
            else
            {
                sentInvDeratingWarning = false;
            }

            if (motorOverheated())
            {
                DEBUG_PRINT("Motor Overheated!\r\n");
                sendDTC_FATAL_PDU_Motor_Overheat();
            }
        }
        else if (coolingForcedOn)
        {
            if (!isCoolingEnabled) {
                isCoolingEnabled = true;
                coolingOn();
            }
        }
        else 
        {
            if (!acc_fan_command_override) {
                if (isCoolingEnabled) {
                    coolingOff();
                    isCoolingEnabled = false;
                }
            }
        }

        watchdogTaskCheckIn(COOLING_TASK_ID);
        // Wakes early when the cooling button is pressed
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(COOLING_TASK_PERIOD_MS));
    }
}