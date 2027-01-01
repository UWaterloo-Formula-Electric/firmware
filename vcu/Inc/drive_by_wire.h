#ifndef __DRIVE_BY_WIRE_H
#define __DRIVE_BY_WIRE_H
#include "stm32f7xx_hal.h"
#include "state_machine.h"

// Throttle poll time is linked to brake timeout and implausibilty timeout
#define THROTTLE_POLL_TIME_MS 50

#define MOTOR_CONTROLLER_PDU_PowerOnOff_Timeout_MS 1000 // TODO: Change to good value
#define INVERTER_ON_TIMEOUT_MS       10000

// While the motors are starting, increase the watchdog timeout to allow
// delays to wait for motor controllers to start up
#define MOTOR_START_TASK_WATCHDOG_TIMEOUT_MS ((2 * INVERTER_ON_TIMEOUT_MS) + MOTOR_CONTROLLER_PDU_PowerOnOff_Timeout_MS + 1000)
#define MOTOR_STOP_TASK_WATCHDOG_TIMEOUT_MS (MOTOR_CONTROLLER_PDU_PowerOnOff_Timeout_MS + 1000)

#define DRIVE_BY_WIRE_WATCHDOG_TIMEOUT_MS 20

typedef enum VCU_States_t {
    STATE_Self_Check = 0,       // 0
    STATE_HV_Disable,           // 1
    STATE_HV_Enable,            // 2
    STATE_EM_Enable,            // 3
    STATE_Failure_Fatal,        // 4
    STATE_ANY, // Must be the last state
} VCU_States_t;

extern const char VCU_States_String[][20];

typedef enum VCU_Events_t {
    EV_Init = 0,
    EV_EM_Toggle,
    EV_Hv_Disable,
    EV_BTN_HV_Toggle,
    EV_BTN_EM_Toggle,
    EV_BTN_TC_Toggle,
    EV_CAN_Receive_HV,
    EV_BTN_Endurance_Mode_Toggle,
    EV_Brake_Pressure_Fault,
    EV_Throttle_Failure,
    EV_Fatal,
    EV_Brake_Position_Fault,
    EV_Inv_Fault_HV_Off,    // From InvCommandTask, pedal sensor or torque request fault: ask the BMU to turn HV off
    EV_BTN_Regen_Toggle,
    EV_BTN_Cooling_Toggle,
    EV_ANY, // Must be the last event
} VCU_Events_t;

// Data for the VCU's DTCs, keep all of these in sync with DTC.csv. Don't reuse a number, old logs would read wrong

// EM_ENABLE_FAILED (codes 16 and 17)
typedef enum EM_Enable_Fail_t {
    EM_FAIL_BPS_STATE = 0,
    EM_FAIL_LOW_BRAKE_PRESSURE = 1,
    EM_FAIL_THROTTLE_NOT_ZERO = 2,
    EM_FAIL_BRAKE_NOT_PRESSED = 3,
    EM_FAIL_HV_NOT_ENABLED = 4,
    EM_FAIL_PDU_NO_RESPONSE = 5,
    // 6 was an unexpected reply from the PDU, no longer sent
    EM_FAIL_NOT_CALIBRATED = 7,
    EM_FAIL_INVERTER_LOCKOUT = 8,
    EM_FAIL_STOPPED_WHILE_STARTING = 9, // HV went off or a fatal fault came in while the inverter was starting
} EM_Enable_Fail_t;

// VCU_SM_ERROR (code 64). No longer sent: 1 HV on twice, 2 HV pressed while faulted, 6 HV pressed during self check
typedef enum VCU_SM_Error_t {
    SM_ERROR_EVENT_WHILE_FATAL = 0,
    SM_ERROR_EM_PRESSED_HV_OFF = 3,
    SM_ERROR_MOTOR_STOP_FAILED = 7,
} VCU_SM_Error_t;

// VCU_F7_EV_FATAL (code 58). Old firmware always sent 0
typedef enum VCU_Fatal_Reason_t {
    FATAL_REASON_THROTTLE = 1,
    FATAL_REASON_FATAL_EVENT = 2,   // Fatal DTC from another board, or this board's Error_Handler
} VCU_Fatal_Reason_t;

// VCU_EEPROM_Failure (code 95)
typedef enum VCU_EEPROM_Fail_t {
    EEPROM_FAIL_READ = 1,
    EEPROM_FAIL_SAVE = 2,
} VCU_EEPROM_Fail_t;

// VCU_Calibration_Invalid (code 96)
typedef enum VCU_Calibration_Fail_t {
    CALIBRATION_FAIL_NONE_SAVED = 1,
    CALIBRATION_FAIL_CORRUPTED = 2,
    CALIBRATION_FAIL_LIMITS = 3,
} VCU_Calibration_Fail_t;

// Bit numbers for drive by wire task notification bit fields
typedef enum DBW_Task_Notifications_t {
    NTFY_MCs_ON = 0,
    NTFY_MCs_OFF = 1,
} DBW_Task_Notifications_t;

extern FSM_Handle_Struct VCUFsmHandle;

HAL_StatusTypeDef driveByWireInit(void);
HAL_StatusTypeDef startDriveByWire();
HAL_StatusTypeDef MotorStop();
void driveByWireTask(void *pvParameters);

void setPendingHvResponse(void);
bool pendingHvResponse(void);
void receivedHvResponse(void);
#endif // __DRIVE_BY_WIRE_H
