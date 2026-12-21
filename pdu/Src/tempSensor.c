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
#include "lvMeasure.h"

/*********************************************************************************************************************/
/*------------------------------------------------Function Prototypes------------------------------------------------*/
/*********************************************************************************************************************/
static void setReadingState(float tempC, bool valid);
static void tempSensorRecoverI2C(void);
static void handleOverTempWarning(float tempC, TickType_t now);
static bool processNtcs(TickType_t now);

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

typedef struct {
    const char *label;
    PDU_ADC1_Channels_t adcChannel;
    NtcCfg_t cfg;
    float warnC;
    float criticalC;
    bool enabled;
    bool optional;      // the board may run without it, see NTC_PACK_OPTIONAL
} BoardNtcCfg_t;

typedef struct {
    NtcFilter_t filter;
    NtcReading_t reading;
    bool warnActive;
    bool criticalActive;
    bool faultActive;
    bool everValid;         // has given a valid reading since boot
    uint8_t faultCycles;
    TickType_t lastCriticalTick;
} BoardNtcState_t;

// On the board: Murata NCU18XH103F60RB (10 k, B25/85 3434 K), 10 k pull-ups to VREF+.
// Pack thermistor (J3 pins 19/20, R907 10 k 0.1 % pull-up): TDK B57861S0103F040 (10 k 1 %, R/T curve 8016, B25/100
// 3988 K), converted with TDK's R/T table. The pack temperature protection in powerSupervisor.c uses this reading, so
// a different thermistor on the pack needs its own values here.
static const BoardNtcCfg_t BOARD_NTC_CFG[NUM_BOARD_NTCS] = {
    [BoardNtc_FET_D]   = {"fet_d",   NTC_FET_D_Channel,   {10000.0f, 10000.0f, 3434.0f, NULL}, NTC_FET_WARN_C,     NTC_FET_CRITICAL_C, NTC_FET_D_ENABLED, false},
    [BoardNtc_FET_B]   = {"fet_b",   NTC_FET_B_Channel,   {10000.0f, 10000.0f, 3434.0f, NULL}, NTC_FET_WARN_C,     NTC_FET_CRITICAL_C, NTC_FET_B_ENABLED, false},
    [BoardNtc_Charger] = {"charger", NTC_Charger_Channel, {10000.0f, 10000.0f, 3434.0f, NULL}, NTC_CHARGER_WARN_C, NTC_CHARGER_CRITICAL_C, NTC_CHARGER_ENABLED, false},
    [BoardNtc_Pack]    = {"pack",    Lipo_Therm_Channel,  {10000.0f, 10000.0f, 3988.0f, &NTC_RT_TDK_8016}, NTC_PACK_WARN_C, NTC_PACK_CRITICAL_C, NTC_PACK_ENABLED, NTC_PACK_OPTIONAL},
};

static BoardNtcState_t ntcState[NUM_BOARD_NTCS];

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
    // Reset STM32 I2C1 peripheral to clear HAL_BUSY / bus-lockup states and force re-init.
    // Same steps as MX_I2C1_Init() (hi2c1.Init still holds its settings), but without its Error_Handler() calls:
    // a temperature sensor must never be able to put the PDU into its critical failure state.
    (void)HAL_I2C_DeInit(&hi2c1);
    if ((HAL_I2C_Init(&hi2c1) != HAL_OK) ||
        (HAL_I2CEx_ConfigAnalogFilter(&hi2c1, I2C_ANALOGFILTER_ENABLE) != HAL_OK) ||
        (HAL_I2CEx_ConfigDigitalFilter(&hi2c1, 0) != HAL_OK))
    {
        ERROR_PRINT("I2C1 re-init failed\n");   // tried again with the next recovery
    }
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

static void sendNtcWarnDtc(BoardNtc_t ntc)
{
    switch (ntc)
    {
        case BoardNtc_FET_D:
        case BoardNtc_FET_B:    sendDTC_WARNING_PDU_FET_Temp_High(); break;
        case BoardNtc_Charger:  sendDTC_WARNING_PDU_Charger_Temp_High(); break;
        case BoardNtc_Pack:     sendDTC_WARNING_PDU_Pack_Temp_High(); break;
        default: break;
    }
}

static void sendNtcCriticalDtc(BoardNtc_t ntc)
{
    switch (ntc)
    {
        case BoardNtc_FET_D:
        case BoardNtc_FET_B:    sendDTC_CRITICAL_PDU_FET_Temp_Critical(); break;
        case BoardNtc_Charger:  sendDTC_CRITICAL_PDU_Charger_Temp_Critical(); break;
        case BoardNtc_Pack:     sendDTC_CRITICAL_PDU_Pack_Temp_Critical(PS_PACK_TEMP_HOT); break;
        default: break;
    }
}

