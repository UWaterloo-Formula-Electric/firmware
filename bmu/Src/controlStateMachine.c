/**
  *****************************************************************************
  * @file    controlStateMachine.c
  * @author  Richard Matthews
  * @brief   State machine controlling BMU's high level logic
  * @details State machine logic, including transition array, and transition
  * function. See confluence for more details
  ******************************************************************************
  */

#include "controlStateMachine.h"
#include "stm32f7xx_hal.h"
#include "stdbool.h"
#include "FreeRTOS.h"
#include "task.h"
#include "cmsis_os.h"
#include "debug.h"
#include "state_machine.h"
#include "bmu_dtc.h"
#include "bmu_can.h"
#include "prechargeDischarge.h"
#include "contactorControl.h"
#include "bsp.h"
#include "watchdog.h"
#include "batteries.h"
#include "chargerControl.h"

extern osThreadId BatteryTaskHandle;

#define PRECHARGE_MIN_LV_VOLTS 10.5f

const char *const BMU_states_string[] = {
    "Self check",
    "Wait System Up",
    "HV Disable",
    "HV Enable",
    "Precharge",
    "Discharge",
    "Charging",
    "Failure fatal",
    "Failure CBRB Disabled",
    "Failure CBRB Enabled",
    "Balancing",
};

FSM_Handle_Struct fsmHandle;

bool gChargeMode;

uint32_t runSelftTests(uint32_t event);
uint32_t startPrecharge(uint32_t event);
uint32_t startDischarge(uint32_t event);
uint32_t dischargeFinished(uint32_t event);
uint32_t prechargeFinished(uint32_t event);
uint32_t controlDoNothing(uint32_t event);
uint32_t DefaultTransition(uint32_t event);
uint32_t handleFault(uint32_t event);
uint32_t stopPrecharge(uint32_t event);
uint32_t enterChargeMode(uint32_t event);
uint32_t startCharge(uint32_t event);
uint32_t stopCharge(uint32_t event);
uint32_t chargeDone(uint32_t event);
uint32_t systemUpCheck(uint32_t event);
uint32_t systemNotReady(uint32_t event);
uint32_t cockpitBRBPressed(uint32_t event);
uint32_t cockpitBRBReleased(uint32_t event);
uint32_t startBalance(uint32_t event);
uint32_t balanceStopRequest(uint32_t event);
uint32_t balanceStopped(uint32_t event);
uint32_t balanceDone(uint32_t event);

