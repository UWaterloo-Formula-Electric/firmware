#ifndef __CONTROL_STATE_MACHINE_H_
#define __CONTROL_STATE_MACHINE_H_
#include "stm32f7xx_hal.h"
#include "state_machine.h"
#include <stdbool.h>


typedef enum Main_PDU_States_t {
    STATE_Boards_Off = 0,
    STATE_Boards_On,
    STATE_Motors_On,
    STATE_Warning_Critical,
    STATE_Critical_Failure,
    STATE_ANY, // Must be the last state
} Main_PDU_States_t;

typedef enum MAIN_PDU_Events_t {
    EV_Init = 0,
    EV_HV_CriticalFailure,
    EV_CriticalDelayElapsed,
    EV_EM_Enable,
    EV_EM_Disable,
    EV_Cycle_MC,
    EV_ANY, // Must be the last event
} MAIN_PDU_Events_t;

extern FSM_Handle_Struct mainFsmHandle;

HAL_StatusTypeDef mainControlInit();
HAL_StatusTypeDef turnBoardsOn();
HAL_StatusTypeDef turnBoardsOff();
void mainControlTask(void *pvParameters);

// Name of a Main_PDU_States_t value, for printing ("Unknown" if it is out of range)
const char *mainStateName(uint32_t state);

// Watchdog Task IDs - not sure where else to put these
#define MAIN_CONTROL_TASK_ID 1
#define TEMP_SENSOR_TASK_ID 2
#define LOAD_SENSOR_TASK_ID 3
#define SENSOR_TASK_ID 4
#define COOLING_TASK_ID 5

#endif // __CONTROL_STATE_MACHINE_H_