// Warn once per excursion, critical on a rate limit while above the limit (same idea as the BMU cell temps)
static void checkNtcLimits(BoardNtc_t ntc, float tempC, TickType_t now)
{
    BoardNtcState_t *state = &ntcState[ntc];
    const BoardNtcCfg_t *cfg = &BOARD_NTC_CFG[ntc];

    if (tempC >= cfg->warnC)
    {
        if (!state->warnActive)
        {
            ERROR_PRINT("%s temperature warning: %.2f C\n", cfg->label, tempC);
            sendNtcWarnDtc(ntc);
            state->warnActive = true;
        }
    }
    else if (tempC < (cfg->warnC - NTC_HYSTERESIS_C))
    {
        state->warnActive = false;
    }

    if (tempC >= cfg->criticalC)
    {
        if (!state->criticalActive || ((now - state->lastCriticalTick) >= pdMS_TO_TICKS(NTC_CRITICAL_DTC_PERIOD_MS)))
        {
            ERROR_PRINT("%s temperature critical: %.2f C\n", cfg->label, tempC);
            sendNtcCriticalDtc(ntc);
            state->lastCriticalTick = now;
        }
        state->criticalActive = true;
    }
    else if (tempC < (cfg->criticalC - NTC_HYSTERESIS_C))
    {
        state->criticalActive = false;
    }
}

/*
 * Is a pack reading of tempC believable? Only readings below freezing are questioned, see NTC_PACK_COLD_CHECK_BELOW_C.
 * The reference is the coldest valid sensor on the board: the three board thermistors (already updated in this pass,
 * the pack is the last entry) and the P3T1755. With no reference at all a cold reading cannot be confirmed.
 */
static bool packReadingPlausible(float tempC)
{
    bool haveBoard = false;
    float boardMinC = 0.0f;
    for (uint8_t i = 0U; i < BoardNtc_Pack; i++)
    {
        const NtcReading_t *reading = &ntcState[i].reading;
        if (reading->enabled && reading->valid && (!haveBoard || (reading->tempC < boardMinC)))
        {
            boardMinC = reading->tempC;
            haveBoard = true;
        }
    }

    float boardC = 0.0f;
    if (tempSensorGetReading(&boardC) && (!haveBoard || (boardC < boardMinC)))
    {
        boardMinC = boardC;
        haveBoard = true;
    }

    return ntcColdReadingPlausible(tempC, NTC_PACK_COLD_CHECK_BELOW_C, haveBoard, boardMinC, NTC_PACK_MAX_BELOW_BOARD_C);
}

// Returns false while there is no ADC data to work with (the readings are then left alone, or marked invalid)
static bool processNtcs(TickType_t now)
{
    static uint8_t adcInvalidCycles = 0U;

    // ADC1 is run by lvMeasure.c. While it has no fresh data (start-up, or it is being restarted) the counts are
    // old: no decisions on them, and after a second the temperatures are no longer offered as valid.
    if (!lvAdcDataValid())
    {
        if (adcInvalidCycles < NTC_ADC_INVALID_CYCLES)
        {
            adcInvalidCycles++;
        }
        else
        {
            for (uint8_t i = 0U; i < NUM_BOARD_NTCS; i++)
            {
                taskENTER_CRITICAL();
                ntcState[i].reading.valid = false;
                taskEXIT_CRITICAL();
                ntcFilterReset(&ntcState[i].filter);
            }
        }
        return false;
    }
    adcInvalidCycles = 0U;

    for (uint8_t i = 0U; i < NUM_BOARD_NTCS; i++)
    {
        BoardNtcState_t *state = &ntcState[i];
        const BoardNtcCfg_t *cfg = &BOARD_NTC_CFG[i];

        if (!cfg->enabled)
        {
            state->reading.label = cfg->label;
            state->reading.enabled = false;
            continue;
        }
        state->reading.enabled = true;

        uint16_t raw = lvGetAdcRaw(cfg->adcChannel);
        float ohms = 0.0f;
        float tempC = 0.0f;
        NtcStatus_t status = ntcCountsToOhms(&cfg->cfg, raw, &ohms);
        if (status == NTC_OK)
        {
            status = ntcCountsToTemp(&cfg->cfg, raw, &tempC);
        }
        if ((status == NTC_OK) && (i == (uint8_t)BoardNtc_Pack) && !packReadingPlausible(tempC))
        {
            status = NTC_OPEN;      // an open input with some leakage on it, not a pack that cold
        }

        if (status == NTC_OK)
        {
            float filteredC = ntcFilterUpdate(&state->filter, tempC);
            state->faultCycles = 0U;
            state->faultActive = false;
            state->everValid = true;
            checkNtcLimits((BoardNtc_t)i, filteredC, now);

            taskENTER_CRITICAL();
            state->reading.tempC = filteredC;
            state->reading.valid = true;
            state->reading.notFitted = false;
            taskEXIT_CRITICAL();
        }
        else
        {
            // An optional thermistor that has never given a reading is most likely not plugged in. It is reported
            // like any other sensor fault (its protection is missing), only the wording says what to look for.
            bool notFitted = cfg->optional && (status == NTC_OPEN) && !state->everValid;

            if (state->faultCycles < NTC_FAULT_DEBOUNCE_CYCLES)
            {
                state->faultCycles++;
            }
            if ((state->faultCycles >= NTC_FAULT_DEBOUNCE_CYCLES) && !state->faultActive)
            {
                if (notFitted)
                {
                    ERROR_PRINT("%s thermistor not detected (open since boot): its limits are NOT checked\n", cfg->label);
                }
                else
                {
                    ERROR_PRINT("%s NTC %s\n", cfg->label, (status == NTC_OPEN) ? "open" : "short");
                }
                sendDTC_WARNING_PDU_NTC_Sensor_Fault();
                state->faultActive = true;
                ntcFilterReset(&state->filter);
                state->warnActive = false;
                state->criticalActive = false;

                taskENTER_CRITICAL();
                state->reading.valid = false;
                taskEXIT_CRITICAL();
            }

            taskENTER_CRITICAL();
            state->reading.notFitted = notFitted;
            taskEXIT_CRITICAL();
        }

        taskENTER_CRITICAL();
        state->reading.label = cfg->label;
        state->reading.raw = raw;
        state->reading.ohms = ohms;
        state->reading.status = status;
        taskEXIT_CRITICAL();
    }
    return true;
}

