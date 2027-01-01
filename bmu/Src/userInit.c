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
#include "contactorControl.h"
#include "debug.h"
#include "userCan.h"
#include "canHeartbeat.h"
#include "canReceive.h"
#include "controlStateMachine_mock.h"
#include "controlStateMachine.h"
#include "batteries.h"
#include "state_of_charge.h"
#include "tssi.h"
#include "watchdog.h"

#if IS_BOARD_F7
#include "imdDriver.h"
#include "linDriver.h"
#endif

extern uint8_t wdReset;

void vApplicationStackOverflowHook( TaskHandle_t xTask,
                                    signed char *pcTaskName )
{
    taskDISABLE_INTERRUPTS();
    DC_DC_OFF;
    CONT_POS_OPEN;
    CONT_NEG_OPEN;
    PCDC_DC;
    HAL_GPIO_WritePin(ERROR_LED_PORT, ERROR_LED_PIN, GPIO_PIN_SET);
    printf("Stack overflow for task %s\n", pcTaskName);
    while (1) {}
}

static void handleWatchdogBoot(void)
{
    char resetCause[100];
    formatResetCause(resetCause, sizeof(resetCause));
    printf("%s", resetCause);

    if (wdReset) {
        latchContactorsOpen();
        amsRelayLatchOpen();
        tssiSetFault();
        printf("The watchdog reset the BMU. HV stays off until GLV is power cycled\n");
    }
}

// This is declared with weak linkage in all Cube main.c files, and called
// before freeRTOS initializes and starts up
void userInit()
{
    tssiInit();

    if (debugInit() != HAL_OK) {
        Error_Handler();
    }

    if (uartStartReceiving(&DEBUG_UART_HANDLE) != HAL_OK)
    {
        Error_Handler();
    }

    handleWatchdogBoot();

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

    if (CHARGE_CART_MODE) {
        // No PDU, VCU or DCU on the charge cart to send heartbeats
        disableHeartbeat();
        printf("Charge cart mode: heartbeat checks off\n");
    }

    printf("Finished user init\n");

    watchdogRefresh();
}

