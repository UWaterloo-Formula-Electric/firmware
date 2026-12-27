/**
 *******************************************************************************
 * @file    wheelSpeed.c
 * @brief   Wheel speed from the 4 hall effect sensors on the 2027 VCU
 * @details wheelSpeedTask samples all 4 wheels, stores them for other tasks
 *          (getWheelSpeeds) and publishes them over CAN (WheelSpeedKPH).
 *          The sampling functions are not implemented yet and return 0, see
 *          WHEEL_SPEED_SAMPLING_READY. The task is created in the .ioc, the timer
 *          handles and channels are defined in bsp.h
 *
 ******************************************************************************
 */

#include "wheelSpeed.h"
#include "FreeRTOS.h"
#include "task.h"
#include "bsp.h"
#include "debug.h"
#include "watchdog.h"
#include "wheelConstants.h"
#include "vcu_F7_can.h"

#define WHEEL_SPEED_TASK_ID 5
#define WHEEL_SPEED_TASK_PERIOD_MS 10
#define WHEEL_SPEED_WATCHDOG_PERIOD_MULTIPLIER 5

// These are wheel speeds, so no gear ratio (unlike RPM_TO_KPH, which is for motor speed)
#define M_PER_S_TO_KPH 3.6f
#define WHEEL_RADS_TO_KPH(rads) ((rads) * ((float)WHEEL_DIAMETER_M / 2.0f) * M_PER_S_TO_KPH)

// Latest speeds, only written by wheelSpeedTask. Read through getWheelSpeeds
static WheelSpeeds_t wheelSpeeds = {0};

static float sampleWheelSpeedFL(void)
{
    // TODO: 2027 VCU: sample the front left hall effect (WS_FRONT_TIM_HANDLE, WS_FL_TIM_CHANNEL, PE11)
    return 0.0f;
}

static float sampleWheelSpeedFR(void)
{
    // TODO: 2027 VCU: sample the front right hall effect (WS_FRONT_TIM_HANDLE, WS_FR_TIM_CHANNEL, PE9)
    return 0.0f;
}

static float sampleWheelSpeedRL(void)
{
    // TODO: 2027 VCU: sample the rear left hall effect (WS_REAR_TIM_HANDLE, WS_RL_TIM_CHANNEL, PA7)
    return 0.0f;
}

static float sampleWheelSpeedRR(void)
{
    // TODO: 2027 VCU: sample the rear right hall effect (WS_REAR_TIM_HANDLE, WS_RR_TIM_CHANNEL, PA6)
    return 0.0f;
}

void getWheelSpeeds(WheelSpeeds_t *speedsOut)
{
    // Stops wheelSpeedTask updating the speeds halfway through the copy
    taskENTER_CRITICAL();
    *speedsOut = wheelSpeeds;
    taskEXIT_CRITICAL();
}

static void publishWheelSpeeds(const WheelSpeeds_t *speeds)
{
#if WHEEL_SPEED_SAMPLING_READY
    FLSpeedKPH = WHEEL_RADS_TO_KPH(speeds->FL);
    FRSpeedKPH = WHEEL_RADS_TO_KPH(speeds->FR);
    RLSpeedKPH = WHEEL_RADS_TO_KPH(speeds->RL);
    RRSpeedKPH = WHEEL_RADS_TO_KPH(speeds->RR);
    if (sendCAN_WheelSpeedKPH() != HAL_OK) {
        ERROR_PRINT("Failed to send wheel speeds\n");
    }
#else
    (void)speeds;
#endif
}

void wheelSpeedTask(void const *argument)
{
    if (registerTaskToWatch(WHEEL_SPEED_TASK_ID,
                            WHEEL_SPEED_WATCHDOG_PERIOD_MULTIPLIER * pdMS_TO_TICKS(WHEEL_SPEED_TASK_PERIOD_MS),
                            false, NULL) != HAL_OK)
    {
        ERROR_PRINT("ERROR: Failed to register wheel speed task with watchdog\n");
        Error_Handler();
    }

    TickType_t xLastWakeTime = xTaskGetTickCount();
    while (1)
    {
        WheelSpeeds_t sample = {
            .FL = sampleWheelSpeedFL(),
            .FR = sampleWheelSpeedFR(),
            .RL = sampleWheelSpeedRL(),
            .RR = sampleWheelSpeedRR(),
        };

        taskENTER_CRITICAL();
        wheelSpeeds = sample;
        taskEXIT_CRITICAL();

        publishWheelSpeeds(&sample);

        watchdogTaskCheckIn(WHEEL_SPEED_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(WHEEL_SPEED_TASK_PERIOD_MS));
    }
}
