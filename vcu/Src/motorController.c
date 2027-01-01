/**
 *******************************************************************************
 * @file    motorController.c
 * @author	Unknown
 * @date    Dec 2024
 * @brief   Motor controller initialization, torque command, and write + read
 *          commands
 *
 ******************************************************************************
 */

#include "motorController.h"
#include "brakeAndThrottle.h"
#include "bsp.h"
#include "vcu_F7_can.h"
#include "debug.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#include "inttypes.h"
#include "drive_by_wire.h"
#include "vcu_F7_dtc.h"
#include "mathUtils.h"
#include "wheelConstants.h"

// MC Questions:
// Do we need to wait to close contactors until MCs are ready?
// How to read IDs for msgs on datasheet?

#define USE_BRAKE_ANGLE_FOR_REGEN

extern xQueueHandle CAN_Priority0_Queue;
extern xQueueHandle CAN_Priority2_Queue;

MotorControllerSettings mcSettings = {0};

static SemaphoreHandle_t mcCommandMutex = NULL;

/*
 * Torque gate: no enable command goes to the inverter while this is closed
 */
static volatile bool torqueAllowed = false;
static volatile uint32_t torqueBlockCount = 0;

void blockTorque(void)
{
    UBaseType_t savedMask = taskENTER_CRITICAL_FROM_ISR();
    torqueAllowed = false;
    torqueBlockCount++;
    taskEXIT_CRITICAL_FROM_ISR(savedMask);
}

uint32_t getTorqueBlockCount(void)
{
    return torqueBlockCount;
}

/*
 * @param torqueBlocksAtStart getTorqueBlockCount() from before the checks that led to this
 * @ret False, with the gate still closed, if torque was blocked since then
 */
bool allowTorque(uint32_t torqueBlocksAtStart)
{
    bool allowed = false;

    taskENTER_CRITICAL();
    if (torqueBlockCount == torqueBlocksAtStart) {
        torqueAllowed = true;
        allowed = true;
    }
    taskEXIT_CRITICAL();

    return allowed;
}

bool isTorqueAllowed(void)
{
    return torqueAllowed;
}

HAL_StatusTypeDef initMotorControllerSettings()
{
    mcCommandMutex = xSemaphoreCreateMutex();
    if (mcCommandMutex == NULL) {
        ERROR_PRINT("Failed to create MC command mutex\n");
        return HAL_ERROR;
    }

    mcSettings.DriveTorqueLimit = MAX_TORQUE_DEMAND_DEFAULT_NM; 
    mcSettings.UserTorqueLimit = MAX_MOTOR_TORQUE_NM;
    mcSettings.MaxTorqueDemand = MAX_MOTOR_TORQUE_NM;
    mcSettings.BrakeRegenTorqueDemand = MAX_REGEN_TORQUE_DEMAND_DEFAULT_NM;
    mcSettings.MaxRegenTorqueDemand = MAX_REGEN_TORQUE_NM;

    // TODO - legacy settings - do we still need?
    mcSettings.DischargeCurrentLimit = DISCHARGE_CURRENT_LIMIT_DEFAULT;
    mcSettings.ChargeCurrentLimit = CHARGE_CURRENT_LIMIT_DEFAULT;
    return HAL_OK;
}

HAL_StatusTypeDef setTorqueLimit(float limit)
{
    mcSettings.DriveTorqueLimit = limit;
    return HAL_OK;
}

HAL_StatusTypeDef setUserTorqueLimit(float limit)
{
    mcSettings.UserTorqueLimit = limit;
    return HAL_OK;
}

HAL_StatusTypeDef setDischargeCurrentLimit(float limit)
{
    mcSettings.DischargeCurrentLimit = limit;
	return HAL_OK;
}

HAL_StatusTypeDef mcReadParamCommand(uint16_t address, uint16_t data) {
    VCU_INV_Parameter_RW_Command = INVERTER_PARAM_READ;
    VCU_INV_Parameter_Address = address;
    VCU_INV_Parameter_Data = data; // Is this needed for reading? todo

    if (sendCAN_MC_Read_Write_Param_Command() != HAL_OK) {
        ERROR_PRINT("Failed to send read param message to MC\n");
        return HAL_ERROR;
    }
    return HAL_OK;
}

HAL_StatusTypeDef mcWriteParamCommand(uint16_t address, uint16_t data) {
    VCU_INV_Parameter_RW_Command = INVERTER_PARAM_WRITE;
    VCU_INV_Parameter_Address = address;
    VCU_INV_Parameter_Data = data;

    if (sendCAN_MC_Read_Write_Param_Command() != HAL_OK) {
        ERROR_PRINT("Failed to send write param message to MC\n");
        return HAL_ERROR;
    }
    return HAL_OK;
}

