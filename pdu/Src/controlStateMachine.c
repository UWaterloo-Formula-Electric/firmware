#include "controlStateMachine.h"
#include "stm32f7xx_hal.h"
#include "stdbool.h"
#include "FreeRTOS.h"
#include "task.h"
#include "debug.h"
#include "state_machine.h"
#include "timers.h"
#include "pdu_dtc.h"
#include "pdu_can.h"
#include "loadSensor.h"
#include "loadChannels.h"
#include "canReceive.h"
#include "bsp.h"
#include "watchdog.h"

#define HV_CRITICAL_MAIN_DELAY_TIME_MS 1000

/*
 * The state machine task has to answer the watchdog within MAIN_CONTROL_WATCHDOG_TIMEOUT_MS, and it cannot while it
 * is inside a transition function. So nothing in this file may block for long: no vTaskDelay(), and short timeouts
 * on anything that can wait (a missed answer is handled as a critical failure of the whole car).
 */
#define MAIN_CONTROL_WATCHDOG_TIMEOUT_MS    50
#define TIMER_COMMAND_TIMEOUT_MS            10
#define INVERTER_ON_SENT_TIMEOUT_MS         800     // shorter than the 1000 ms the VCU waits for "inverter on"

/*
 * Inverter fault reset (the 2024 competition work-around, see cycleMC).
 *
 * INVERTER_CYCLE_OFF_TIME_MS       how long the inverter supply is switched off for (unchanged)
 * INVERTER_CYCLE_MIN_SPACING_MS    at most one fault report and one power cycle in this time, so a fault that does
 *                                  not clear cannot flood the bus with DTCs or hammer the inverter supply
 */
#define INVERTER_CYCLE_OFF_TIME_MS      50U
#define INVERTER_CYCLE_MIN_SPACING_MS   1000U

_Static_assert(INVERTER_CYCLE_MIN_SPACING_MS > INVERTER_CYCLE_OFF_TIME_MS, "the spacing includes the off time");

typedef enum {
    INV_CYCLE_IDLE = 0,
    INV_CYCLE_POWER_OFF,    // inverter supply is being held off
    INV_CYCLE_SETTLING,     // inverter supply is back (or was never off): waiting before the next fault is acted on
} InverterCyclePhase_t;

FSM_Handle_Struct mainFsmHandle;
TimerHandle_t criticalDelayTimer;

static TimerHandle_t inverterCycleTimer;
static TimerHandle_t inverterOnSentTimer;
static volatile InverterCyclePhase_t inverterCyclePhase = INV_CYCLE_IDLE;

uint32_t runSelfTests(uint32_t event);
uint32_t motorsOff(uint32_t event);
uint32_t motorsOn(uint32_t event);
uint32_t criticalFailure(uint32_t event);
uint32_t criticalFailureWarning(uint32_t event);
uint32_t MainDefaultTransition(uint32_t event);
uint32_t mainDoNothing(uint32_t event);
uint32_t cycleMC(uint32_t event);
void hvCriticalDelayCallback(TimerHandle_t timer);
static void inverterCycleTimerCallback(TimerHandle_t timer);
static void inverterOnSentCallback(TimerHandle_t timer);
HAL_StatusTypeDef startControl();

// The first row that matches is used, so the order matters
Transition_t mainTransitions[] = {
    { STATE_Boards_Off, EV_Init, &runSelfTests },
    { STATE_Boards_On, EV_EM_Enable, &motorsOn },
    { STATE_Motors_On, EV_EM_Disable, &motorsOff },
    { STATE_Boards_On, EV_EM_Disable, &mainDoNothing },
    { STATE_Motors_On, EV_EM_Enable, &mainDoNothing },
    { STATE_Boards_On,  EV_HV_CriticalFailure, &criticalFailureWarning },
    { STATE_Motors_On, EV_HV_CriticalFailure, &criticalFailureWarning },
    { STATE_Warning_Critical, EV_CriticalDelayElapsed, &criticalFailure },
    // Above the catch-all rows: every EV_Cycle_MC has to reach cycleMC, which is what lets the next one through
    { STATE_ANY, EV_Cycle_MC, &cycleMC },
    { STATE_Critical_Failure, EV_ANY, &mainDoNothing },
    { STATE_Warning_Critical, EV_ANY, &mainDoNothing },
    { STATE_ANY, EV_ANY, &MainDefaultTransition}
};

const char *mainStateName(uint32_t state)
{
    static const char *const names[STATE_ANY] = {
        [STATE_Boards_Off]       = "Boards Off",
        [STATE_Boards_On]        = "Boards On",
        [STATE_Motors_On]        = "Motors On",
        [STATE_Warning_Critical] = "Warning Critical",
        [STATE_Critical_Failure] = "Critical Failure",
    };

    return (state < STATE_ANY) ? names[state] : "Unknown";
}

