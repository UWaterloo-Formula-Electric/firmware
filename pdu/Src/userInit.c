#include "FreeRTOS.h"
#include "task.h"

#include "bsp.h"
#include "debug.h"
#include "controlStateMachine.h"
#include "userCan.h"
#include "controlStateMachine_mock.h"
#include "bootSafety.h"

// The task has already written over memory that isn't its own, so stop here until the watchdog resets us
void vApplicationStackOverflowHook( TaskHandle_t xTask,
                                    signed char *pcTaskName )
{
    bootSafetySaveCrash(CRASH_STACK_OVERFLOW);
    __disable_irq();
    while (1) {
    }
}


// This is declared with weak linkage in all Cube main.c files, and called
// before freeRTOS initializes and starts up
void userInit()
{
    // Every load off and the start-up hold in place before anything else can ask for a load
    loadChannelsInit();

    /* Should be the first thing initialized, otherwise print will fail */
    if (debugInit() != HAL_OK) {
        Error_Handler();
    }

    if (mainControlInit() != HAL_OK) {
        ERROR_PRINT("Failed to init state machine!\n");
        Error_Handler();
    }

    if (canInit(&CAN_HANDLE) != HAL_OK) {
      Error_Handler();
    }

    if (mockStateMachineInit() != HAL_OK) {
        ERROR_PRINT("Failed to init state machines!\n");
        Error_Handler();
    }
    uartStartReceiving(&DEBUG_UART_HANDLE);
}

