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
static void setReadingState(float tempC, bool valid);
static void tempSensorRecoverI2C(void);
static void handleOverTempWarning(float tempC, TickType_t now);

/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/

/*********************************************************************************************************************/
/*-------------------------------------------------Global variables--------------------------------------------------*/
/*********************************************************************************************************************/
// Cached reading state guarded by critical sections so getters and CAN publishes don't block on I2C
static volatile float lastTempC = 0.0f;
static volatile bool readingValid = false;
static volatile bool sensorInitialized = false;

// Last register read, kept for the getPduTemp CLI
static volatile uint16_t lastRawReg = 0U;
static volatile bool haveRaw = false;
static volatile bool haveReadStatus = false;
static volatile HAL_StatusTypeDef lastReadStatus = HAL_OK;
static volatile TickType_t lastRawTick = 0U;

/*********************************************************************************************************************/
/*------------------------------------------------Function Definition------------------------------------------------*/
/*********************************************************************************************************************/

// Convert the 16-bit Temp register word to C. 12-bit two's complement left-aligned in 16 bits, 0.0625 C/LSB
static float decodeRawTempC(uint16_t raw16)
{
    int16_t raw12 = ((int16_t)raw16) / 16;
    return (float)raw12 * P3T1755_TEMP_LSB_C;
}

static void recordRead(HAL_StatusTypeDef status, bool gotWord, uint16_t raw16)
{
    taskENTER_CRITICAL();
    lastReadStatus = status;
    haveReadStatus = true;
    if (gotWord)
    {
        lastRawReg = raw16;
        haveRaw = true;
        lastRawTick = xTaskGetTickCount();
    }
    taskEXIT_CRITICAL();
}

static void setReadingState(float tempC, bool valid)
{
    taskENTER_CRITICAL();
    if (valid)
    {
        lastTempC = tempC;
    }
    readingValid = valid;
    taskEXIT_CRITICAL();
}

static void tempSensorRecoverI2C(void)
{
    // Reset STM32 I2C1 peripheral to clear HAL_BUSY / bus-lockup states and force re-init
    HAL_I2C_DeInit(&hi2c1);
    MX_I2C1_Init();
    sensorInitialized = false;
    setReadingState(0.0f, false);
}

/**
 * @brief  Verify P3T1755 presence on I2C1 and apply default continuous-conversion config.
 * @retval HAL_OK on success, HAL_BUSY/HAL_ERROR if the sensor does not ACK or write fails.
 */