/*********************************************************************************************************************/
/*-----------------------------------------------Inverter fault reset------------------------------------------------*/
/*********************************************************************************************************************/
// The fault has been dealt with: give the inverter its supply back and let the CAN interrupt report the next one
static void finishInverterCycle(void)
{
    loadChannelSetInhibit(INV_Channel, LOAD_INHIBIT_CYCLING, false);
    // In this order: the next EV_Cycle_MC can arrive as soon as the interrupt is re-armed, and cycleMC ignores it
    // (for good) if the last one does not look finished
    inverterCyclePhase = INV_CYCLE_IDLE;
    inverterFaultRearm();
}

// Timer task
static void inverterCycleTimerCallback(TimerHandle_t timer)
{
    if (inverterCyclePhase == INV_CYCLE_POWER_OFF)
    {
        // Off time is over. The switch comes back on unless something else is holding it off (see loadChannels.c)
        loadChannelSetInhibit(INV_Channel, LOAD_INHIBIT_CYCLING, false);
        inverterCyclePhase = INV_CYCLE_SETTLING;

        // Block time has to be 0 inside a timer callback
        if (xTimerChangePeriod(timer, pdMS_TO_TICKS(INVERTER_CYCLE_MIN_SPACING_MS - INVERTER_CYCLE_OFF_TIME_MS), 0)
            == pdPASS)
        {
            return;
        }
    }

    finishInverterCycle();
}

/*
 * This is a temporary fix from the 2024 competition where the inverter would occassionally experience HW
 * overcurrent fault. We power cycle the inverter to eliminate the fault.
 * TODO: once this fault is permanently fixed, this should be removed
 *
 * The CAN receive interrupt sends EV_Cycle_MC once when the inverter reports a fault, then waits for
 * inverterFaultRearm(). Here the fault is reported and, with the motors on, the inverter supply is switched off for
 * INVERTER_CYCLE_OFF_TIME_MS. The waiting is done by a timer, not in this task, so the state machine keeps answering
 * the watchdog and keeps taking events (an EM disable or a critical failure is acted on at once, even mid cycle).
 *
 * The power cycle does not show on CAN: PDU_ChannelStatus keeps reporting the inverter as on (LOAD_INHIBIT_CYCLING),
 * as it always has, because the VCU would take "inverter off" as the motor controllers having been turned off.
 */
// TODO: Rename cycleMC to readMCFault
uint32_t cycleMC(uint32_t event)
{
    uint32_t current_state = fsmGetState(&mainFsmHandle);

    if (inverterCyclePhase != INV_CYCLE_IDLE) {
        // The interrupt does not send another one until the last has finished. Nothing to do if it ever does.
        return current_state;
    }

    uint64_t inverterFaultCode = inverterFaultCodeGet();
    uint32_t invRunFault = (uint32_t)(inverterFaultCode & 0xFFFFFFFF);
    uint32_t invPostFault = (uint32_t)(inverterFaultCode >> 32);

    DEBUG_PRINT("inverter fault. Post: %lu. Run: %lu\r\n", invPostFault, invRunFault);

    if (invPostFault) {
        sendDTC_WARNING_PDU_Inverter_Post_Fault(invPostFault);
    } else if (invRunFault) {
        sendDTC_WARNING_PDU_Inverter_Run_Fault(invRunFault);
    }

    TickType_t waitTicks;

    // TODO: remove this temporary fix below
    if (current_state == STATE_Motors_On) {
        inverterCyclePhase = INV_CYCLE_POWER_OFF;
        loadChannelSetInhibit(INV_Channel, LOAD_INHIBIT_CYCLING, true);
        waitTicks = pdMS_TO_TICKS(INVERTER_CYCLE_OFF_TIME_MS);
    } else {
        // Reported, nothing to power cycle. The interrupt used to stay locked out for good after this.
        inverterCyclePhase = INV_CYCLE_SETTLING;
        waitTicks = pdMS_TO_TICKS(INVERTER_CYCLE_MIN_SPACING_MS);
    }

    // Starts the (one shot) timer with this period
    if (xTimerChangePeriod(inverterCycleTimer, waitTicks, pdMS_TO_TICKS(TIMER_COMMAND_TIMEOUT_MS)) != pdPASS) {
        ERROR_PRINT("Failed to start inverter cycle timer\n");
        finishInverterCycle();
    }

    return current_state;
}