HAL_StatusTypeDef mcClearFaults() {
    return mcWriteParamCommand(INVERTER_FAULT_CLEAR_ADDRESS, 0);
}

/*
 * Waits for the inverter to boot and release its lockout. It releases it on a disable command.
 */
HAL_StatusTypeDef mcInit(uint32_t torqueBlocksAtStart) {
    DEBUG_PRINT("Waiting for MC to complete startup checks\n");
    // Todo - Read and check EEPROM values

    const TickType_t startTick = xTaskGetTickCount();

    while (!isInverterResponding() || !isLockoutDisabled() || getInverterVSMState() == INV_VSM_State_FAULT_STATE) {
        if (getTorqueBlockCount() != torqueBlocksAtStart) {
            ERROR_PRINT("HV went off or a fault came in while the inverter was starting\n");
            return HAL_ERROR;
        }
        if (xTaskGetTickCount() - startTick >= pdMS_TO_TICKS(INVERTER_ON_TIMEOUT_MS)) {
            ERROR_PRINT("Inverter lockout could not be released\n");
            return HAL_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(THROTTLE_POLL_TIME_MS));
    }

    DEBUG_PRINT("Motor controller ready.\n");
    return HAL_OK;
}

static HAL_StatusTypeDef sendCommandToMC(bool enable, float torque, float torqueLimit, uint32_t lockTimeoutMs)
{
    if (xSemaphoreTake(mcCommandMutex, pdMS_TO_TICKS(lockTimeoutMs)) != pdTRUE) {
        return HAL_BUSY;
    }

    if (!isTorqueAllowed()) {
        enable = false;
    }

    VCU_INV_Torque_Command = enable ? torque : 0;
    VCU_INV_Speed_Command = TORQUE_MODE_SPEED_REQUEST;
    VCU_INV_Direction_Command = INVERTER_DIRECTION_FORWARD;
    VCU_INV_Inverter_Enable = enable ? INVERTER_ON : INVERTER_OFF;
    VCU_INV_Inverter_Discharge = INVERTER_DISCHARGE_DISABLE;
    VCU_INV_Speed_Mode_Enable = SPEED_MODE_OVERRIDE_FALSE;
    VCU_INV_Torque_Limit_Command = torqueLimit;
    HAL_StatusTypeDef rc = sendCAN_MC_Command_Message();

    xSemaphoreGive(mcCommandMutex);
    return rc;
}

HAL_StatusTypeDef sendDisableMC(void) {
    if (sendCommandToMC(false, 0, TORQUE_LIMIT_OVERRIDE_FALSE, MC_DISABLE_LOCK_TIMEOUT_MS) != HAL_OK) {
        ERROR_PRINT("Failed to send disable message to MC\n");
        sendDTC_FATAL_VCU_F7_MC_DISABLE_ERROR();
        return HAL_ERROR;
    }

    return HAL_OK;
}

HAL_StatusTypeDef sendLockoutReleaseToMC() {
    if (uxQueueSpacesAvailable(CAN_Priority0_Queue) == 0) {
        return HAL_BUSY;
    }
    return sendCommandToMC(false, 0, TORQUE_LIMIT_OVERRIDE_FALSE, MC_COMMAND_LOCK_TIMEOUT_MS);
}

float maxMotoringTorque(){
    float maxTorqueDemand = min(mcSettings.MaxTorqueDemand, min(mcSettings.DriveTorqueLimit, mcSettings.UserTorqueLimit));
    #ifdef ENABLE_POWER_LIMIT
    // P=Tω. Not when stopped or rolling backwards (+ive torque no pwr andm akes ts is negative)
    if (INV_Motor_Speed > 0) {
        maxTorqueDemand = min(maxTorqueDemand, INV_POWER_LIMIT/(INV_Motor_Speed*RPM_TO_RAD));
    }
    #endif
    return maxTorqueDemand;
}

float maxRegenTorque(){
    float maxRegenTorqueDemand = min(mcSettings.MaxRegenTorqueDemand, mcSettings.BrakeRegenTorqueDemand);
    return maxRegenTorqueDemand;
}

/**
 * @brief Maps the positive throttle percent to a motoring torque demand
 */
float mapThrottleToTorque(float throttle_percent) {
    if (throttle_percent < MIN_THROTTLE_PERCENT_FOR_TORQUE) {
        throttle_percent = 0;
    }
   
    float maxTorqueDemand = maxMotoringTorque();

    float scaledTorque = map_range_float(throttle_percent, MIN_THROTTLE_PERCENT_FOR_TORQUE, 100, 0, maxTorqueDemand);
    return scaledTorque; 
}

