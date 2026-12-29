#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"
#include "pdu_can.h"
#include "pdu_dtc.h"
#include "state_machine.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "boardTypes.h"
#include "canReceive.h"
#include "cooling.h"

void CAN_Msg_UartOverCanConfig_Callback() {
    isUartOverCanEnabled = UartOverCanConfigSignal & 0x4;
}

void CAN_Msg_VCU_EM_Power_State_Request_Callback() {
    if (EM_Power_State_Request == EM_Power_State_Request_On) {
        fsmSendEventISR(&mainFsmHandle, EV_EM_Enable);
    } else {
        fsmSendEventISR(&mainFsmHandle, EV_EM_Disable);
    }
}

// The DCDC only runs while HV is on, so its fans (stage 1 and 2 share one channel) follow HV
void CAN_Msg_BMU_HV_Power_State_Callback() {
    if (HV_Power_State == HV_Power_State_On) {
        DCDC_FANS_EN;
    } else {
        DCDC_FANS_DISABLE;
    }
}

// Sent once per press of any VCU button that uses this message, with only that button's signal set
void CAN_Msg_VCU_buttonEvents_Callback() {
    if (Cooling) {
        coolingToggleForcedOnISR();
    }
}

/*
 * Called from the CAN receive interrupt when another board sends a fatal DTC, and from handleError() in whatever
 * task hit the error (common/Src/generalErrorHandler.c), so it has to work in both contexts.
 */
void DTC_Fatal_Callback(BoardIDs board) {
    if (xPortIsInsideInterrupt()) {
        DEBUG_PRINT_ISR("DTC Receieved from board %lu \n", board);
        fsmSendEventUrgentISR(&mainFsmHandle, EV_HV_CriticalFailure);
    } else {
        DEBUG_PRINT("Fatal error on board %lu \n", (uint32_t)board);
        fsmSendEventUrgent(&mainFsmHandle, EV_HV_CriticalFailure, 0 /* never block in the error path */);
    }
}

volatile uint8_t resetting = 0U;
static volatile uint64_t inverterFaultCode = 0U;
void CAN_Msg_MC_Fault_Codes_Callback() // 100 hz
{
    // Each bit represents a fault
    // Combine them to be sent over DTCs
    inverterFaultCode = (INV_Post_Fault_Hi << 48) | (INV_Post_Fault_Lo << 32) | (INV_Run_Fault_Hi << 16) | INV_Run_Fault_Lo;
    if (inverterFaultCode && !resetting)
    {
        // Only wait for the state machine if it really got the event: with a full event queue the flag used to be
        // left set with nothing coming to clear it, and no inverter fault was acted on again until a power cycle
        if (fsmSendEventUrgentISR(&mainFsmHandle, EV_Cycle_MC) == HAL_OK)
        {
            resetting = 1;
        }
    }
}

uint64_t inverterFaultCodeGet(void)
{
    // 64 bits are two words on this MCU: without this the CAN interrupt could change it between the two reads
    taskENTER_CRITICAL();
    uint64_t faultCode = inverterFaultCode;
    taskEXIT_CRITICAL();
    return faultCode;
}

void inverterFaultRearm(void)
{
    resetting = 0U;
}