Transition_t transitions[] = {
    { STATE_Failure_Fatal, EV_ANY, &controlDoNothing },

    { STATE_Self_Check, EV_Init, &runSelftTests },
    { STATE_Wait_System_Up, EV_IMD_Ready, &systemUpCheck },
    { STATE_Wait_System_Up, EV_FaultMonitorReady, &systemUpCheck },
    { STATE_Wait_System_Up, EV_HV_Fault, &handleFault },
    { STATE_Wait_System_Up, EV_ANY, &systemNotReady },

    //Balance
    { STATE_HV_Disable, EV_Balance_Start, &startBalance }, // A request was made via the CLI to start cell balancing
    { STATE_Balancing,  EV_Balance_Stop, &balanceStopRequest }, //A request was made via the CLI to request stop. Once the battery task exits the balancing loop it will send an EV_Notification_Stop
    { STATE_Balancing,  EV_Notification_Stop, &balanceStopped }, // Cell balancing was stopped and battery task is back to normal
    { STATE_Balancing, EV_Notification_Done, &balanceDone }, // Cell balancing is done and battery task is back to normal

    // Charge
    { STATE_HV_Disable, EV_Enter_Charge_Mode, &enterChargeMode },
    { STATE_HV_Enable, EV_Charge_Start, &startCharge },
    { STATE_Charging, EV_Notification_Stop, &stopCharge },
    { STATE_Charging, EV_Notification_Done, &chargeDone },
    // Must be after the charging and balancing rows. The battery task ended a session that was already left
    { STATE_ANY, EV_Notification_Stop, &controlDoNothing },
    { STATE_ANY, EV_Notification_Done, &controlDoNothing },

    // PCDC
    { STATE_HV_Disable, EV_HV_Toggle, &startPrecharge },
    { STATE_Precharge, EV_Precharge_Finished, &prechargeFinished },
    { STATE_HV_Enable, EV_HV_Toggle, &startDischarge },
    { STATE_Precharge, EV_HV_Toggle, &stopPrecharge },
    { STATE_Discharge, EV_Discharge_Finished, &dischargeFinished },
    { STATE_Discharge, EV_HV_Toggle, &controlDoNothing},
    { STATE_Failure_CBRB_Enabled, EV_Discharge_Finished, &dischargeFinished },
    { STATE_Failure_CBRB_Disabled, EV_Discharge_Finished, &dischargeFinished },
    // Finished just as something else stopped it
    { STATE_ANY, EV_Precharge_Finished, &controlDoNothing },
    { STATE_ANY, EV_Discharge_Finished, &controlDoNothing },

    // When not hv disabled, ignore charge mode message
    { STATE_ANY, EV_Enter_Charge_Mode, &controlDoNothing },

	// Cockpit BRB pressed/unpressed
	{ STATE_ANY, EV_Cockpit_BRB_Pressed, &cockpitBRBPressed },
	{ STATE_Failure_CBRB_Disabled, EV_Cockpit_BRB_Unpressed, &cockpitBRBReleased},
	{ STATE_Failure_CBRB_Enabled, EV_Cockpit_BRB_Unpressed, &startPrecharge},

    { STATE_ANY, EV_HV_Fault, &handleFault},
    { STATE_ANY, EV_PrechargeDischarge_Fail, &handleFault },
    { STATE_ANY, EV_Charge_Error, &handleFault },
    { STATE_ANY, EV_ANY, &DefaultTransition}
};

HAL_StatusTypeDef controlInit()
{
    FSM_Init_Struct init;

    init.maxStateNum = STATE_ANY;
    init.maxEventNum = EV_ANY;
    init.sizeofEventEnumType = sizeof(BMU_Events_t);
    init.ST_ANY = STATE_ANY;
    init.EV_ANY = EV_ANY;
    init.transitions = transitions;
    init.transitionTableLength = TRANS_COUNT(transitions);
    init.eventQueueLength = 16;
    init.watchdogTaskId = 1;

    const BMU_States_t startState = areContactorsLatchedOpen(NULL) ? STATE_Failure_Fatal : STATE_Self_Check;
    if (fsmInit(startState, &init, &fsmHandle) != HAL_OK) {
        ERROR_PRINT("Control fsm init Failed\n");  //Failed to init control fsm
        return HAL_ERROR;
    }

    if (registerTaskToWatch(FSM_TASK_ID, 100, true, &fsmHandle) != HAL_OK) {
        return HAL_ERROR;
    }

    DEBUG_PRINT("Init control fsm\n");
    return HAL_OK;
}

/**
 * Task to manage the state machine.
 */
void controlTask(void *pvParameters)
{
    // Pre send EV_INIT to kick off self tests
    startControl();

    if (canStart(&CAN_HANDLE) != HAL_OK) {
        Error_Handler();
    }

    fsmTaskFunction(&fsmHandle);

    for(;;); // Shouldn't reach here
}

HAL_StatusTypeDef startControl()
{
    return fsmSendEvent(&fsmHandle, EV_Init, portMAX_DELAY /* timeout */); // Force run of self checks
}

/**
 * @brief Take HV down until the BMU resets
 *
 * Latches the contactors open right away. If state machine never gets to it, fault monitor opens them (checkFaultWasHandled)
 */
