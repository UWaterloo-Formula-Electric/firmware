/**
  *****************************************************************************
  * @file    userInit.c
  * @author  Richard Matthews
  * @brief   Initialization before RTOS starts
  * @details Contains the userInit function, which is called before the RTOS
  * starts to allow the user to initialize modules or other things that must be
  * done before the RTOS starts
  ******************************************************************************
  */

#include "FreeRTOS.h"
#include "task.h"

#include "bsp.h"
#include "debug.h"
#include "userCan.h"
#include "canHeartbeat.h"
#include "canReceive.h"
#include "controlStateMachine_mock.h"
#include "controlStateMachine.h"
#include "batteries.h"
#include "state_of_charge.h"

#if IS_BOARD_F7
#include "imdDriver.h"
#include "linDriver.h"
#endif

void vApplicationStackOverflowHook( TaskHandle_t xTask,
                                    signed char *pcTaskName )
{
    HAL_GPIO_WritePin(ERROR_LED_PORT, ERROR_LED_PIN, GPIO_PIN_SET);
    printf("Stack overflow for task %s\n", pcTaskName);
}

void initTSSI()
{
    TSSI_GREEN_ON;
    TSSI_RED_OFF;
}


// This is declared with weak linkage in all Cube main.c files, and called
// before freeRTOS initializes and starts up
void userInit()
{
    /* Should be the first thing initialized, otherwise print will fail */
    if (debugInit() != HAL_OK) {
        Error_Handler();
    }

    if (uartStartReceiving(&DEBUG_UART_HANDLE) != HAL_OK)
    {
        Error_Handler();
    }

    if (canInit(&CAN_HANDLE) != HAL_OK) {
        Error_Handler();
    }

    if (canAcceptPduChannelDiag() != HAL_OK) {
        Error_Handler();
    }
    if (initBusVoltagesAndCurrentQueues() != HAL_OK) {
        Error_Handler();
    }
 
    if (stateMachineMockInit() != HAL_OK) {
       Error_Handler();
    }

    if (controlInit() != HAL_OK) {
        Error_Handler();
    }

    if (initPackVoltageQueues() != HAL_OK) {
        Error_Handler();
    }
    
    if (initSOC() != HAL_OK) {
        Error_Handler();
    }

#if IS_BOARD_F7
    if (linInit() != HAL_OK) {
        Error_Handler();
    }
#endif

    initTSSI();

    if (CHARGE_CART_MODE) {
        // No PDU, VCU or DCU on the charge cart to send heartbeats
        disableHeartbeat();
        printf("Charge cart mode: heartbeat checks off\n");
    }

    printf("Finished user init\n");
}

