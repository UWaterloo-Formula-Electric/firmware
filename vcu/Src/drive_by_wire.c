/**
 *******************************************************************************
 * @file    drive_by_wire.c
 * @author	Richard
 * @date    Dec 2024
 * @brief   VCU's state machine, logic to go to EM, and starting the motor controller
 *
 ******************************************************************************
 */

#include "drive_by_wire.h"
#include "stm32f7xx_hal.h"
#include "drive_by_wire_mock.h"
#include "bsp.h"
#include "stdbool.h"
#include "FreeRTOS.h"
#include "task.h"
#include "cmsis_os.h"
#include "debug.h"
#include "state_machine.h"
#include "timers.h"
#include "vcu_F7_dtc.h"
#include "vcu_F7_can.h"
#include "canReceive.h"
#include "brakeAndThrottle.h"
#include "calibration.h"
#include "watchdog.h"
#include "motorController.h"
#include "endurance_mode.h"
#include "traction_control.h"

#define DRIVE_BY_WIRE_TASK_ID 1
#define FSM_EVENT_QUEUE_LENGTH 16

/*********************************************************************************************************************/
/*-------------------------------------------------Global variables--------------------------------------------------*/
/*********************************************************************************************************************/

FSM_Handle_Struct VCUFsmHandle;

const char VCU_States_String[][20] = {
    "Self Check",
    "HV Disable",
    "HV Enable",
    "Em Enable",
    "Failure Fatal"
};

extern uint8_t wdReset;

uint32_t runSelfTests(uint32_t event);
uint32_t EM_Enable(uint32_t event);
uint32_t EM_Fault(uint32_t event);
static uint32_t DefaultTransition(uint32_t event);

static HAL_StatusTypeDef MotorStart(uint32_t torqueBlocksAtStart, EM_Enable_Fail_t *failReason);
HAL_StatusTypeDef MotorStop();

#define BUZZER_LENGTH_MS 2000           // EV.10.7.2: 1 to 3 s
#define BUZZER_TIMER_SEND_TIMEOUT_MS 10
#define EM_BUTTON_RATE_LIMIT_MS 1000  // prevents multiple button presses within this duration


// TODO: can definitely be optimized later
static uint32_t sendHvToggle(uint32_t event);
static uint32_t sendHvOffAfterFault(uint32_t event);
static uint32_t handleEmButton(uint32_t event);
static uint32_t processHvState(uint32_t event);
static uint32_t fatalTransition(uint32_t event);
static uint32_t toggleTC(uint32_t event);
static uint32_t toggleEnduranceMode(uint32_t event);
static uint32_t toggleRegenMode(uint32_t event);
static uint32_t toggleCooling(uint32_t event);
static uint32_t ignoreEvent(uint32_t event);
static void clearDriveModes(void);
static void startBuzzer(void);
static void stopBuzzer(void);
static void buzzerTimerCallback(TimerHandle_t timer);
static int sendHVToggleMsg(void);
static int sendEMToggleMsg(void);
static int sendEnduranceToggleMsg(void);
static int sendTCToggleMsg(void);
static int sendCoolingToggleMsg(void);

static TimerHandle_t buzzerSoundTimer;
static bool sentFatalDTC = false;
static volatile bool isPendingHvResponse = false;

