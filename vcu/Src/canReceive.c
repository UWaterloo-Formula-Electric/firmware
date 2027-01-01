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
static volatile bool motorControllersStatus = false;
static volatile bool inverterLockoutDisabled = false;
static volatile uint8_t inverterVSMState;
// When the last MC_Internal_States arrived, see isInverterResponding
static volatile TickType_t lastInverterMsgTick = 0;
static volatile bool contactorsOpening = false;

#define BMU_STATE_DISAGREE_MSGS 3
static volatile bool hvStateFaked = false;

/*
 * Functions to get external board status
 */
bool getHvEnableState()
{
    return HV_Power_State == HV_Power_State_On && !contactorsOpening;
}

bool isInverterPowered(void)
{
    return motorControllersStatus;
}

bool isLockoutDisabled()
{
    return inverterLockoutDisabled;
}

void resetInverterStatus(void)
{
    inverterLockoutDisabled = false;
    inverterVSMState = 0;
    lastInverterMsgTick = 0;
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
// @ret False if none has arrived since the inverter was last turned on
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
        motorControllersStatus = true;
        xTaskNotifyFromISR( driveByWireHandle,
                            (1<<NTFY_MCs_ON),
                            eSetBits,
                            &xHigherPriorityTaskWoken );
    } else if (motorControllersStatus && !inverterOn) {
        // Only send a notification if MCs turned off if MCs were already ON
        motorControllersStatus = false;
        resetInverterStatus();
        xTaskNotifyFromISR( driveByWireHandle,
                            (1<<NTFY_MCs_OFF),
                            eSetBits,
                            &xHigherPriorityTaskWoken );
    }

    portYIELD_FROM_ISR( xHigherPriorityTaskWoken );
}

void DTC_Fatal_Callback(BoardIDs board)
{
    blockTorque();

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
        contactorsOpening = false;
        setPendingHvResponse();
    }
}

static void handleHvPowerStateISR(void)
{
    receivedHvResponse();
    if (HV_Power_State != HV_Power_State_On) {
        contactorsOpening = false;
        blockTorque();
        fsmSendEventISR(&VCUFsmHandle, EV_Hv_Disable);
    } else if (!contactorsOpening) {    // Else it's the old state, a new HV on only comes after a precharge
        fsmSendEventISR(&VCUFsmHandle, EV_CAN_Receive_HV);
    }
}

/**
 * BMU Power state CAN message callback.
 * Signals to the main task the HV power state has changed
 */
void CAN_Msg_BMU_HV_Power_State_Callback() {
    DEBUG_PRINT_ISR("Receive hv power state\n");
    handleHvPowerStateISR();
}

void CAN_Msg_BMU_batteryStatusHV_Callback(void)
{
    static uint8_t disagreeCount = 0;
    const bool hvOn = getHvEnableState();
    const bool disagrees = hvOn ? (StateBMS == StateBMS_Self_Check || StateBMS == StateBMS_Wait_System_Up
                                   || StateBMS == StateBMS_HV_Disable || StateBMS == StateBMS_Precharge)
                                : (StateBMS == StateBMS_HV_Enable);

    if (!disagrees || hvStateFaked) {
        disagreeCount = 0;
        return;
    }
    if (++disagreeCount < BMU_STATE_DISAGREE_MSGS) {
        return;
    }

    disagreeCount = 0;
    ERROR_PRINT_ISR("BMU says HV is %s, going by that\n", hvOn ? "off" : "on");
    contactorsOpening = false;
    HV_Power_State = hvOn ? HV_Power_State_Off : HV_Power_State_On;
    handleHvPowerStateISR();
}

void fakeHvState(bool on)
{
    hvStateFaked = true;
    contactorsOpening = false;
    HV_Power_State = on ? HV_Power_State_On : HV_Power_State_Off;
    receivedHvResponse();
    if (!on) {
        blockTorque();
    }
    fsmSendEvent(&VCUFsmHandle, on ? EV_CAN_Receive_HV : EV_Hv_Disable, portMAX_DELAY);
}

void fakeInverterPower(bool on)
{
    motorControllersStatus = on;
    if (!on) {
        resetInverterStatus();
    }
    xTaskNotify(driveByWireHandle, on ? (1<<NTFY_MCs_ON) : (1<<NTFY_MCs_OFF), eSetBits);
}

void CAN_Msg_BMU_DTC_Callback(int DTC_CODE, int DTC_Severity, int DTC_Data) {
    switch (DTC_CODE) {
        case WARNING_CONTACTOR_OPEN_IMPENDING:
            contactorsOpening = true;
            blockTorque();
            receivedHvResponse();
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
	DEBUG_PRINT_ISR("TC config updated\n");
}

void CAN_Msg_MC_Internal_States_Callback() // 50 hz
{
    lastInverterMsgTick = xTaskGetTickCountFromISR();
    inverterLockoutDisabled = INV_Inverter_Enable_Lockout == 0;
    inverterVSMState = INV_VSM_State;
} 

void CAN_Msg_MC_Read_Write_Param_Response_Callback(void)
{
    DEBUG_PRINT_ISR("Inverter parameter %u: %d%s\n", (unsigned int)INV_Parameter_Response_Addr,
                    (int)INV_Parameter_Response_Data, INV_Parameter_Response_Write_OK ? ", written" : "");
}

void CAN_Msg_MC_Current_Info_Callback(void)
{
    const float instPowerKw = (INV_DC_Bus_Current * INV_DC_Bus_Voltage) * W_TO_KW;
    if (instPowerKw > INV_Peak_Tractive_Power_kW)
    {
        INV_Peak_Tractive_Power_kW = instPowerKw;
    }
}