void reportHvFault(void)
{
    const bool tooEarly = (fsmHandle.eventQueue == NULL); // controlInit starts in the fatal state if they're latched
    const uint32_t state = fsmGetState(&fsmHandle);

    // Nothing closes contactor before system is up (except CLI ig)
    if (tooEarly || (state != STATE_Self_Check && state != STATE_Wait_System_Up && state != STATE_Failure_Fatal)) {
        latchContactorsOpen();
    }
    if (tooEarly) {
        return;
    }

    if (xPortIsInsideInterrupt()) {
        fsmSendEventUrgentISR(&fsmHandle, EV_HV_Fault);
    } else {
        fsmSendEventUrgent(&fsmHandle, EV_HV_Fault, 0);
    }
}

/// Bool to record receiving the event that the IMD is ready
bool imdReady = false;
/// Bool to record recieving the event that the Fault Monitor is ready
bool faultMonitorReady = false;

/**
 * @brief Checks if the system is ready to run
 * Checks components of the IL to make sure the system is ready to run
 * @return @BMU_SystemUpFail
 */
BMU_SystemUpFail isSystemReady()
{
    if (imdReady && faultMonitorReady) {
        return BMU_NO_FAIL;
    } else if (!imdReady) {
        return IMD_FAIL;
    } else if (!faultMonitorReady) {
        return IL_HVIL_FAIL;
    } else {
        return UNKOWN_FAIL;
    }
}

uint32_t systemUpCheck(uint32_t event)
{
    if (event == EV_IMD_Ready) {
        DEBUG_PRINT("IMD Ready\n");
        imdReady = true;
    }

    if (event == EV_FaultMonitorReady) {
        DEBUG_PRINT("Fault monitor ready\n");
        faultMonitorReady = true;
    }

    // Check all ready to start conditions
    if (isSystemReady() == BMU_NO_FAIL) {
        DEBUG_PRINT("System up!\n");
        return STATE_HV_Disable;
    } else {
        return STATE_Wait_System_Up;
    }
}

uint32_t runSelftTests(uint32_t event)
{
    // TODO: Run some tests
    // Example of tests to run:
    // - Check the AMS boards are functioning correctly:
    //   - DIAGN command to test MUX functionality
    //   - CVST, AXST, STATST commands to test digital filters and memory
    //   - ADAXD to check for differences between ADCs
    //   - ADSTAT to ensure VREG and VREGD are within acceptable levels
    //   - ADOL to compare ADCs
    //   - AXOW for an auxillary open wire check

    DEBUG_PRINT("Tests done awaiting system\n");    //Self tests done, wating for system to come up

    // On startup, we aren't in charge mode until otherwise notified
    gChargeMode = false;

    return STATE_Wait_System_Up;
}

uint32_t controlDoNothing(uint32_t event)
{
    return fsmGetState(&fsmHandle);
}

uint32_t DefaultTransition(uint32_t event)
{
    ERROR_PRINT("No trans func - %lu, %lu\n",      //No transition function registered for state %lu, event %lu\n
                fsmGetState(&fsmHandle), event);

    sendDTC_WARNING_BMU_UNKOWN_EVENT_STATE_COMBO(event);
    return fsmGetState(&fsmHandle);
}

uint32_t startPrecharge(uint32_t event)
{
    const float lvVolts = getLvSupplyVolts();
    if (lvVolts > LV_NOT_MEASURED_VOLTS && lvVolts < PRECHARGE_MIN_LV_VOLTS && !HITL_Precharge_Mode) {
        ERROR_PRINT("Not precharging: the BMU's 12V is at %.1f V, needs %.1f V\n", lvVolts, PRECHARGE_MIN_LV_VOLTS);
        sendDTC_WARNING_BMU_LV_Supply_Low((uint32_t)(lvVolts * 1000.0f));
        return STATE_HV_Disable;
    }

    DEBUG_PRINT("starting precharge\n");
    sendPcdcCommand(gChargeMode ? PRECHARGE_NOTIFICATION_CHARGER : PRECHARGE_NOTIFICATION_MOTOR_CONTROLLERS);

    return STATE_Precharge;
}

