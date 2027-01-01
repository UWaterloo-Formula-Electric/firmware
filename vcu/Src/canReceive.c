/**
 *******************************************************************************
 * @file    canReceive.c
 * @author	Richard
 * @date    Dec 2024
 * @brief   Contains CAN callback functions and functions to obtain CAN signals.
 *          Receives IMD and AMS Faults for IMD and AMS fault lights
 *
 ******************************************************************************
 */
#include "canReceive.h"

#include "userCan.h"
#include "bsp.h"
#include "debug.h"

#include "drive_by_wire.h"
#include "motorController.h"

#include "vcu_F7_can.h"
#include "vcu_F7_dtc.h"

#include "FreeRTOS.h"
#include "task.h"
#include "cmsis_os.h"

#include "endurance_mode.h"
#include "traction_control.h"

/*
 * External Board Statuses:
 * Variables for keeping track of external board statuses that get updated by
 * Can messages
 */
volatile bool motorControllersStatus = false;
volatile bool inverterLockoutDisabled = false;
volatile uint8_t inverterVSMState;
// When the last MC_Internal_States arrived, see isInverterResponding
static volatile TickType_t lastInverterMsgTick = 0;

/*
 * Functions to get external board status
 */
bool getHvEnableState()
{
    return HV_Power_State == HV_Power_State_On;
}

bool isLockoutDisabled()
{
    return inverterLockoutDisabled;
}

void resetMCLockout()
{
    inverterLockoutDisabled = false;
}

/*
 * If the inverter stops sending, its last speed, voltage and state stay in memory and still look valid.
 * @ret False if no MC_Internal_States has arrived in the last INVERTER_MSG_TIMEOUT_MS
 */
bool isInverterResponding(void)
{
    // Read before the current tick: a message landing in between would otherwise make the age wrap to a huge number
    TickType_t lastMsg = lastInverterMsgTick;
    return (xTaskGetTickCount() - lastMsg) <= pdMS_TO_TICKS(INVERTER_MSG_TIMEOUT_MS);
}

// How long ago the last MC_Internal_States arrived
// @ret False if none has arrived since boot
bool getInverterMsgAgeMs(uint32_t *ageOut)
{
    TickType_t lastMsg = lastInverterMsgTick;
    *ageOut = (xTaskGetTickCount() - lastMsg) * portTICK_PERIOD_MS;
    return lastMsg != 0;
}

uint8_t getInverterVSMState()
{
    return inverterVSMState;
}

extern osThreadId driveByWireHandle;


void CAN_Msg_PDU_ChannelStatus_Callback()
{
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    // Go by what the message says about the inverter, not by the fact that a message arrived: a PDU_ChannelStatus
    // that repeats the same inverter state (another channel changed, or a repeat) must not be taken as "MCs off"
    bool inverterOn = (StatusPowerInverter == StatusPowerInverter_CHANNEL_ON);

    if (!motorControllersStatus && inverterOn) {
        xTaskNotifyFromISR( driveByWireHandle,
                            (1<<NTFY_MCs_ON),
                            eSetBits,
                            &xHigherPriorityTaskWoken );
        motorControllersStatus = true;
    } else if (motorControllersStatus && !inverterOn) {
        // Only send a notification if MCs turned off if MCs were already ON
        xTaskNotifyFromISR( driveByWireHandle,
                            (1<<NTFY_MCs_OFF),
                            eSetBits,
                            &xHigherPriorityTaskWoken );
        motorControllersStatus = false;
    }

    portYIELD_FROM_ISR( xHigherPriorityTaskWoken );
}

void DTC_Fatal_Callback(BoardIDs board)
{
    // Runs in the CAN interrupt for a received DTC, but in whichever context failed when called by Error_Handler
    if (xPortIsInsideInterrupt()) {
        DEBUG_PRINT_ISR("DTC Received from board %lu\n", (uint32_t)board);
        fsmSendEventUrgentISR(&VCUFsmHandle, EV_Fatal);
    } else {
        // Send before printing, so a full print queue can't delay it. Never wait for space in the error path
        fsmSendEventUrgent(&VCUFsmHandle, EV_Fatal, 0);
        DEBUG_PRINT("Fatal error on board %lu\n", (uint32_t)board);
    }
}

/**
 * Precharge state CAN message callback.
 * Toggles the HV led when precharging
 */
void CAN_Msg_PrechargeState_Callback() {
    DEBUG_PRINT_ISR("Received precharge state %u\n", (uint8_t)PrechargeState);
    if (PrechargeState < 5){
        setPendingHvResponse();
    }
}
/**
 * BMU Power state CAN message callback.
 * Signals to the main task the HV power state has changed
 */
void CAN_Msg_BMU_HV_Power_State_Callback() {
    DEBUG_PRINT_ISR("Receive hv power state\n");
    receivedHvResponse();
    if (HV_Power_State != HV_Power_State_On) {
        fsmSendEventISR(&VCUFsmHandle, EV_Hv_Disable);
        resetMCLockout();
    } else {
        fsmSendEventISR(&VCUFsmHandle, EV_CAN_Receive_HV);
    }
}

void CAN_Msg_BMU_DTC_Callback(int DTC_CODE, int DTC_Severity, int DTC_Data) {
    switch (DTC_CODE) {
        case WARNING_CONTACTOR_OPEN_IMPENDING:
            fsmSendEventISR(&VCUFsmHandle, EV_Hv_Disable);
            break;
        case FATAL_IMD_Failure:
            ERROR_PRINT_ISR("Got IMD failure\n");
            IMD_FAIL_LED_ON
            break;
        case FATAL_AMS_Failure: // Only turn on when tssi goes red
            ERROR_PRINT_ISR("Got AMS failure\n");
            AMS_FAIL_LED_ON
            break;
        default:
            // Do nothing, other events handled by fatal callback
            break;
    }
}


void CAN_Msg_UartOverCanConfig_Callback()
{
    isUartOverCanEnabled = UartOverCanConfigSignal & 0x1;
}


void CAN_Msg_TractionControlConfig_Callback()
{
	// This is pretty terrible and should be wrapped in function calls or like have changed names
	tc_kP = TC_kP;
	tc_kI = TC_kI;
	tc_kD = TC_kD;
	desired_slip = TC_desiredSlipPercent;
	DEBUG_PRINT_ISR("tc_kP is %f\n", tc_kP);
}

void CAN_Msg_MC_Internal_States_Callback() // 100 hz
{
    lastInverterMsgTick = xTaskGetTickCountFromISR();
    inverterLockoutDisabled = INV_Inverter_Enable_Lockout == 0;
    inverterVSMState = INV_VSM_State;
} 

void CAN_Msg_MC_Read_Write_Param_Response_Callback()
{
    sendLockoutReleaseToMC();
}

void CAN_Msg_MC_Current_Info_Callback(void)
{
    const float instPowerKw = (INV_DC_Bus_Current * INV_DC_Bus_Voltage) * W_TO_KW;
    if (instPowerKw > INV_Peak_Tractive_Power_kW)
    {
        INV_Peak_Tractive_Power_kW = instPowerKw;
    }
}

/**
 * Get current HV power state, updated from BMU CAN messages
 */
bool getHVState()
{
    return HV_Power_State;
}
