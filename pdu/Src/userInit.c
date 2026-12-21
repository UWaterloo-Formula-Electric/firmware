#include "FreeRTOS.h"
#include "task.h"

#include "bsp.h"
#include "debug.h"
#include "controlStateMachine.h"
#include "userCan.h"
#include "controlStateMachine_mock.h"
#include "bootSafety.h"

/*
 * A task ran off the end of its stack, so the memory next to it is already corrupt. This used to print and carry on
 * (and the print itself blocks inside the context switch). Now the task name is stored for the next boot and the
 * board is left to the watchdog: every load drops, the PDU restarts and reports it (see bootSafety.h).
 */
void vApplicationStackOverflowHook( TaskHandle_t xTask,
                                    signed char *pcTaskName )
{
    (void)xTask;
    bootSafetyStackOverflow((const char *)pcTaskName);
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

