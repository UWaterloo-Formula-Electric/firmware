/**
 *******************************************************************************
 * @file    tempSensor.c
 * @author	Arham
 * @date    Oct 2024
 * @brief   The driver for the temperature sensing chip (P3T1755DP/Q900Z)
 *
 ******************************************************************************
 */

#include "tempSensor.h"

#include "FreeRTOS.h"
#include "task.h"
#include "bsp.h"
#include "i2c.h"
#include "debug.h"
#include "controlStateMachine.h"
#include "pdu_can.h"
#include "pdu_dtc.h"
#include "watchdog.h"

/*********************************************************************************************************************/
/*------------------------------------------------Function Prototypes------------------------------------------------*/
/*********************************************************************************************************************/
static void handleOverTempWarning(float tempC, TickType_t now);

/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/

/*********************************************************************************************************************/
/*-------------------------------------------------Global variables--------------------------------------------------*/
/*********************************************************************************************************************/
// Cached reading state so getters and periodic CAN publishes don't block on I2C
static float lastTempC = 0.0f;
static bool readingValid = false;
static bool sensorInitialized = false;

/*********************************************************************************************************************/
/*------------------------------------------------Function Definition------------------------------------------------*/
/*********************************************************************************************************************/

/**
 * @brief  Verify P3T1755 presence on I2C1 and apply default continuous-conversion config.
 * @retval HAL_OK on success, HAL_ERROR if the sensor does not ACK or write fails.
 */
