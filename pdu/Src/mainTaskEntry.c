#include "FreeRTOS.h"
#include "task.h"

#include "bsp.h"
#include "debug.h"
#include "bootSafety.h"
#include "lvMeasure.h"

#define MAIN_TASK_PERIOD 1000

void mainTaskFunction(void const * argument)
{
    TickType_t xLastWakeTime = xTaskGetTickCount();
    DEBUG_PRINT("Starting up!!\n");
    while (1) {
        HAL_GPIO_TogglePin(DEBUG_BLUE_LED_PORT, DEBUG_BLUE_LED_PIN);

        // Reports about the last reset (watchdog, crash, crystal) and start-up errors, once CAN is running
        bootSafetyService();

        // Backup: if the power supervisor task never got going, do not leave the car dark for ever
        lvStartupBackupRelease();

        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(MAIN_TASK_PERIOD));
    }
}