uint32_t startDischarge(uint32_t event)
{
    DEBUG_PRINT("starting discharge\n");
    DC_DC_OFF;
    sendPcdcCommand(DISCHARGE_NOTIFICATION);
    return STATE_Discharge;
}

uint32_t dischargeFinished(uint32_t event)
{
	
    uint32_t currentState = fsmGetState(&fsmHandle);
    DEBUG_PRINT("discharge finished\n");

    HV_Power_State = HV_Power_State_Off;
    sendCAN_BMU_HV_Power_State();

    DC_DC_OFF;
	if(currentState == STATE_Failure_CBRB_Enabled || currentState == STATE_Failure_CBRB_Disabled)
	{
		return currentState;
	}
    return STATE_HV_Disable;
}

uint32_t prechargeFinished(uint32_t event)
{
    if (!isPrechargeStillWanted()) {
        return STATE_Precharge;
    }
    DEBUG_PRINT("precharge finished\n");

    HV_Power_State = HV_Power_State_On;
    sendCAN_BMU_HV_Power_State();

    // The charge cart has no LV loads for the DC-DC, so leave it off
    if (!CHARGE_CART_MODE) {
        DC_DC_ON;
    }

    return STATE_HV_Enable;
}

/**
 * @brief End a charging or balancing session because HV goes down
 */
static void endBatterySession(uint32_t currentState)
{
    if (currentState == STATE_Charging) {
        // Stop charger right away
        sendChargerCommand(0, 0, false /* stop charging */);
    }
    if (currentState == STATE_Charging || currentState == STATE_Balancing) {
        // rules don't allow balancing with the shutdown loop open (EV.8.3.3)
        xTaskNotify(BatteryTaskHandle, (1<<BATTERY_STOP_NOTIFICATION), eSetBits);
    }
}

uint32_t handleFault(uint32_t event)
{
    uint32_t currentState = fsmGetState(&fsmHandle);

    // Take HV down first. The CAN messages and prints below can wait for a full queue
    DC_DC_OFF;
    switch (currentState) {
        case STATE_Self_Check:
        case STATE_Wait_System_Up:
            openAllContactors();
            break;
        case STATE_HV_Disable:
            latchContactorsOpen();
            openAllContactors();
            break;
        case STATE_Precharge:
            latchContactorsOpen();
            // Open everything now instead of relying on the PCDC task to act on the stop. Precharge
            // current is small, so there's no need to wait for zero current first
            openAllContactors();
            sendPcdcCommand(STOP_NOTIFICATION);
            break;
        case STATE_Discharge:
            latchContactorsOpen(); // The PCDC task is already opening the contactors
            break;
        default:
            latchContactorsOpen();
            sendPcdcCommand(DISCHARGE_NOTIFICATION);
            break;
    }
    endBatterySession(currentState);

    HV_Power_State = HV_Power_State_Off;
    sendCAN_BMU_HV_Power_State();
    sendDTC_FATAL_BMU_ERROR();
    HAL_GPIO_WritePin(ERROR_LED_PORT, ERROR_LED_PIN, GPIO_PIN_SET);
    ERROR_PRINT("HV fault in state %s (event %lu). HV stays off until the BMU resets\n",
                BMU_states_string[currentState], event);

    return STATE_Failure_Fatal;
}

uint32_t stopPrecharge(uint32_t event)
{
    DEBUG_PRINT("Stopping precharge\n");
    sendPcdcCommand(STOP_NOTIFICATION);

    return STATE_HV_Disable;
}

//A start balance command was issued from the CLI
uint32_t startBalance(uint32_t event)
{
    DEBUG_PRINT("Starting cell balancing\n");
    xTaskNotify(BatteryTaskHandle, (1<<BALANCE_START_NOTIFICATION), eSetBits);
    return STATE_Balancing;
}