Transition_t transitions[] = {
    { STATE_ANY, EV_BTN_Cooling_Toggle, &toggleCooling},
    { STATE_Self_Check, EV_Init, &runSelfTests },
    { STATE_Self_Check, EV_Fatal, &runSelfTests },
    { STATE_Self_Check, EV_ANY, &ignoreEvent },
    { STATE_Failure_Fatal, EV_BTN_HV_Toggle, &sendHvToggle },   // Only to turn HV off
    { STATE_Failure_Fatal, EV_Init, &ignoreEvent },             // If EV_Fatal got in first
    { STATE_Failure_Fatal, EV_ANY, &fatalTransition },

    { STATE_ANY, EV_Hv_Disable, &EM_Fault },
    { STATE_ANY, EV_Brake_Pressure_Fault, &EM_Fault },
    { STATE_ANY, EV_Brake_Position_Fault, &EM_Fault },
    { STATE_ANY, EV_Throttle_Failure, &EM_Fault },
    { STATE_ANY, EV_Fatal, &EM_Fault },
    { STATE_ANY, EV_CAN_Receive_HV, &processHvState},
    { STATE_ANY, EV_Inv_Fault_HV_Off, &sendHvOffAfterFault}, // From InvCommandTask
    { STATE_ANY, EV_BTN_HV_Toggle, &sendHvToggle},
    { STATE_ANY, EV_BTN_EM_Toggle, &handleEmButton},
    { STATE_HV_Enable, EV_EM_Toggle, &EM_Enable },          // EV_EM_Toggle: from the emToggle debug command
    { STATE_EM_Enable, EV_EM_Toggle, &EM_Fault },
    { STATE_HV_Disable, EV_EM_Toggle, &ignoreEvent },
    { STATE_EM_Enable, EV_BTN_TC_Toggle, &toggleTC},        
    { STATE_EM_Enable, EV_BTN_Endurance_Mode_Toggle, &toggleEnduranceMode},    
    { STATE_EM_Enable, EV_BTN_Regen_Toggle, &toggleRegenMode},
    // Only used in EM Enable. Without these a press in any other state would reach DefaultTransition, which is fatal
    { STATE_ANY, EV_BTN_TC_Toggle, &ignoreEvent},
    { STATE_ANY, EV_BTN_Endurance_Mode_Toggle, &ignoreEvent},
    { STATE_ANY, EV_BTN_Regen_Toggle, &ignoreEvent},
    { STATE_ANY, EV_ANY, &DefaultTransition}
};

/*********************************************************************************************************************/
/*-----------------------------------------------------Helpers-------------------------------------------------------*/
/*********************************************************************************************************************/
HAL_StatusTypeDef driveByWireInit()
{
    FSM_Init_Struct init;

    init.maxStateNum = STATE_ANY;
    init.maxEventNum = EV_ANY;
    init.sizeofEventEnumType = sizeof(VCU_Events_t);
    init.ST_ANY = STATE_ANY;
    init.EV_ANY = EV_ANY;
    init.transitions = transitions;
    init.transitionTableLength = TRANS_COUNT(transitions);
    init.eventQueueLength = FSM_EVENT_QUEUE_LENGTH;
    init.watchdogTaskId = DRIVE_BY_WIRE_TASK_ID;
    if (fsmInit(STATE_Self_Check, &init, &VCUFsmHandle) != HAL_OK) {
        ERROR_PRINT("Failed to init drive by wire fsm\n");
        return HAL_ERROR;
    }


    buzzerSoundTimer = xTimerCreate("BuzzerTimer",
                                    pdMS_TO_TICKS(BUZZER_LENGTH_MS),
                                    pdFALSE /* Auto Reload */,
                                    0,
                                    buzzerTimerCallback);

    if (buzzerSoundTimer == NULL)
    {
        ERROR_PRINT("Failed to create buzzer timer!\n");
        Error_Handler();
    }

    if (registerTaskToWatch(DRIVE_BY_WIRE_TASK_ID, pdMS_TO_TICKS(DRIVE_BY_WIRE_WATCHDOG_TIMEOUT_MS),
                            true, &VCUFsmHandle) != HAL_OK)
    {
        return HAL_ERROR;
    }

    DEBUG_PRINT("Init drive by wire\n");
    return HAL_OK;
}

// State machine task
void driveByWireTask(void *pvParameters)
{
    // Pre send EV_INIT to kick off self tests
    startDriveByWire();

    if (canStart(&CAN_HANDLE) != HAL_OK) {
        Error_Handler();
    }

    fsmTaskFunction(&VCUFsmHandle);

    for(;;); // Shouldn't reach here
}

HAL_StatusTypeDef startDriveByWire()
{
    return fsmSendEvent(&VCUFsmHandle, EV_Init, portMAX_DELAY /* timeout */); // Force run of self checks
}

