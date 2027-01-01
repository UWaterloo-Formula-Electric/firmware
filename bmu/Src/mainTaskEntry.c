/**
  *****************************************************************************
  * @file    mainTaskEntry.c
  * @author  Richard Matthews
  * @brief   Module containing main task, which is the default task for all
  * boards. Blinks the debug LED to indicate the firmware is running and
  * keeps reporting a watchdog reset
  *****************************************************************************
  */

#include "FreeRTOS.h"
#include "task.h"

#include "bmu_can.h"
#include "bmu_dtc.h"
#include "bsp.h"
#include "debug.h"

#define MAIN_TASK_PERIOD 1000

/// 1 if the last reset was the watchdog
extern uint8_t wdReset;

void mainTaskFunction(void const * argument)
{
    DEBUG_PRINT("Starting up!!\n");
    TickType_t xLastWakeTime = xTaskGetTickCount();

    while (1) {
        HAL_GPIO_TogglePin(DEBUG_LED_PORT, DEBUG_LED_PIN);

        if (wdReset) {
            sendDTC_FATAL_WatchdogReset();
            sendDTC_FATAL_AMS_Failure(); // Turns on BMS light on the dash
            HV_Power_State = HV_Power_State_Off;
            sendCAN_BMU_HV_Power_State();
        }

        vTaskDelayUntil(&xLastWakeTime, MAIN_TASK_PERIOD);
    }
}
