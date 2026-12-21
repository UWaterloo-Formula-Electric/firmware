#include "controlStateMachine.h"
#include "stm32f7xx_hal.h"
#include "controlStateMachine_mock.h"
#include "stdbool.h"
#include "FreeRTOS.h"
#include "task.h"
#include "debug.h"
#include "state_machine.h"
#include "timers.h"
#include "pdu_dtc.h"
#include "pdu_can.h"
#include "loadSensor.h"
#include "bsp.h"
#include "watchdog.h"

#define HV_CRITICAL_MAIN_DELAY_TIME_MS 1000
#define LV_SHUTDOWN_DELAY_TIME_MS 1000
#define COOLING_DELAY_TIME_MS 1000

FSM_Handle_Struct mainFsmHandle;
TimerHandle_t criticalDelayTimer;

uint32_t runSelfTests(uint32_t event);
uint32_t motorsOff(uint32_t event);
uint32_t motorsOn(uint32_t event);
uint32_t criticalFailure(uint32_t event);
uint32_t criticalFailureWarning(uint32_t event);
uint32_t MainDefaultTransition(uint32_t event);
uint32_t mainDoNothing(uint32_t event);
uint32_t cycleMC(uint32_t event);
void hvCriticalDelayCallback(TimerHandle_t timer);
HAL_StatusTypeDef startControl();

Transition_t mainTransitions[] = {
    { STATE_Boards_Off, EV_Init, &runSelfTests },
    { STATE_Boards_On, EV_EM_Enable, &motorsOn }, 
    { STATE_Motors_On, EV_EM_Disable, &motorsOff },
    { STATE_Boards_On, EV_EM_Disable, &mainDoNothing },
    { STATE_Motors_On, EV_EM_Enable, &mainDoNothing },
    { STATE_Boards_On,  EV_HV_CriticalFailure, &criticalFailureWarning },
    { STATE_Motors_On, EV_HV_CriticalFailure, &criticalFailureWarning },
    { STATE_Warning_Critical, EV_CriticalDelayElapsed, &criticalFailure },
    { STATE_Critical_Failure, EV_ANY, &mainDoNothing },
    { STATE_ANY, EV_Cycle_MC, &cycleMC },
    { STATE_Warning_Critical, EV_ANY, &mainDoNothing },
    { STATE_ANY, EV_ANY, &MainDefaultTransition}
};

/* 
 * This is a temporary fix from the 2024 competition where the inverter would occassionally experience HW
 * overcurrent fault. We power cycle the inverter to eliminate the fault. 
 * TODO: once this fault is permanently fixed, this should be removed
 */

// TODO: Rename cycleMC to readMCFault
uint32_t cycleMC(uint32_t event)
{
    extern uint8_t resetting;
    extern uint64_t inverterFaultCode;

    uint32_t invRunFault = (uint32_t)(inverterFaultCode & 0xFFFFFFFF);
    uint32_t invPostFault = (uint32_t)(inverterFaultCode >> 32);

    DEBUG_PRINT("inverter fault. Post: %lu. Run: %lu\r\n", invPostFault, invRunFault);
    
    if (invPostFault) {
        sendDTC_WARNING_PDU_Inverter_Post_Fault(invPostFault);
    } else if (invRunFault) {
        sendDTC_WARNING_PDU_Inverter_Run_Fault(invRunFault);
    }

    // TODO: remove this temporary fix below
    uint32_t current_state = fsmGetState(&mainFsmHandle);
    if (current_state == STATE_Motors_On) {
        INVERTER_DISABLE;
        vTaskDelay(pdMS_TO_TICKS(50));
        INVERTER_EN;
        resetting = 0U;
        return STATE_Motors_On;
    }
    return current_state;
}