HAL_StatusTypeDef tempSensorInit(void)
{
    // Ping 7-bit address 0x48 (shifted left to 0x90 for STM32 HAL) and wait for an ACK on the 9th clock
    HAL_StatusTypeDef status = HAL_I2C_IsDeviceReady(&I2C_HANDLE,
                                                     P3T1755_I2C_ADDR_HAL,
                                                     2U,
                                                     TEMP_SENSOR_I2C_TIMEOUT_MS);
    if (status == HAL_BUSY)
    {
        ERROR_PRINT("I2C1 busy during P3T1755 init; resetting peripheral\n");
        tempSensorRecoverI2C();
        return HAL_BUSY;
    }
    if (status != HAL_OK)
    {
        ERROR_PRINT("P3T1755 temperature sensor not responding on I2C\n");
        return HAL_ERROR;
    }

    // Write Conf (0x01) explicitly so continuous 55 ms conversion is guaranteed even after a warm MCU reset (Datasheet Sec. 7.5.3, Table 13/19)
    uint8_t conf = P3T1755_CONF_DEFAULT;
    status = HAL_I2C_Mem_Write(&I2C_HANDLE,
                               P3T1755_I2C_ADDR_HAL,
                               P3T1755_REG_CONF,
                               I2C_MEMADD_SIZE_8BIT,
                               &conf,
                               sizeof(conf),
                               TEMP_SENSOR_I2C_TIMEOUT_MS);
    if (status == HAL_BUSY)
    {
        ERROR_PRINT("I2C1 busy writing P3T1755 config; resetting peripheral\n");
        tempSensorRecoverI2C();
        return HAL_BUSY;
    }
    if (status != HAL_OK)
    {
        ERROR_PRINT("Failed to configure P3T1755 config register\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

/**
 * @brief  Read and convert the P3T1755 Temp register (0x00) into degrees Celsius.
 * @param  tempC Output pointer for the converted temperature.
 * @retval HAL_OK on success, HAL_BUSY on bus lockup, HAL_ERROR on invalid input/frame/range or I2C failure.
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
        recordRead(status, false, 0U);
        return status;
    }

    // Temp is 12-bit two's complement left-aligned in 16 bits
    uint16_t rawWord = (uint16_t)(((uint16_t)raw[0] << 8U) | (uint16_t)raw[1]);

    // Lower 4 bits of Byte 2 are always 0 (Datasheet Table 17, p. 17); non-zero indicates bus corruption
    if ((raw[1] & 0x0FU) != 0U)
    {
        recordRead(HAL_ERROR, true, rawWord);
        return HAL_ERROR;
    }

    // Scale by 0.0625 C/LSB (Datasheet Table 29, p. 26) and enforce sensor operating bounds [-40, +125] C (Table 28, p. 26)
    float decodedTempC = decodeRawTempC(rawWord);
    if ((decodedTempC < P3T1755_MIN_TEMP_C) || (decodedTempC > P3T1755_MAX_TEMP_C))
    {
        recordRead(HAL_ERROR, true, rawWord);
        return HAL_ERROR;
    }

    recordRead(HAL_OK, true, rawWord);

    *tempC = decodedTempC;
    return HAL_OK;
}

/**
 * @brief  Atomically retrieve the latest cached board temperature and validity flag.
 * @param  tempC Output pointer written only when the cached reading is valid.
 * @retval true if a valid reading is available, false otherwise.
 */
bool tempSensorGetReading(float *tempC)
{
    bool valid = false;
    float cachedTemp = 0.0f;

    taskENTER_CRITICAL();
    valid = readingValid;
    cachedTemp = lastTempC;
    taskEXIT_CRITICAL();

    if (valid && (tempC != NULL))
    {
        *tempC = cachedTemp;
    }

    return valid;
}

/**
 * @brief  Snapshot of the last register read and cached state for the getPduTemp CLI command.
 */
void tempSensorGetDebug(TempSensorDebug_t *out)
{
    if (out == NULL)
    {
        return;
    }

    taskENTER_CRITICAL();
    uint16_t raw16 = lastRawReg;
    out->haveRaw = haveRaw;
    out->haveStatus = haveReadStatus;
    out->lastReadStatus = lastReadStatus;
    out->cachedC = lastTempC;
    out->cachedValid = readingValid;
    out->initialized = sensorInitialized;
    TickType_t tick = lastRawTick;
    taskEXIT_CRITICAL();

    out->rawReg = raw16;
    out->convertedC = haveRaw ? decodeRawTempC(raw16) : 0.0f;
    out->ageMs = haveRaw ? (uint32_t)((xTaskGetTickCount() - tick) * portTICK_PERIOD_MS) : 0U;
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

    TickType_t xLastWakeTime = xTaskGetTickCount();
    // Back-dated by one retry interval so the first init attempt happens on the first loop pass
    TickType_t lastInitRetryTick = xLastWakeTime - pdMS_TO_TICKS(TEMP_SENSOR_INIT_RETRY_INTERVAL_MS);
    TickType_t lastPublishTick = xLastWakeTime;
    TickType_t lastI2cErrorLogTick = xLastWakeTime;
    bool hasLoggedI2cError = false;
    bool hasPublished = false;
    uint8_t consecutiveReadErrors = 0U;

    while (1)
    {
        // Delay at the top of the loop so that:
        //  - the first I2C access is >= 100 ms after task start (P3T1755 needs 20 ms after power-up, Datasheet Sec. 7.3.1)
        //  - a pass never does both init and read, so the first read is >= 100 ms after init
        //    (first conversion takes 55 ms at Conf=0x28; Temp reads 0x0000 until then, Datasheet Sec. 7.5.2, Table 21)
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(TEMP_SENSOR_TASK_INTERVAL_MS));
        TickType_t now = xTaskGetTickCount();

        if (!sensorInitialized)
        {
            // Retry init every 5 s rather than spamming the I2C bus/console every 100 ms; never fault the PDU
            if ((now - lastInitRetryTick) >= pdMS_TO_TICKS(TEMP_SENSOR_INIT_RETRY_INTERVAL_MS))
            {
                sensorInitialized = (tempSensorInit() == HAL_OK);
                lastInitRetryTick = now;
                consecutiveReadErrors = 0U;
            }
        }
        else
        {
            float tempC = 0.0f;
            HAL_StatusTypeDef readStatus = tempSensorReadTempC(&tempC);
            if (readStatus == HAL_OK)
            {
                consecutiveReadErrors = 0U;
                setReadingState(tempC, true);
                hasLoggedI2cError = false;
                handleOverTempWarning(tempC, now);
            }
            else
            {
                // Invalidate cached reading so stale/zero data isn't published to CAN, and rate-limit error logs
                setReadingState(0.0f, false);
                consecutiveReadErrors++;

                if (!hasLoggedI2cError || (now - lastI2cErrorLogTick) >= pdMS_TO_TICKS(TEMP_SENSOR_I2C_ERROR_LOG_PERIOD_MS))
                {
                    ERROR_PRINT("Failed to read P3T1755 temperature\n");
                    lastI2cErrorLogTick = now;
                    hasLoggedI2cError = true;
                }

                // Recover I2C1 on bus lockup (HAL_BUSY) or 5 consecutive read failures, then back off to 5 s re-init
                if ((readStatus == HAL_BUSY) || (consecutiveReadErrors >= TEMP_SENSOR_MAX_CONSECUTIVE_ERRORS))
                {
                    tempSensorRecoverI2C();
                    consecutiveReadErrors = 0U;
                    lastInitRetryTick = now;
                }
            }
        }

        // Publish immediately on the first valid sample, then every 5000 ms to match PDU diagnostic publish cadence
        float publishTempC = 0.0f;
        if (tempSensorGetReading(&publishTempC) &&
            (!hasPublished || ((now - lastPublishTick) >= pdMS_TO_TICKS(TEMP_SENSOR_CAN_PUBLISH_INTERVAL_MS))))
        {
            PDU_Temp = publishTempC;
            if (sendCAN_PDU_Temperature() != HAL_OK)
            {
                ERROR_PRINT("Publish PDU temperature failed!\n");
            }
            hasPublished = true;
            lastPublishTick = now;
        }

        watchdogTaskCheckIn(TEMP_SENSOR_TASK_ID);
    }
}