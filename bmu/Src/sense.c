/**
  *****************************************************************************
  * @file    sense.c
  * @author  Richard Matthews
  * @brief   Module containing task to monitor ADC values: the rear brake
  * pressure and the BSPD current sensor
  *****************************************************************************
  */

#include "sense.h"
#include "bsp.h"
#include "bmu_can.h"
#include "bmu_dtc.h"
#include "canReceive.h"
#include "debug.h"
#include "mathUtils.h"
#include "FreeRTOS.h"
#include "task.h"
#include "watchdog.h"

#include <math.h>

#define SENSOR_TASK_PERIOD 100
#define BRAKE_PRESSURE_SEND_PERIOD 1000

// The BSPD has its own hall sensor on the HV cable. It trips in hardware, which can't tell when that sensor reads wrong,
// so compare it with the IVT shunt. The BSPD amplifier tops out at about 12 A and can't read regen, so both currents are
// limited to 0 to BSPD_COMPARE_MAX_AMPS first. Above that, this only checks that the BSPD sees a high current as well
#define BSPD_COMPARE_MAX_AMPS 10.0f
// TODO: tune on the car. The BSPD trips at about 7 A, and has to trip by 5 kW (about 10 A)
#define BSPD_MISMATCH_AMPS 1.0f
#define BSPD_COMPARE_SAMPLES 10     // Averaged over 1 s, as the IVT reading arrives a little later than ours
#define BSPD_MISMATCH_COUNT 3       // Averages in a row that have to be off before the warning
#define IVT_CURRENT_MAX_AGE_MS 500  // Don't compare with an older IVT reading

volatile uint32_t brakeAndHallAdcVals[BRAKE_HALL_ADC_CHANNEL_NUM] = {0};

HAL_StatusTypeDef sensorTaskInit()
{
#if IS_BOARD_F7
    if (HAL_ADC_Start_DMA(&BRAKE_ADC_HANDLE, (uint32_t *)brakeAndHallAdcVals, BRAKE_HALL_ADC_CHANNEL_NUM) != HAL_OK)
    {
        ERROR_PRINT("Failed to start Brake sensor ADC DMA conversions\n");
        Error_Handler();
        return HAL_ERROR;
    }

    if (HAL_TIM_Base_Start(&BRAKE_TIM_ADC_HANDLE) != HAL_OK)
    {
        ERROR_PRINT("Failed to start Brake sensor ADC DMA conversions\n");
        Error_Handler();
        return HAL_ERROR;
    }
#else
    // Init to full brake
    brakeAndHallAdcVals[BRAKE_HALL_ADC_CHANNEL_BRAKE] = BRAKE_ADC_MAX;
#endif

    return HAL_OK;
}

/**
 * Rear brake pressure in psi. Clamped to the sensor range, so a disconnected sensor reads 0 psi
 */
float getBrakePressurePsi(void)
{
    return map_range_float(brakeAndHallAdcVals[BRAKE_HALL_ADC_CHANNEL_BRAKE], BRAKE_ADC_MIN, BRAKE_ADC_MAX,
                           BRAKE_PSI_MIN, BRAKE_PSI_MAX);
}

/**
 * Pack current as the BSPD sees it. Reads 0 A in regen, and tops out at about 12 A
 */
float getBspdCurrentAmps(void)
{
    return brakeAndHallAdcVals[BRAKE_HALL_ADC_CHANNEL_HALL] * 3.3f / 4095.0f / BSPD_CURRENT_VOLTS_PER_AMP;
}

/**
 * Warn if the BSPD current sensor doesn't match the IVT shunt. Only a warning, the BSPD works without the firmware.
 * Call every SENSOR_TASK_PERIOD
 */
static void checkBspdCurrentSensor(void)
{
    static float ivtSum = 0.0f; // Running totals for the 1 s average
    static float bspdSum = 0.0f;
    static int samples = 0;
    static int mismatches = 0; // Averages in a row that were off

    // The hall sensor is on the car, not on the charge cart
    if (CHARGE_CART_MODE) {
        return;
    }

    IvtResultRecord_t ivt;
    ivtGetResult(IVT_RESULT_I, &ivt);
    if (ivt.frames == 0 || xTaskGetTickCount() - ivt.lastTick > pdMS_TO_TICKS(IVT_CURRENT_MAX_AGE_MS)) { // No fresh IVT
        ivtSum = 0.0f;
        bspdSum = 0.0f;
        samples = 0;
        mismatches = 0; // Start over once the IVT is back
        return;
    }

    // The IVT is mounted in reverse, so it reads negative when the pack discharges
    ivtSum += clip(-ivt.value, 0.0f, BSPD_COMPARE_MAX_AMPS);
    bspdSum += clip(getBspdCurrentAmps(), 0.0f, BSPD_COMPARE_MAX_AMPS);
    if (++samples < BSPD_COMPARE_SAMPLES) { // Keep adding up until there's 1 s of samples
        return;
    }

    const float ivtAmps = ivtSum / BSPD_COMPARE_SAMPLES; // What the BSPD should see
    const float bspdAmps = bspdSum / BSPD_COMPARE_SAMPLES; // What it does see
    ivtSum = 0.0f; // Clear the totals for the next second
    bspdSum = 0.0f;
    samples = 0;

    if (fabsf(bspdAmps - ivtAmps) <= BSPD_MISMATCH_AMPS) { // They agree, so the warning can be sent again
        mismatches = 0;
        return;
    }

    // Counting stops one past the limit, so the warning is only sent once until the sensors match again
    if (mismatches <= BSPD_MISMATCH_COUNT) {
        mismatches++;
    }
    if (mismatches == BSPD_MISMATCH_COUNT) { // Off for 3 averages in a row (3 s)
        ERROR_PRINT("BSPD current sensor reads %.1f A, but the IVT reads %.1f A (both limited to %.0f A)\n",
                    bspdAmps, ivtAmps, BSPD_COMPARE_MAX_AMPS);
        sendDTC_WARNING_BMU_BSPD_Current_Mismatch((uint32_t)(bspdAmps * 1000.0f));
    }
}

/**
 * Task to monitor ADC values: the rear brake pressure and the BSPD current sensor
 */
void sensorTask(void *pvParameters)
{
    
    if (registerTaskToWatch(BSPD_SENSE_TASK_ID, 2*pdMS_TO_TICKS(SENSOR_TASK_PERIOD), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register sensor task with watchdog!\n");
        Error_Handler();
    }

    if (sensorTaskInit() != HAL_OK) {
       ERROR_PRINT("Failed to init sensor task\n");
       Error_Handler();
    }

   TickType_t xLastWakeTime = xTaskGetTickCount();
   uint32_t msSinceBrakeSend = BRAKE_PRESSURE_SEND_PERIOD; // Send on the first pass
   while (1)
   {
      if (msSinceBrakeSend >= BRAKE_PRESSURE_SEND_PERIOD) { // Every 1 s, though the task runs every 100 ms
         msSinceBrakeSend = 0;
         BrakePressureBMU = getBrakePressurePsi();
         if (sendCAN_BMU_BrakePressure() != HAL_OK) {
            ERROR_PRINT("Failed to send brake value over CAN\n");
         }
      }
      msSinceBrakeSend += SENSOR_TASK_PERIOD;

      checkBspdCurrentSensor(); // Warns if the BSPD's current sensor disagrees with the IVT
      watchdogTaskCheckIn(3);
      vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(SENSOR_TASK_PERIOD));
   }
}