uint32_t runSelfTests(uint32_t event)
{
    // TODO: Run some tests

    // If only this board reset then inverter can still bbe on
    EM_Power_State_Request = EM_Power_State_Request_Off;
    sendCAN_VCU_EM_Power_State_Request();
    
    if (brakeAndThrottleStart() != HAL_OK)
    {
        sendDTC_WARNING_Throttle_Failure(THROTTLE_FAIL_ADC_START);
        return EM_Fault(EV_Throttle_Failure);
    }

    if (event == EV_Fatal) {
        return EM_Fault(event);
    }

    if (wdReset) {
        ERROR_PRINT("The watchdog reset the VCU, staying off until a power cycle\n");
        blockTorque();
        return STATE_Failure_Fatal;
    }

    return getHvEnableState() ? STATE_HV_Enable : STATE_HV_Disable;
}

/*
 * EV.10.6.2 needs HV on and brake held, other stuff is so torque cant come on by itself
 */
static bool checkEmConditions(EM_Enable_Fail_t *failReason)
{
    if (!getHvEnableState()) {
        DEBUG_PRINT("Failed to em enable, not HV enabled\n");
        *failReason = EM_FAIL_HV_NOT_ENABLED;
    } else if (!checkBPSState()) {
        DEBUG_PRINT("Failed to em enable, bps fault\n");
        *failReason = EM_FAIL_BPS_STATE;
    } else if (!(getBrakePressure() > MIN_BRAKE_PRESSURE_PSI)) {
        DEBUG_PRINT("Failed to em enable, brake pressure low (%d)\n", getBrakePressure());
        *failReason = EM_FAIL_LOW_BRAKE_PRESSURE;
    } else if (!isBrakePressed()) {
        DEBUG_PRINT("Failed to em enable, brake is not pressed\n");
        *failReason = EM_FAIL_BRAKE_NOT_PRESSED;
    } else if (!isCalibrationValid()) {
        DEBUG_PRINT("Failed to em enable, throttle not calibrated\n");
        *failReason = EM_FAIL_NOT_CALIBRATED;
    } else if (!throttleIsZero()) {
        DEBUG_PRINT("Failed to em enable, non-zero throttle\n");
        *failReason = EM_FAIL_THROTTLE_NOT_ZERO;
    } else {
        return true;
    }

    return false;
}

uint32_t EM_Enable(uint32_t event)
{
    const uint32_t torqueBlocksAtStart = getTorqueBlockCount();
    EM_Enable_Fail_t failReason;
    bool enabled = false;

    if (checkEmConditions(&failReason)) {
        DEBUG_PRINT("Trans to em enable\n");
        if (MotorStart(torqueBlocksAtStart, &failReason) == HAL_OK) {
            if (checkEmConditions(&failReason)) {
                enabled = allowTorque(torqueBlocksAtStart);
                failReason = EM_FAIL_STOPPED_WHILE_STARTING;
            }
            if (!enabled && MotorStop() != HAL_OK) {
                ERROR_PRINT("Failed to turn the inverter back off\n");
            }
        }
    }

    EM_State = enabled ? EM_State_On : EM_State_Off;
    sendCAN_VCU_EM_State();

    if (!enabled) {
        sendDTC_WARNING_EM_ENABLE_FAILED(failReason);
        return getHvEnableState() ? STATE_HV_Enable : STATE_HV_Disable;
    }

    endurance_mode_EM_callback();
    startBuzzer();
    return STATE_EM_Enable;
}