/*********************************************************************************************************************/
/*---------------------------------------------------State machine---------------------------------------------------*/
/*********************************************************************************************************************/
HAL_StatusTypeDef mainControlInit()
{
    FSM_Init_Struct init;

    criticalDelayTimer = xTimerCreate("HV_CRITICAL_DELAY",
                                       pdMS_TO_TICKS(HV_CRITICAL_MAIN_DELAY_TIME_MS),
                                       pdFALSE /* Auto Reload */,
                                       0,
                                       hvCriticalDelayCallback);

    inverterCycleTimer = xTimerCreate("INV_CYCLE",
                                       pdMS_TO_TICKS(INVERTER_CYCLE_OFF_TIME_MS),
                                       pdFALSE /* Auto Reload */,
                                       0,
                                       inverterCycleTimerCallback);

    inverterOnSentTimer = xTimerCreate("INV_ON_SENT",
                                       pdMS_TO_TICKS(INVERTER_ON_SENT_TIMEOUT_MS),
                                       pdFALSE /* Auto Reload */,
                                       0,
                                       inverterOnSentCallback);

    if ((criticalDelayTimer == NULL) || (inverterCycleTimer == NULL) || (inverterOnSentTimer == NULL)) {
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

    if (registerTaskToWatch(MAIN_CONTROL_TASK_ID, MAIN_CONTROL_WATCHDOG_TIMEOUT_MS, true, &mainFsmHandle) != HAL_OK) {
        return HAL_ERROR;
    }

    DEBUG_PRINT("Init main control\n");
    return HAL_OK;
}

void mainControlTask(void *pvParameters)
{
    /*
     * Ask for the boards before anything else. They used to be switched on by the EV_Init transition, but an urgent
     * event that gets in first (a fatal error in another task while this one is still starting up) takes the state
     * machine to the critical states, where EV_Init does nothing, and the car then sat there with every board off
     * and nothing on CAN to say why. These are only requests: the loads come on when the power supervisor releases
     * the start-up hold (lvMeasure.c), a few hundred milliseconds from now.
     */
    turnBoardsOn();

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
    if (xTimerStart(criticalDelayTimer, pdMS_TO_TICKS(TIMER_COMMAND_TIMEOUT_MS)) != pdPASS) {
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
    // Motor controller needs to be disabled
    // Cooling is NOT kept running: cooling.c only runs the pumps and fans in STATE_Motors_On and switches them off
    // within one cooling period of leaving it (for a critical failure as well), unless the cooling button forced them on
    return motorsOff(event);
}

uint32_t runSelfTests(uint32_t event)
{
    // TODO: Future task for new members
    DEBUG_PRINT("Running self tests\n");

    // The boards were already asked for in mainControlTask()
    return STATE_Boards_On;
}

uint32_t MainDefaultTransition(uint32_t event)
{
    ERROR_PRINT("Main FSM: No transition function registered for state %lu, event %lu\n",
                fsmGetState(&mainFsmHandle), event);
    return startCriticalFailureDelay();
}

/*
 * Everything that is on whenever the car is on. PDU_ChannelStatus is not sent from here: loadChannelsService() sends
 * it when a load really changes state (within 20 ms), which for the boards is when the start-up hold is released.
 */
HAL_StatusTypeDef turnBoardsOn()
{
    DEBUG_PRINT("Turning boards on\n");

    VCU_EN;
    BMU_EN;
    TRANSPONDER_EN;
    MOTEC_EN;
    DCDC_FANS_EN;
    // The lap beacon (LC3) and the radio board (LC4) were not switched on by anything but the CLI. They are wired to
    // these channels on the 2027 car, so they come on with the boards. Delete these two lines if that is not wanted.
    LAP_BEACON_EN;
    RADIO_EN;

    return HAL_OK;
}

// CLI only ("board ALL off"). The car never switches its boards off by itself, apart from the battery cut-off.
HAL_StatusTypeDef turnBoardsOff()
{
    DEBUG_PRINT("Turning boards off\n");

    VCU_DISABLE;
    BMU_DISABLE;
    TRANSPONDER_DISABLE;
    MOTEC_DISABLE;
    DCDC_FANS_DISABLE;
    LAP_BEACON_DISABLE;
    RADIO_DISABLE;

    return HAL_OK;
}

uint32_t motorsOn(uint32_t event)
{
    DEBUG_PRINT("Turning motors on\n");

    INVERTER_EN;

    if (!loadChannelIsAllowed(INV_Channel)) {
        // Battery cut-off, start-up hold, or a trip that has not been cleared yet. The VCU is never told the inverter
        // is on, so it times out. Switching it off again re-arms it for the next try.
        ERROR_PRINT("Inverter is being held off (inhibits 0x%02X, cut-off %u)\n",
                    loadChannelGetInhibits(INV_Channel), loadChannelsGetCutoff() ? 1U : 0U);
        INVERTER_DISABLE;
        return STATE_Boards_On;
    }

    // Turns the inverter back off if the VCU could not be told that it is on
    if (xTimerStart(inverterOnSentTimer, pdMS_TO_TICKS(TIMER_COMMAND_TIMEOUT_MS)) != pdPASS) {
        ERROR_PRINT("Failed to start inverter on timer\n");
        INVERTER_DISABLE;
        return STATE_Boards_On;
    }

    // loadChannelsService() turns the inverter on and sends PDU_ChannelStatus, which the VCU is waiting for
    return STATE_Motors_On;
}

static void inverterOnSentCallback(TimerHandle_t timer)
{
    if ((fsmGetState(&mainFsmHandle) != STATE_Motors_On) || loadChannelsInverterOnSent()) {
        return;
    }

    ERROR_PRINT("Could not tell the VCU the inverter is on, turning it off\n");
    INVERTER_DISABLE;
    if (fsmSendEvent(&mainFsmHandle, EV_EM_Disable, 0 /* can't block in a timer callback */) != HAL_OK) {
        xTimerStart(timer, 0);  // queue was full, try again so the state doesn't stay in Motors On
    }
}

uint32_t motorsOff(uint32_t event)
{
    DEBUG_PRINT("Turning motors off\n");

    INVERTER_DISABLE;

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