//A request was made via the CLI to request stop. Once the battery task exits the balancing loop it will send an EV_Notification_Stop
uint32_t balanceStopRequest(uint32_t event)
{
    DEBUG_PRINT("Sent request to stop cell balancing\n");
    xTaskNotify(BatteryTaskHandle, (1<<BATTERY_STOP_NOTIFICATION), eSetBits);

    // Stay in charging state until we receive charge done event
    return STATE_Balancing;
}

// The battery task is out of the balancing loop and back to normal
// Don't call this stopBalance lol, batteries.c has one
uint32_t balanceStopped(uint32_t event)
{
    DEBUG_PRINT("Cell balancing stopped\n");
    return STATE_HV_Disable;
}

uint32_t balanceDone(uint32_t event)
{
    DEBUG_PRINT("Done balancing\n");
    return STATE_HV_Disable;
}

uint32_t enterChargeMode(uint32_t event)
{
    DEBUG_PRINT("Entering charge mode\n");

    // Disable the car heartbeat, as we aren't connected to the car
    disableHeartbeat();

    if (chargerInit() != HAL_OK) {
        ERROR_PRINT("Failed to init charger\n");
    }

    gChargeMode = true;

    return STATE_HV_Disable;
}

uint32_t startCharge(uint32_t event)
{
    if(!gChargeMode){
        DEBUG_PRINT("Not chargemode, now HV_ENABLE");       //Not in charging mode, returning to HV_ENABLE
        return STATE_HV_Enable;
    }
    DEBUG_PRINT("Starting charge\n");
    xTaskNotify(BatteryTaskHandle, (1<<CHARGE_START_NOTIFICATION), eSetBits);

    return STATE_Charging;

}
uint32_t stopCharge(uint32_t event)
{
    DEBUG_PRINT("Stopping charge\n");
    xTaskNotify(BatteryTaskHandle, (1<<BATTERY_STOP_NOTIFICATION), eSetBits);

    // Stay in charging state until we receive charge done event
    return STATE_Charging;
}

uint32_t chargeDone(uint32_t event)
{
    DEBUG_PRINT("Charge done/stopped\n");

    if (fsmGetState(&fsmHandle) == STATE_Charging) {
        return STATE_HV_Enable;
    } else {
        // Shouldn't happen
        ERROR_PRINT("Charg evnt done, no charging\n");        //Got charge done event, but wasn't charging
        return STATE_HV_Disable;
    }
}

uint32_t systemNotReady(uint32_t event)
{
    ERROR_PRINT("Waiting for sys ready\n");      //Still waiting for system to be ready
    sendDTC_WARNING_BMU_SystemNotReady(isSystemReady());

    return STATE_Wait_System_Up;
}

void setChargeMode(bool charge_mode)
{
	gChargeMode = charge_mode;
}

uint32_t cockpitBRBPressed(uint32_t event)
{

    uint32_t currentState = fsmGetState(&fsmHandle);
    uint32_t newState = STATE_Failure_CBRB_Disabled;

    DC_DC_OFF;
    switch (currentState) {
        case STATE_HV_Enable:
            sendPcdcCommand(DISCHARGE_NOTIFICATION);
            newState = STATE_Failure_CBRB_Enabled; // Precharges again once button is released
            break;
        case STATE_Precharge:
            sendPcdcCommand(STOP_NOTIFICATION);
            newState = STATE_Failure_CBRB_Enabled;
            break;
        case STATE_HV_Disable: // Contactors are open already
        case STATE_Discharge:  // The PCDC task is already opening them
            break;
        case STATE_Failure_CBRB_Disabled:
        case STATE_Failure_CBRB_Enabled:
            newState = currentState;
            break;
        default: // Charging or balancing
            sendPcdcCommand(DISCHARGE_NOTIFICATION);
            break;
    }
    endBatterySession(currentState);

    HV_Power_State = HV_Power_State_Off;
    sendCAN_BMU_HV_Power_State();
    DEBUG_PRINT("Cockpit BRB pressed in state %s\n", BMU_states_string[currentState]);

    return newState;
}

uint32_t cockpitBRBReleased(uint32_t event)
{
	return STATE_HV_Disable;
}