HAL_StatusTypeDef mainControlInit()
{
    FSM_Init_Struct init;

    criticalDelayTimer = xTimerCreate("HV_CRITICAL_DELAY",
                                       pdMS_TO_TICKS(HV_CRITICAL_MAIN_DELAY_TIME_MS),
                                       pdFALSE /* Auto Reload */,
                                       0,
                                       hvCriticalDelayCallback);

    if (criticalDelayTimer == NULL) {
        ERROR_PRINT("Failed to create software timer\n");
        return HAL_ERROR;
    }
    init.maxStateNum = STATE_ANY;
    init.maxEventNum = EV_ANY;
    init.sizeofEventEnumType = sizeof(MAIN_PDU_Events_t);
    init.ST_ANY = STATE_ANY;
    init.EV_ANY = EV_ANY;
    init.transitions = mainTransitions;
    init.transitionTableLength = TRANS_COUNT(mainTransitions);
    init.eventQueueLength = 5;
    init.watchdogTaskId = MAIN_CONTROL_TASK_ID;
    if (fsmInit(STATE_Boards_Off, &init, &mainFsmHandle) != HAL_OK) {
        return HAL_ERROR;
    }

    if (registerTaskToWatch(MAIN_CONTROL_TASK_ID, 50, true, &mainFsmHandle) != HAL_OK) {
        return HAL_ERROR;
    }

    DEBUG_PRINT("Init main control\n");
    return HAL_OK;
}

void mainControlTask(void *pvParameters)
{
    // Pre send EV_INIT to kick off self tests
    startControl();

    if (canStart(&CAN_HANDLE) != HAL_OK)
    {
        ERROR_PRINT("Failed to start CAN!\n");
        Error_Handler();
    }

    fsmTaskFunction(&mainFsmHandle);

    for(;;); // Shouldn't reach here
}

HAL_StatusTypeDef startControl()
{
    return fsmSendEvent(&mainFsmHandle, EV_Init, portMAX_DELAY /* timeout */); // Force run of self checks
}

uint32_t startCriticalFailureDelay()
{
    if (xTimerStart(criticalDelayTimer, 100) != pdPASS) {
        ERROR_PRINT("Failed to start critical delay timer\n");
        return criticalFailure(EV_CriticalDelayElapsed);
    }

    return STATE_Warning_Critical;
}

uint32_t criticalFailureWarning(uint32_t event)
{
    sendDTC_FATAL_PDU_HV_Critical();

    return startCriticalFailureDelay();
}

uint32_t criticalFailure(uint32_t event)
{
    DEBUG_PRINT("Critical Failure %lu: Boards will remain on\n", event);
    // Cooling unaffected
    // Motor controller needs to be disabled
    return motorsOff(event);
}

uint32_t runSelfTests(uint32_t event)
{
    // TODO: Future task for new members
    DEBUG_PRINT("Running self tests\n");

    turnBoardsOn();
    return STATE_Boards_On;
}

uint32_t MainDefaultTransition(uint32_t event)
{
    ERROR_PRINT("Main FSM: No transition function registered for state %lu, event %lu\n",
                fsmGetState(&mainFsmHandle), event);
    return startCriticalFailureDelay();
}

HAL_StatusTypeDef turnBoardsOn()
{
    DEBUG_PRINT("Turning boards on\n");

    VCU_EN;
    BMU_EN;
    TRANSPONDER_EN;   // TODO: might be for the transponder (needs to be specced)
    MOTEC_EN;
    DCDC_FANS_EN;

    StatusPowerVCU = StatusPowerVCU_CHANNEL_ON;
    StatusPowerBMU = StatusPowerBMU_CHANNEL_ON;
    StatusPowerTransponder = StatusPowerTransponder_CHANNEL_ON;
    StatusPowerMotec = StatusPowerMotec_CHANNEL_ON;

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }

    return HAL_OK;
}

HAL_StatusTypeDef turnBoardsOff()
{
    DEBUG_PRINT("Turning boards off\n");
    VCU_DISABLE;
    BMU_DISABLE;
    DCDC_FANS_DISABLE;
    StatusPowerVCU = StatusPowerVCU_CHANNEL_OFF;
    StatusPowerBMU = StatusPowerBMU_CHANNEL_OFF;

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }
    return HAL_OK;
}

// Switch input pin of every load channel (the *_CH aliases are in bsp.h). Indexed by PDU_Channels_t.
typedef struct {
    GPIO_TypeDef *port;
    uint16_t pin;
} LoadChannelPin_t;

