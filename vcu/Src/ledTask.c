/**
  *****************************************************************************
  * @file    ledTask.c
  * @author  Richard Matthews
  * @brief   Module to control LEDs on dashboard
  * @details Contains the ledTask function, which is the entry to the task
  * controlling the dashboard LEDs. This task communicates with the mainTask to
  * blink the LEDs when changing HV/EM state, and turning the LEDs on when HV
  * or EM enabled
  *
  *****************************************************************************
  */
#include "bsp.h"
// #include "mainTaskEntry.h"
#include "canReceive.h"

#include "FreeRTOS.h"
#include "task.h"
#include "debug.h"
#include "drive_by_wire.h"

#define DEFAULT_LED_BLINK_PERIOD_MS 500
#define ERROR_LED_BLINK_PERIOD_MS 100

/**
 * @brief Task function for led task
 * @details LedTask function, which is the entry to the task controlling the
 * dashboard LEDs. This task communicates with the mainTask to blink the LEDs
 * when changing HV/EM state, and turning the LEDs on when HV or EM enabled
 */
void ledTask(void *pvParameters)
{
    bool already_errored = false;
    uint32_t blink_period = pdMS_TO_TICKS(DEFAULT_LED_BLINK_PERIOD_MS);
    TickType_t xLastWakeTime = xTaskGetTickCount();
    // No LED self test here: the board lights every dash LED by itself at power up (U10 lamp check)

    while (1)
    {
        switch(fsmGetState(&VCUFsmHandle))
        {
            case STATE_HV_Disable:
                if (pendingHvResponse())
                {
                    HAL_GPIO_TogglePin(HV_LED_GPIO_Port, HV_LED_Pin);
                }
                else
                {
                    HV_LED_OFF;
                }
                EM_LED_OFF;
                break;

            case STATE_HV_Enable:
                EM_LED_OFF;
                HV_LED_ON;
                break;

            case STATE_EM_Enable:
                HV_LED_ON;
                EM_LED_ON;
                break;

            case STATE_Failure_Fatal:
                if (!already_errored)
                {
                    HV_LED_ON;
                    EM_LED_OFF;
                    blink_period = pdMS_TO_TICKS(ERROR_LED_BLINK_PERIOD_MS);
                    already_errored = true;
                }

                HAL_GPIO_TogglePin(EM_LED_GPIO_Port, HV_LED_Pin);
                HAL_GPIO_TogglePin(EM_LED_GPIO_Port, EM_LED_Pin);
                break;

            default:
                break;
        }

        vTaskDelayUntil(&xLastWakeTime, blink_period);
    }
}