uint32_t EM_Fault(uint32_t event)
{
    uint32_t newState = STATE_Failure_Fatal;
    const uint32_t currentState = fsmGetState(&VCUFsmHandle);

    blockTorque();
    
    EMFaultEvent = event;
    sendCAN_VCU_EM_Fault();

    switch (event) {
        case EV_Brake_Pressure_Fault:
            {
                sendDTC_FATAL_Brake_Pressure_FAIL();
                DEBUG_PRINT("Brake pressure fault, trans to fatal failure\n");
                newState = STATE_Failure_Fatal;
            }
            break;
        case EV_Brake_Position_Fault:
            {
                sendDTC_FATAL_Brake_Position_FAIL();
                DEBUG_PRINT("Brake position fault, trans to fatal failure\n");
                newState = STATE_Failure_Fatal;
            }
            break;
        case EV_Throttle_Failure:
            {
                DEBUG_PRINT("Throttle read failure, trans to fatal failure\n");
                newState = STATE_Failure_Fatal;
                sendDTC_FATAL_VCU_F7_EV_FATAL(FATAL_REASON_THROTTLE);
            }
            break;
        case EV_Hv_Disable:
            {
                // TODO: decide whether the MC should be on/off when the CBRB is pressed.
                //       might be good for logging if we keep it on. turned off bbelow
                DEBUG_PRINT("HV Disable, trans to HV Disabled\n");
                newState = STATE_HV_Disable;
            }
            break;
        case EV_EM_Toggle:
            {
                DEBUG_PRINT("EM Toggle, trans to EM Disabled\n");
                newState = getHvEnableState() ? STATE_HV_Enable : STATE_HV_Disable;
            }
            break;
        case EV_Fatal:
            {
                DEBUG_PRINT("Received fatal event, trans to fatal failure\n");
                sendDTC_FATAL_VCU_F7_EV_FATAL(FATAL_REASON_FATAL_EVENT);
                newState = STATE_Failure_Fatal;
            }
            break;
        default:
            {
                sendDTC_FATAL_VCU_F7_EM_ENABLED_ERROR();
                DEBUG_PRINT("EM Enabled, unknown event %lu\n", event);
            }
            break;
    }

    if (currentState == STATE_EM_Enable) {
        clearDriveModes();
        stopBuzzer();

        if (MotorStop() != HAL_OK) {
            ERROR_PRINT("Failed to stop motors\n");
            sentFatalDTC = true;
            sendDTC_WARNING_VCU_SM_ERROR(SM_ERROR_MOTOR_STOP_FAILED);
            newState = STATE_Failure_Fatal;
        }

        EM_State = EM_State_Off;
        sendCAN_VCU_EM_State();
    }

    return newState;
}

static uint32_t DefaultTransition(uint32_t event)
{
    blockTorque();
    ERROR_PRINT("No transition function registered for state %lu, event %lu\n",
                fsmGetState(&VCUFsmHandle), event);

    // Reads as state then event in decimal, e.g. 315 is state 3, event 15
    sendDTC_FATAL_VCU_F7_NoTransition(fsmGetState(&VCUFsmHandle) * 100 + event);
    clearDriveModes();
    stopBuzzer();
    if (MotorStop() != HAL_OK) {
        ERROR_PRINT("Failed to stop motors\n");
    }
    return STATE_Failure_Fatal;
}

/*
 * Waits until PDU_ChannelStatus says the inverter is on (or off)
 */
static bool waitForInverterPower(bool on)
{
    const TickType_t startTick = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(MOTOR_CONTROLLER_PDU_PowerOnOff_Timeout_MS);

    while (isInverterPowered() != on) {
        const TickType_t elapsed = xTaskGetTickCount() - startTick;
        if (elapsed >= timeout) {
            return false;
        }
        xTaskNotifyWait(0x00,       /* Don't clear any notification bits on entry. */
                        UINT32_MAX, /* Reset the notification value to 0 on exit. */
                        NULL,
                        timeout - elapsed);
    }

    return true;
}

HAL_StatusTypeDef turnOnMotorController() {
    if (isInverterPowered()) {
        DEBUG_PRINT("MCs are already on\n");
        return HAL_OK;
    }

    // Request PDU to turn on motor controllers
    resetInverterStatus();
    EM_Power_State_Request = EM_Power_State_Request_On;
    sendCAN_VCU_EM_Power_State_Request();

    if (!waitForInverterPower(true)) {
        DEBUG_PRINT("Timed out waiting for mc on\n");
        return HAL_TIMEOUT;
    }

    DEBUG_PRINT("PDU has turned on MCs\n");
    return HAL_OK;
}

HAL_StatusTypeDef turnOffMotorControllers() {
    // Request PDU to turn off motor controllers
    EM_Power_State_Request = EM_Power_State_Request_Off;
    sendCAN_VCU_EM_Power_State_Request();

    if (!waitForInverterPower(false)) {
        DEBUG_PRINT("Timed out waiting for mc off\n");
        return HAL_TIMEOUT;
    }

    DEBUG_PRINT("PDU has turned off MCs\n");
    return HAL_OK;
}