#define LOAD_PIN_OF(ch)     { ch##_GPIO_Port, ch##_Pin }
#define LOAD_PIN(ch)        LOAD_PIN_OF(ch)     // expands the *_CH alias to its MCU_IN_* name before pasting

static const LoadChannelPin_t LOAD_CHANNEL_PINS[NUM_PDU_CHANNELS] = {
    [Pump_1_Channel]      = LOAD_PIN(PUMP_1_CH),
    [Pump_2_Channel]      = LOAD_PIN(PUMP_2_CH),
    [Radiator_Channel_1]  = LOAD_PIN(RADIATOR_1_CH),
    [Radiator_Channel_2]  = LOAD_PIN(RADIATOR_2_CH),
    [DCDC_Fans_Channel]   = LOAD_PIN(DCDC_FANS_CH),
    [ACC_Fans_Channel_1]  = LOAD_PIN(ACC_FANS_1_CH),
    [ACC_Fans_Channel_2]  = LOAD_PIN(ACC_FANS_2_CH),

    [VCU_Channel]         = LOAD_PIN(VCU_CH),
    [BMU_Channel]         = LOAD_PIN(BMU_CH),
    [INV_Channel]         = LOAD_PIN(INVERTER_CH),
    [Motec_Channel]       = LOAD_PIN(MOTEC_CH),
    [ACC_Fans_Channel_3]  = LOAD_PIN(ACC_FANS_3_CH),
    [Spare_MC6_Channel]   = LOAD_PIN(SPARE_MC6_CH),
    [Spare_MC7_Channel]   = LOAD_PIN(SPARE_MC7_CH),
    [Spare_MC8_Channel]   = LOAD_PIN(SPARE_MC8_CH),

    [Brake_Light_Channel] = LOAD_PIN(BRAKE_LIGHT_CH),
    [Transponder_Channel] = LOAD_PIN(TRANSPONDER_CH),
    [Lap_Beacon_Channel]  = LOAD_PIN(LAP_BEACON_CH),
    [Radio_Channel]       = LOAD_PIN(RADIO_CH),
    [Spare_LC5_Channel]   = LOAD_PIN(SPARE_LC5_CH),
    [Spare_LC6_Channel]   = LOAD_PIN(SPARE_LC6_CH),
    [Spare_LC7_Channel]   = LOAD_PIN(SPARE_LC7_CH),
    [Spare_LC8_Channel]   = LOAD_PIN(SPARE_LC8_CH),
};

// Update the PDU_ChannelStatus CAN signal of a channel. Returns false if the channel has no status signal
// (the DBC only has signals for 14 of the 23 channels, the rest are not published yet).
static bool setChannelStatusSignal(uint8_t channel, uint8_t On)
{
    switch (channel)
    {
        case Pump_1_Channel:      StatusPowerCoolingPump1 = On ? StatusPowerCoolingPump1_CHANNEL_ON : StatusPowerCoolingPump1_CHANNEL_OFF; return true;
        case Pump_2_Channel:      StatusPowerCoolingPump2 = On ? StatusPowerCoolingPump2_CHANNEL_ON : StatusPowerCoolingPump2_CHANNEL_OFF; return true;
        case Radiator_Channel_1:  StatusPowerRadiator1 = On ? StatusPowerRadiator1_CHANNEL_ON : StatusPowerRadiator1_CHANNEL_OFF; return true;
        case Radiator_Channel_2:  StatusPowerRadiator2 = On ? StatusPowerRadiator2_CHANNEL_ON : StatusPowerRadiator2_CHANNEL_OFF; return true;
        case ACC_Fans_Channel_1:  StatusPowerAccFan1 = On ? StatusPowerAccFan1_CHANNEL_ON : StatusPowerAccFan1_CHANNEL_OFF; return true;
        case ACC_Fans_Channel_2:  StatusPowerAccFan2 = On ? StatusPowerAccFan2_CHANNEL_ON : StatusPowerAccFan2_CHANNEL_OFF; return true;
        case ACC_Fans_Channel_3:  StatusPowerAccFan3 = On ? StatusPowerAccFan3_CHANNEL_ON : StatusPowerAccFan3_CHANNEL_OFF; return true;
        case VCU_Channel:         StatusPowerVCU = On ? StatusPowerVCU_CHANNEL_ON : StatusPowerVCU_CHANNEL_OFF; return true;
        case BMU_Channel:         StatusPowerBMU = On ? StatusPowerBMU_CHANNEL_ON : StatusPowerBMU_CHANNEL_OFF; return true;
        case INV_Channel:         StatusPowerInverter = On ? StatusPowerInverter_CHANNEL_ON : StatusPowerInverter_CHANNEL_OFF; return true;
        case Motec_Channel:       StatusPowerMotec = On ? StatusPowerMotec_CHANNEL_ON : StatusPowerMotec_CHANNEL_OFF; return true;
        case Brake_Light_Channel: StatusPowerBrakeLight = On ? StatusPowerBrakeLight_CHANNEL_ON : StatusPowerBrakeLight_CHANNEL_OFF; return true;
        case Transponder_Channel: StatusPowerTransponder = On ? StatusPowerTransponder_CHANNEL_ON : StatusPowerTransponder_CHANNEL_OFF; return true;
        case Lap_Beacon_Channel:  StatusPowerLapBeacon = On ? StatusPowerLapBeacon_CHANNEL_ON : StatusPowerLapBeacon_CHANNEL_OFF; return true;
        default:                  return false;   // DCDC fans, radio and the spares have no CAN status signal yet
    }
}