bool tempSensorGetNtc(BoardNtc_t ntc, NtcReading_t *out)
{
    if ((ntc >= NUM_BOARD_NTCS) || (out == NULL))
    {
        return false;
    }

    taskENTER_CRITICAL();
    *out = ntcState[ntc].reading;
    taskEXIT_CRITICAL();
    return out->valid;
}

static void publishNtcTemps(void)
{
    NtcReading_t reading;
    uint16_t faultFlags = 0U;
    float temps[BoardNtc_Pack] = {0.0f};

    for (uint8_t i = 0U; i < BoardNtc_Pack; i++)
    {
        if (tempSensorGetNtc((BoardNtc_t)i, &reading))
        {
            temps[i] = reading.tempC;
        }
        else
        {
            temps[i] = -100.0f;
            if (reading.enabled)
            {
                faultFlags |= (uint16_t)(1U << i);
            }
        }
    }
    // The pack temperature itself goes out in PDU_Lipo_Info (LIPO_Temp, lvMeasure.c)
    if (!tempSensorGetNtc(BoardNtc_Pack, &reading) && reading.enabled)
    {
        faultFlags |= (uint16_t)(1U << BoardNtc_Pack);
    }

    Temp_NTC_FET_D = temps[BoardNtc_FET_D];
    Temp_NTC_FET_B = temps[BoardNtc_FET_B];
    Temp_NTC_Charger = temps[BoardNtc_Charger];
    Temp_NTC_Fault_Flags = faultFlags;
    if (sendCAN_PDU_Board_Temps() != HAL_OK)
    {
        ERROR_PRINT("Publish PDU board temps failed!\n");
    }
}

/*********************************************************************************************************************/
/*-------------------------------------------------------Task--------------------------------------------------------*/
/*********************************************************************************************************************/

void tempSensorTask(void *pvParameters)
{
    (void)pvParameters;

    if (registerTaskToWatch(TEMP_SENSOR_TASK_ID, pdMS_TO_TICKS(TEMP_SENSOR_WATCHDOG_TIMEOUT_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("Failed to register temp sensor task with watchdog!\n");
        Error_Handler();
    }

    TickType_t xLastWakeTime = xTaskGetTickCount();
    // Back-dated by one retry interval so the first init attempt happens on the first loop pass
    TickType_t lastInitRetryTick = xLastWakeTime - pdMS_TO_TICKS(TEMP_SENSOR_INIT_RETRY_INTERVAL_MS);
    TickType_t lastPublishTick = xLastWakeTime;
    TickType_t lastNtcPublishTick = xLastWakeTime;
    TickType_t lastI2cErrorLogTick = xLastWakeTime;
    bool hasLoggedI2cError = false;
    bool hasPublished = false;
    bool hasPublishedNtcs = false;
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

        bool ntcsProcessed = processNtcs(now);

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

        // The thermistors do not depend on the I2C sensor: same cadence, on their own timer
        if ((!hasPublishedNtcs && ntcsProcessed) ||
            ((now - lastNtcPublishTick) >= pdMS_TO_TICKS(TEMP_SENSOR_CAN_PUBLISH_INTERVAL_MS)))
        {
            hasPublishedNtcs = true;
            lastNtcPublishTick = now;
            publishNtcTemps();
        }

        watchdogTaskCheckIn(TEMP_SENSOR_TASK_ID);
    }
}