static HAL_StatusTypeDef MotorStart(uint32_t torqueBlocksAtStart, EM_Enable_Fail_t *failReason)
{
    HAL_StatusTypeDef rc;

    DEBUG_PRINT("Starting motors\n");
    watchdogTaskChangeTimeout(DRIVE_BY_WIRE_TASK_ID,
                              pdMS_TO_TICKS(MOTOR_START_TASK_WATCHDOG_TIMEOUT_MS));

    rc = turnOnMotorController();
    if (rc != HAL_OK) {
        *failReason = EM_FAIL_PDU_NO_RESPONSE;
    } else {
        rc = mcInit(torqueBlocksAtStart);
        if (rc != HAL_OK) {
            *failReason = (rc == HAL_TIMEOUT) ? EM_FAIL_INVERTER_LOCKOUT : EM_FAIL_STOPPED_WHILE_STARTING;
        }
    }

    // Also if the PDU didn't answer, it could still turn the inverter on late
    if (rc != HAL_OK && turnOffMotorControllers() != HAL_OK) {
        ERROR_PRINT("Failed to turn the inverter back off\n");
    }

    // Change back timeout, on failure too: EM_Enable stays in HV Enable after a timeout
    // Returning before this used to leave the FSM task on the long timeout, so a hang took 22 s to notice, not 20 ms
    watchdogTaskChangeTimeout(DRIVE_BY_WIRE_TASK_ID,
                              pdMS_TO_TICKS(DRIVE_BY_WIRE_WATCHDOG_TIMEOUT_MS));

    if (rc != HAL_OK) {
        ERROR_PRINT("Failed to start motor controllers\n");
        return rc;
    }

    DEBUG_PRINT("MCs started up\n");
    return HAL_OK;
}

HAL_StatusTypeDef MotorStop()
{
    DEBUG_PRINT("Stopping motors\n");
    blockTorque();
    watchdogTaskChangeTimeout(DRIVE_BY_WIRE_TASK_ID, pdMS_TO_TICKS(2*MOTOR_STOP_TASK_WATCHDOG_TIMEOUT_MS));

    const HAL_StatusTypeDef disableRc = sendDisableMC();
    if (disableRc != HAL_OK) {
        ERROR_PRINT("Failed to shutdown motor controllers\n");
    }
    const HAL_StatusTypeDef powerOffRc = turnOffMotorControllers();

    // Change back timeout, on failure too
    watchdogTaskChangeTimeout(DRIVE_BY_WIRE_TASK_ID,
                              pdMS_TO_TICKS(DRIVE_BY_WIRE_WATCHDOG_TIMEOUT_MS));
    return (disableRc != HAL_OK) ? disableRc : powerOffRc;
}

/*********************  Dash button and HV state handling **********************/
static uint32_t sendHvToggle(uint32_t event)
{
    const VCU_States_t current_state = fsmGetState(&VCUFsmHandle);

    if (current_state == STATE_Failure_Fatal && !getHvEnableState())
    {
        DEBUG_PRINT("HV button ignored, in a fatal state with HV off\n");
        return current_state;
    }

    if (current_state == STATE_EM_Enable)
    {
        blockTorque();
    }

    DEBUG_PRINT("Sending HV Toggle button event\n");
    if (sendHVToggleMsg() != HAL_OK)
    {
        ERROR_PRINT("Failed to send HV Toggle button event!\n");
        Error_Handler();
    }

    return current_state;
}

/*
 * HV off request from InvCommandTask after a throttle or torque request fault (see latchInvCommandFault).
 * There's no dedicated HV off message, so this sends the HV toggle (same as the dash button), and only while HV is
 * still on: checked here, when it is forwarded, because a toggle reaching a BMU that has already discharged would
 * start a precharge
 */
static uint32_t sendHvOffAfterFault(uint32_t event)
{
    const VCU_States_t current_state = fsmGetState(&VCUFsmHandle);

    if ((current_state != STATE_EM_Enable && current_state != STATE_HV_Enable) || !getHvEnableState()) {
        DEBUG_PRINT("Fault HV off: HV already off, not sending HV toggle\n");
        return current_state;
    }

    DEBUG_PRINT("Fault HV off: sending HV Toggle button event\n");
    if (sendHVToggleMsg() != HAL_OK)
    {
        ERROR_PRINT("Failed to send HV Toggle button event!\n");
        Error_Handler();
    }

    return current_state;
}