HAL_StatusTypeDef tempSensorInit(void)
{
    // Ping 7-bit address 0x48 (shifted left to 0x90 for STM32 HAL) and wait for an ACK on the 9th clock
    if (HAL_I2C_IsDeviceReady(&I2C_HANDLE, P3T1755_I2C_ADDR_HAL, 2U, TEMP_SENSOR_I2C_TIMEOUT_MS) != HAL_OK)
    {
        ERROR_PRINT("P3T1755 temperature sensor not responding on I2C\n");
        return HAL_ERROR;
    }

    // Write Conf (0x01) explicitly so continuous 55 ms conversion is guaranteed even after a warm MCU reset (Datasheet Sec. 7.5.3, Table 13/19)
    uint8_t conf = P3T1755_CONF_DEFAULT;
    if (HAL_I2C_Mem_Write(&I2C_HANDLE,
                          P3T1755_I2C_ADDR_HAL,
                          P3T1755_REG_CONF,
                          I2C_MEMADD_SIZE_8BIT,
                          &conf,
                          sizeof(conf),
                          TEMP_SENSOR_I2C_TIMEOUT_MS) != HAL_OK)
    {
        ERROR_PRINT("Failed to configure P3T1755 config register\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

/**
 * @brief  Read and convert the P3T1755 Temp register (0x00) into degrees Celsius.
 * @param  tempC Output pointer for the converted temperature.
 * @retval HAL_OK on success, HAL_ERROR or HAL status on invalid input / I2C failure.
 */
HAL_StatusTypeDef tempSensorReadTempC(float *tempC)
{
    if (tempC == NULL)
    {
        return HAL_ERROR;
    }

    // Sends [Addr+W, 0x00] -> Repeated START -> [Addr+R, raw[0], raw[1]] (Datasheet Fig. 19, p. 23)
    uint8_t raw[2] = {0};
    HAL_StatusTypeDef status = HAL_I2C_Mem_Read(&I2C_HANDLE,
                                                P3T1755_I2C_ADDR_HAL,
                                                P3T1755_REG_TEMP,
                                                I2C_MEMADD_SIZE_8BIT,
                                                raw,
                                                sizeof(raw),
                                                TEMP_SENSOR_I2C_TIMEOUT_MS);
    if (status != HAL_OK)
    {
        return status;
    }

    // Temp is 12-bit two's complement packed MSB-first: raw[0]=T11..T4, raw[1][7:4]=T3..T0, raw[1][3:0]=0 (Tables 16-17, p. 17)
    uint16_t raw12 = (uint16_t)(((uint16_t)raw[0] << 4U) | ((uint16_t)raw[1] >> 4U));
    if ((raw12 & 0x0800U) != 0U)
    {
        // Sign-extend bit 11 across bits [15:12] so negative temperatures stay negative when cast to int16_t
        raw12 |= 0xF000U;
    }

    // Scale by 0.0625 C/LSB (Datasheet Table 29, p. 26)
    *tempC = (float)(int16_t)raw12 * P3T1755_TEMP_LSB_C;
    return HAL_OK;
}

float tempSensorGetLastTempC(void)
{
    return lastTempC;
}

bool tempSensorIsReadingValid(void)
{
    return readingValid;
}

/**
 * @brief  Emit a rate-limited WARNING DTC and log on over-temperature with hysteresis (no PDU fault/shutdown).
 */
static void handleOverTempWarning(float tempC, TickType_t now)
{
    static bool overTempActive = false;
    static bool hasWarned = false;
    static TickType_t lastWarnTick = 0U;

    // Latch active at >= 80 C and only clear below 75 C (matching THIGH/TLOW defaults, p. 16) to avoid chatter
    if (tempC >= TEMP_SENSOR_WARNING_HIGH_C)
    {
        overTempActive = true;
    }
    else if (tempC < TEMP_SENSOR_WARNING_CLEAR_C)
    {
        overTempActive = false;
    }

    // Warn immediately on first crossing, then rate-limit to once every 60 s so CAN/UART aren't flooded
    if (overTempActive && (!hasWarned || (now - lastWarnTick) >= pdMS_TO_TICKS(TEMP_SENSOR_WARNING_DTC_PERIOD_MS)))
    {
        ERROR_PRINT("PDU board temperature warning: %.2f C\n", tempC);
        sendDTC_WARNING_PDU_Board_Overheat();
        lastWarnTick = now;
        hasWarned = true;
    }
}

/*********************************************************************************************************************/
/*-------------------------------------------------------Task--------------------------------------------------------*/
/*********************************************************************************************************************/

void tempSensorTask(void *pvParameters)
{
    (void)pvParameters;

    // Watchdog requires a check-in within 2x the task period (200 ms); short I2C timeouts keep us well under this limit
    if (registerTaskToWatch(TEMP_SENSOR_TASK_ID, 2U * pdMS_TO_TICKS(TEMP_SENSOR_TASK_INTERVAL_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register temp sensor task with watchdog!\n");
        Error_Handler();
    }

    // P3T1755 needs up to 20 ms after VCC >= VPOR before recognizing I2C commands (Datasheet Sec. 7.3.1, p. 5 & Table 29, p. 27)
    vTaskDelay(pdMS_TO_TICKS(TEMP_SENSOR_POWERUP_DELAY_MS));
    sensorInitialized = (tempSensorInit() == HAL_OK);
    watchdogTaskCheckIn(TEMP_SENSOR_TASK_ID);

    TickType_t xLastWakeTime = xTaskGetTickCount();
    TickType_t lastInitRetryTick = xLastWakeTime;
    TickType_t lastPublishTick = xLastWakeTime;
    TickType_t lastI2cErrorLogTick = xLastWakeTime;
    bool hasLoggedI2cError = false;

    while (1)
    {
        TickType_t now = xTaskGetTickCount();

        if (!sensorInitialized)
        {
            // Retry init every 5 s rather than spamming the I2C bus/console every 100 ms; never fault the PDU
            if ((now - lastInitRetryTick) >= pdMS_TO_TICKS(TEMP_SENSOR_INIT_RETRY_INTERVAL_MS))
            {
                sensorInitialized = (tempSensorInit() == HAL_OK);
                lastInitRetryTick = now;
            }
        }
        else
        {
            float tempC = 0.0f;
            if (tempSensorReadTempC(&tempC) == HAL_OK)
            {
                lastTempC = tempC;
                readingValid = true;
                hasLoggedI2cError = false;
                handleOverTempWarning(tempC, now);
            }
            else
            {
                // Invalidate cached reading so stale/zero data isn't published to CAN, and rate-limit error logs
                readingValid = false;
                if (!hasLoggedI2cError || (now - lastI2cErrorLogTick) >= pdMS_TO_TICKS(TEMP_SENSOR_I2C_ERROR_LOG_PERIOD_MS))
                {
                    ERROR_PRINT("Failed to read P3T1755 temperature\n");
                    lastI2cErrorLogTick = now;
                    hasLoggedI2cError = true;
                }
            }
        }

        // Publish PDU_Temp to CAN every 5000 ms to match the PDU's other diagnostic publish periods
        if ((now - lastPublishTick) >= pdMS_TO_TICKS(TEMP_SENSOR_CAN_PUBLISH_INTERVAL_MS))
        {
            if (readingValid)
            {
                PDU_Temp = lastTempC;
                if (sendCAN_PDU_Temperature() != HAL_OK)
                {
                    ERROR_PRINT("Publish PDU temperature failed!\n");
                }
            }
            lastPublishTick = now;
        }

        watchdogTaskCheckIn(TEMP_SENSOR_TASK_ID);
        // vTaskDelayUntil maintains a fixed 100 ms cadence regardless of how long I2C/CAN took
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(TEMP_SENSOR_TASK_INTERVAL_MS));
    }
}