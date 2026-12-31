/**
  *****************************************************************************
  * @file    canReceive.c
  * @author  Richard Matthews
  * @brief   Module containing callback functions for receiving CAN messages
  * @details Receives VCU HV toggle button press, charge cart messages, and
  * DTCs
  *****************************************************************************
  */

#include "canReceive.h"

#include <string.h>

#include "userCan.h"
#include "bsp.h"
#include "debug.h"
#include "boardTypes.h"
#include "batteries.h"
#include "fanControl.h"

#include "controlStateMachine.h"

#include "bmu_can.h"
#include "imdDriver.h"

#include "FreeRTOS.h"
#include "task.h"
#include "cmsis_os.h"

static float Vbus = 0.0f;
static float Vbatt = 0.0f;
static float Ibus = 0.0f;

void CAN_Msg_VCU_buttonEvents_Callback()
{
	DEBUG_PRINT_ISR("VCU Button events\n");
    if (ButtonHVEnabled) {
		DEBUG_PRINT_ISR("HV Toggle button event\n");
        fsmSendEventISR(&fsmHandle, EV_HV_Toggle);
    }
    if(Cooling){
        DEBUG_PRINT_ISR("Fan Toggle\n");
        static bool fanState = false;
        fanState = !fanState;
        setManualFanOverride(fanState);
    }
}

void DTC_Fatal_Callback(BoardIDs board)
{
	DEBUG_PRINT_ISR("DTC Receieved from board %lu \n", board);
    fsmSendEventUrgentISR(&fsmHandle, EV_HV_Fault);
}

uint32_t lastChargeCartHeartbeat = 0;
bool sentChargeStartEvent = false;

void CAN_Msg_ChargeCart_Heartbeat_Callback()
{
    if (!sentChargeStartEvent) {
        if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
            fsmSendEventISR(&fsmHandle, EV_Enter_Charge_Mode);
            sentChargeStartEvent = true;
        }
    }
    lastChargeCartHeartbeat = xTaskGetTickCount();
}

void CAN_Msg_ChargeCart_ButtonEvents_Callback()
{
    if (ButtonChargeStart) {
        fsmSendEventISR(&fsmHandle, EV_Charge_Start);
    }
    if (ButtonChargeStop) {
        fsmSendEventISR(&fsmHandle, EV_Notification_Stop);
    }
    if (ButtonHVEnabled) {
        fsmSendEventISR(&fsmHandle, EV_HV_Toggle);
    }
}

void CAN_Msg_UartOverCanConfig_Callback()
{
	isUartOverCanEnabled = UartOverCanConfigSignal & 0x2;	
}

// The last frame of each IVT result, for the ivtStatus CLI command. The generated IVT_Result_state and IVT_MsgCount
// are shared by every IVT frame, so each callback copies them straight after its own frame set them
static volatile IvtResultRecord_t ivtResults[IVT_RESULT_COUNT];

static void recordIvtResult(IvtResult_t which, float value)
{
    volatile IvtResultRecord_t *record = &ivtResults[which];
    record->value = value;
    record->state = (uint8_t)IVT_Result_state;
    record->msgCount = (uint8_t)IVT_MsgCount;
    record->lastTick = xTaskGetTickCountFromISR();
    record->frames++;
}

void ivtGetResult(IvtResult_t which, IvtResultRecord_t *out)
{
    if (which >= IVT_RESULT_COUNT) {
        memset(out, 0, sizeof(*out));
        return;
    }
    // The CAN callbacks write these from the receive interrupt
    taskENTER_CRITICAL();
    out->value = ivtResults[which].value;
    out->state = ivtResults[which].state;
    out->msgCount = ivtResults[which].msgCount;
    out->lastTick = ivtResults[which].lastTick;
    out->frames = ivtResults[which].frames;
    taskEXIT_CRITICAL();
}

void CAN_Msg_IVT_Result_U1_Callback()
{
    recordIvtResult(IVT_RESULT_U1, IVT_U1);
    Vbus = IVT_U1;
    publishBusVoltage(&Vbus);
}

void CAN_Msg_IVT_Result_U2_Callback()
{
    recordIvtResult(IVT_RESULT_U2, IVT_U2);
    Vbatt = IVT_U2;
    publishBattVoltage(&Vbatt);
}

void CAN_Msg_IVT_Result_U3_Callback()
{
    recordIvtResult(IVT_RESULT_U3, IVT_U3);
}

void CAN_Msg_IVT_Result_T_Callback()
{
    recordIvtResult(IVT_RESULT_T, IVT_T);
}

// As of 2026-04-29, it was discovered that the IVT shunt is reverse,
// So IVT_I is negative when running the car (or precharge)
void CAN_Msg_IVT_Result_I_Callback()
{
    recordIvtResult(IVT_RESULT_I, IVT_I);
    Ibus = -1 * IVT_I;
    publishBusCurrent(&Ibus);
}

void CAN_Msg_IMD_Info_General_Callback()
{
    static ImdData_s ImdData = {};
    ImdData.isoRes = IMD_R_iso_corrected;
    ImdData.isoStatus = IMD_R_iso_status;
    ImdData.measurementCounter = IMD_R_Measurement_Counter;
    ImdData.faults = IMD_Faults;
    ImdData.deviceStatus = IMD_Device_activity;
    updateImdData(&ImdData);
}

void CAN_Msg_IMD_Response_Callback()
{
    uint8_t responseIndex = IMD_Response_Index;
    // Snapshot index and data together so a reader can't mix bytes from two responses
    imdStoreResponse(responseIndex, IMD_Response_Data1, IMD_Response_Data2);
    DEBUG_PRINT_ISR("Received IMD Response with index: 0x%x\n", responseIndex);
}