void setPendingHvResponse(void)
{
    isPendingHvResponse = true;
}
// TODO: probably can be removed
bool pendingHvResponse(void)
{
    return isPendingHvResponse == true;
}

void receivedHvResponse(void)
{
    isPendingHvResponse = false;
}

static uint32_t handleEmButton(uint32_t event)
{
    // TODO: double check if we still need this extra debouncing logic
    static TickType_t lastToggleTime = 0U;

    /*
    temporary check to prevent button from double clicking
    remove after 2024 michigan (the issue is probably the button itself??)
    */
    if (xTaskGetTickCount() - lastToggleTime < pdMS_TO_TICKS(EM_BUTTON_RATE_LIMIT_MS))
    {
        DEBUG_PRINT("Ignoring EM Toggle button event\n");
        return fsmGetState(&VCUFsmHandle);
    }
    lastToggleTime = xTaskGetTickCount();

    const VCU_States_t current_state = fsmGetState(&VCUFsmHandle);

    if (current_state != STATE_HV_Enable && current_state != STATE_EM_Enable)
    {
        DEBUG_PRINT("Cant EM while in state %d\r\n", current_state);

        sendDTC_WARNING_VCU_SM_ERROR(SM_ERROR_EM_PRESSED_HV_OFF);
        return current_state;
    }

    if (current_state == STATE_EM_Enable)
    {
        blockTorque();  // Before the message below, which can wait for a full CAN queue
    }

    // Only for logging, so the button still has to work if this fails
    DEBUG_PRINT("Sending EM Toggle button event\n");
    if (sendEMToggleMsg() != HAL_OK)
    {
        ERROR_PRINT("Failed to send EM Toggle button event!\n");
    }

    return (current_state == STATE_EM_Enable) ? EM_Fault(EV_EM_Toggle) : EM_Enable(EV_EM_Toggle);
}

static uint32_t processHvState(uint32_t event)
{
    const VCU_States_t current_state = fsmGetState(&VCUFsmHandle);

    if (current_state == STATE_HV_Disable && getHvEnableState())
    {
        DEBUG_PRINT("State: HV Enabled\r\n");
        return STATE_HV_Enable;
    }

    return current_state;
}

static uint32_t fatalTransition(uint32_t event)
{
    DEBUG_PRINT("Fatal Event. Entering Fatal State\r\n");
    if (!sentFatalDTC)
    {
        sentFatalDTC = true;
        DEBUG_PRINT("Sending SM Fatal DTC\r\n");
        sendDTC_WARNING_VCU_SM_ERROR(SM_ERROR_EVENT_WHILE_FATAL);
    }
    return STATE_Failure_Fatal;
}

// Every mode starts off at each EM enable. These turn their LEDs off too
static void clearDriveModes(void)
{
    disableRegen();
    disable_TC();
    disable_endurance_mode();
}

static uint32_t toggleTC(uint32_t event)
{
    // The mode is only used by this board, not worth stopping the car over if the message doesn't go out
    if(sendTCToggleMsg() != HAL_OK)
    {
        ERROR_PRINT("Failed to send TC Toggle button event!\n");
    }

    toggle_TC();
    if (is_TC_enabled())
    {
        TC_LED_ON;
        
        DEBUG_PRINT("TC on\n");
    }
    else 
    {
        TC_LED_OFF;
        DEBUG_PRINT("TC off\n");
    }
    return STATE_EM_Enable;
}

static uint32_t toggleEnduranceMode(uint32_t event)
{
    if(sendEnduranceToggleMsg() != HAL_OK)
    {
        ERROR_PRINT("Failed to send EnduranceMode Toggle button event!\n");
    }

    toggle_endurance_mode();
    if (is_endurance_mode_enabled())
    {
        ENDURANCE_LED_ON;
        DEBUG_PRINT("Endurance on\n");
    }
    else 
    {
        ENDURANCE_LED_OFF;
        DEBUG_PRINT("Endurance off\n");
    }
    return STATE_EM_Enable;
}

