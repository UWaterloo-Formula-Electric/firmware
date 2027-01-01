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
    if (Cooling) {
        fanToggleForcedOnISR();
    }
}

/// How long all the CAN mailboxes have to be stuck before frames are dropped
#define CAR_CAN_STUCK_MS 10

void carCanDropStuckFrames(void)
{
    static uint8_t stuckMs = 0;
    const bool isStuck = HAL_CAN_GetTxMailboxesFreeLevel(&CAN_HANDLE) == 0
                         && (CAN_HANDLE.Instance->ESR & CAN_ESR_EPVF) != 0;
    stuckMs = isStuck ? stuckMs + 1 : 0;
    if (stuckMs >= CAR_CAN_STUCK_MS) {
        stuckMs = 0;
        HAL_CAN_AbortTxRequest(&CAN_HANDLE, CAN_TX_MAILBOX0 | CAN_TX_MAILBOX1 | CAN_TX_MAILBOX2);
    }
}

// PDU_Channel_Diag isn't addressed to the BMU, so the generated filters drop it. Accept only this exact ID, as the other
// messages sent to the same address are PDU logging that the BMU doesn't need
#define PDU_CHANNEL_DIAG_ID 0x8620C03U
#define PDU_CHANNEL_DIAG_FILTER_BANK 4 // The generated filters use banks 0 to 3

HAL_StatusTypeDef canAcceptPduChannelDiag(void)
{
    const uint32_t id = (PDU_CHANNEL_DIAG_ID << 3) | CAN_ID_EXT; // The filter registers hold the ID from bit 3
    const uint32_t mask = (0x1FFFFFFFU << 3) | CAN_ID_EXT;       // Every ID bit has to match
    CAN_FilterTypeDef filter = {
        .FilterIdHigh = id >> 16,
        .FilterIdLow = id & 0xFFFF,
        .FilterMaskIdHigh = mask >> 16,
        .FilterMaskIdLow = mask & 0xFFFF,
        .FilterFIFOAssignment = CAN_FILTER_FIFO0,
        .FilterBank = PDU_CHANNEL_DIAG_FILTER_BANK,
        .FilterMode = CAN_FILTERMODE_IDMASK,
        .FilterScale = CAN_FILTERSCALE_32BIT,
        .FilterActivation = CAN_FILTER_ENABLE,
        .SlaveStartFilterBank = 0, // Same as the generated filters
    };
    return HAL_CAN_ConfigFilter(&CAN_HANDLE, &filter);
}

void CAN_Msg_PDU_Channel_Diag_Callback()
{
    fanPduChannelsReceivedISR((uint32_t)PDU_Channel_On_Mask);
}

/**
 * @brief Board sent fatal DTC
 */
void DTC_Fatal_Callback(BoardIDs board)
{
    reportHvFault();
    if (xPortIsInsideInterrupt()) {
        DEBUG_PRINT_ISR("Fatal DTC from board %lu\n", (uint32_t)board);
    } else {
        DEBUG_PRINT("Fatal DTC from board %lu\n", (uint32_t)board);
    }
}

uint32_t lastChargeCartHeartbeat = 0;
bool sentChargeStartEvent = false;

void CAN_Msg_ChargeCart_Heartbeat_Callback()
{
    if (!sentChargeStartEvent && fsmGetState(&fsmHandle) == STATE_HV_Disable) {
        sentChargeStartEvent = (fsmSendEventISR(&fsmHandle, EV_Enter_Charge_Mode) == HAL_OK);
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

/// IVT sends each result several times a second
#define IVT_RESULT_MAX_AGE_MS 500

bool ivtResultIsStale(IvtResult_t which)
{
    IvtResultRecord_t result;
    ivtGetResult(which, &result);
    return result.frames > 0 && xTaskGetTickCount() - result.lastTick > pdMS_TO_TICKS(IVT_RESULT_MAX_AGE_MS);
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