// True if the channel's switch input pin is currently driven high (channel commanded on)
bool isChannelOn(uint8_t channel)
{
    if (channel >= NUM_PDU_CHANNELS)
    {
        return false;
    }
    return HAL_GPIO_ReadPin(LOAD_CHANNEL_PINS[channel].port, LOAD_CHANNEL_PINS[channel].pin) == GPIO_PIN_SET;
}

// Turn a load channel on/off by PDU_Channels_t, update its CAN status signal and log which load it was.
void toggleChannel(uint8_t channel, uint8_t On)
{
    if (channel >= NUM_PDU_CHANNELS)
    {
        ERROR_PRINT("Error: toggleChannel called with invalid channel %u\r\n", channel);
        return;
    }

    HAL_GPIO_WritePin(LOAD_CHANNEL_PINS[channel].port, LOAD_CHANNEL_PINS[channel].pin, On ? GPIO_PIN_SET : GPIO_PIN_RESET);

    bool hasStatusSignal = setChannelStatusSignal(channel, On);
    if (hasStatusSignal && (sendCAN_PDU_ChannelStatus() != HAL_OK))
    {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }

    // Report what the IN pin actually reads back, not just what was requested
    bool pinHigh = isChannelOn(channel);
    DEBUG_PRINT("%s [%s]: %s (IN pin %s)%s\r\n", channelNames[channel], channelLabels[channel],
                On ? "ON" : "OFF", pinHigh ? "high" : "low", hasStatusSignal ? "" : ", no CAN status");
}

uint32_t motorsOn(uint32_t event)
{
    DEBUG_PRINT("Turning motors on\n");
    if (fsmGetState(&mainFsmHandle) == STATE_Boards_On) {
        INVERTER_EN;
    }

    StatusPowerInverter = StatusPowerInverter_CHANNEL_ON;

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
        return motorsOff(EV_EM_Disable);
    }
    return STATE_Motors_On;
}

uint32_t motorsOff(uint32_t event)
{
    DEBUG_PRINT("Turning motors off\n");

    INVERTER_DISABLE;

    StatusPowerInverter = StatusPowerInverter_CHANNEL_OFF;

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }

    if (event == EV_EM_Disable) {
        return STATE_Boards_On;
    } else {
        return STATE_Critical_Failure;
    }
}

uint32_t mainDoNothing(uint32_t event)
{
    return fsmGetState(&mainFsmHandle);
}

void hvCriticalDelayCallback(TimerHandle_t timer)
{
    if (fsmSendEventUrgent(&mainFsmHandle, EV_CriticalDelayElapsed, 10 /* timeout */) != HAL_OK) {
        ERROR_PRINT("Failed to process critical delay elapsed event\n");
        criticalFailure(EV_CriticalDelayElapsed);
    }
}