/**
 * @brief Toggles the regenerative braking mode
 */
static uint32_t toggleRegenMode(uint32_t event)
{
    toggleRegen();
    if (isRegenEnabled()) {
        REGEN_LED_ON;
        DEBUG_PRINT("Regen enabled\n");
    } else {
        REGEN_LED_OFF;
        DEBUG_PRINT("Regen disabled\n");
    }

    return STATE_EM_Enable;
}

/**
 * @brief Tells the BMU and PDU that the cooling button was pressed. They keep track of whether cooling is forced on
 */
static uint32_t toggleCooling(uint32_t event)
{
    // Not worth stopping the car over, the driver can press it again
    if (sendCoolingToggleMsg() != HAL_OK) {
        ERROR_PRINT("Failed to send Cooling Toggle button event!\n");
    }
    return fsmGetState(&VCUFsmHandle);
}

static uint32_t ignoreEvent(uint32_t event)
{
    DEBUG_PRINT("Event %lu ignored in state %lu\n", event, fsmGetState(&VCUFsmHandle));
    return fsmGetState(&VCUFsmHandle);
}

static void startBuzzer(void)
{
    DEBUG_PRINT("Kicking off buzzer\n");
    if (xTimerStart(buzzerSoundTimer, pdMS_TO_TICKS(BUZZER_TIMER_SEND_TIMEOUT_MS)) != pdPASS)
    {
        // It would never stop
        ERROR_PRINT("Failed to start buzzer timer\n");
        Error_Handler();
        return;
    }
    BUZZER_ENABLE;
}

static void stopBuzzer(void)
{
    xTimerStop(buzzerSoundTimer, 0);
    BUZZER_DISABLE;
}

static void buzzerTimerCallback(TimerHandle_t timer)
{
    BUZZER_DISABLE;
}

static int sendHVToggleMsg(void)
{
    ButtonHVEnabled = 1;
    ButtonEMEnabled = 0;
    ButtonEnduranceToggleEnabled = 0;
    ButtonEnduranceLapEnabled = 0;
    ButtonTCEnabled = 0;
    ButtonScreenNavRightEnabled = 0;
    ButtonScreenNavLeftEnabled = 0;
    Cooling = 0;
    return sendCAN_VCU_buttonEvents();
}

static int sendEMToggleMsg(void)
{
    ButtonHVEnabled = 0;
    ButtonEMEnabled = 1;
    ButtonEnduranceToggleEnabled = 0;
    ButtonEnduranceLapEnabled = 0;
    ButtonTCEnabled = 0;
    ButtonScreenNavRightEnabled = 0;
    ButtonScreenNavLeftEnabled = 0;
    Cooling = 0;
    return sendCAN_VCU_buttonEvents();
}

static int sendEnduranceToggleMsg(void)
{
    ButtonHVEnabled = 0;
    ButtonEMEnabled = 0;
    ButtonEnduranceToggleEnabled = 1;
    ButtonEnduranceLapEnabled = 0;
    ButtonTCEnabled = 0;
    ButtonScreenNavRightEnabled = 0;
    ButtonScreenNavLeftEnabled = 0;
    Cooling = 0;
    return sendCAN_VCU_buttonEvents();
}

static int sendTCToggleMsg(void)
{
    ButtonHVEnabled = 0;
    ButtonEMEnabled = 0;
    ButtonEnduranceToggleEnabled = 0;
    ButtonEnduranceLapEnabled = 0;
    ButtonTCEnabled = 1;
    ButtonScreenNavRightEnabled = 0;
    ButtonScreenNavLeftEnabled = 0;
    Cooling = 0;
    return sendCAN_VCU_buttonEvents();
}

static int sendCoolingToggleMsg(void)
{
    ButtonHVEnabled = 0;
    ButtonEMEnabled = 0;
    ButtonEnduranceToggleEnabled = 0;
    ButtonEnduranceLapEnabled = 0;
    ButtonTCEnabled = 0;
    ButtonScreenNavRightEnabled = 0;
    ButtonScreenNavLeftEnabled = 0;
    Cooling = 1;
    return sendCAN_VCU_buttonEvents();
}