/**
 * @brief Maps the positive brake percent to a regen torque demand
 * @returns the regen torque in Nm (this is a positive value), see requestTorqueFromMC for details
 */
float mapBrakeToRegenTorque(float brake_percent) {
    float maxRegenTorqueDemand = maxRegenTorque();
    
    // if we have low brake pressure, work of off the brake angle as it gets very jittery otherwise
    // if (rearBrakePres < MIN_REGEN_REAR_BRAKE_PRESSURE) {
#ifdef USE_BRAKE_ANGLE_FOR_REGEN
    if (brake_percent < MIN_BRAKE_PERCENT_FOR_REGEN_TORQUE) {
        brake_percent = 0;
    }
    float scaledTorque = map_range_float(brake_percent, MIN_BRAKE_PERCENT_FOR_REGEN_TORQUE, MAX_BRAKE_PERCENT_FOR_REGEN_TORQUE, 0, maxRegenTorqueDemand);
    return scaledTorque;
#else
    float rearBrakePres = RearBrakePressure;
    float frontBrakePres = FrontBrakePressure;
    // }
    // (rear + psi_reqd) / (rear + psi_reqd + front) = pct
    // (rear + psi_reqd)  = pct * (rear + psi_reqd + front)
    // (1-pct)*(rear + psi_reqd) = pct * front
    // rear + psi_reqd = (pct * front) / (1-pct)
    // psi_reqd = (pct * front) / (1-pct) - rear
    float psi_reqd = DESIRED_REAR_BRAKE_BIAS_PCT * frontBrakePres / (1 - DESIRED_REAR_BRAKE_BIAS_PCT) - rearBrakePres;
    // from jeremy: Brake torque per wheel [Nm} = Pressure in circuit [Pa] * 4.489x10^-5 [m^3]
    float Pa_reqd = psi_reqd * PSI_2_PA; // psi to Pa
    float torque_reqd = Pa_reqd * 4.489e-5f; // m^3 to Nm
    // DEBUG_PRINT("T: %.3f, P: %.0f, F: %.0f, R: %.0f, psi_reqd: %.0f\n", torque_reqd, Pa_reqd, frontBrakePres, rearBrakePres, psi_reqd);
    
    torque_reqd = clip(torque_reqd, 0, maxRegenTorqueDemand);
    return torque_reqd;
#endif
}

/**
 * @brief Requests positive or negative torque from the motor controller. Goes out as a disable if torque is blocked
 * @param requestTorque The requested torque in Nm (this must be positive)
 * @param commandMode The command mode (MOTORING or REGEN)
 * @ret HAL_BUSY if it wasn't sent because the CAN queue is full, without waiting for it
 */
HAL_StatusTypeDef requestTorqueFromMC(float requestTorque, InvCommandMode_t commandMode) {
    if (requestTorque < 0) {
        ERROR_PRINT("Requested torque must be positive, to command regen torque set commandMode to REGEN\n");
        return HAL_ERROR;
    }

    float maxTorqueDemand = 0.1; // Cannot be 0 as this would default to the values in the CM200DZ eeprom. see page 89 of https://www.cascadiamotion.com/uploads/5/1/3/0/51309945/0a-0163-02_sw_user_manual.pdf
    switch (commandMode) {
        case MOTORING:
            requestTorque = requestTorque;
            maxTorqueDemand = maxMotoringTorque();
            break;
        case REGEN:
            requestTorque = -requestTorque;
            maxTorqueDemand = maxRegenTorque();
            break;
        default:
            ERROR_PRINT("Invalid command mode\n");
            return HAL_ERROR;
    }

    INV_Tractive_Power_kW = INV_DC_Bus_Voltage*INV_DC_Bus_Current*W_TO_KW; //V and I values are sent as V*10 and A*10
    if (uxQueueSpacesAvailable(CAN_Priority2_Queue) > 0) {
        sendCAN_VCU_INV_Power();
    }

    if (uxQueueSpacesAvailable(CAN_Priority0_Queue) == 0) {
        return HAL_BUSY;
    }

    // if torque limit is set to 0 then we use the default limits from the CM200DZ eeprom
    return sendCommandToMC(true, requestTorque, USE_INV_LIMITS ? INV_TORQUE_REGEN_LIMIT_ENABLED_VALUE: maxTorqueDemand,
                           MC_COMMAND_LOCK_TIMEOUT_MS);
}
