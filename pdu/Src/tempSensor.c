/**
 *******************************************************************************
 * @file    tempSensor.c
 * @author	Arham/Harry/Ayaan/Emad
 * @date    Dec 2026
 *
 * Reads the board sensor (P3T1755, on I2C) and the four thermistors (on ADC1), see tempSensor.h.
 * Nothing in here can fault the PDU, a sensor that stops working is only reported.
 *******************************************************************************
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

typedef struct {
    const char *label;
    PDU_ADC1_Channels_t adcChannel;
    NtcCfg_t thermistor;
    float warnC;
    float criticalC;
    bool enabled;
    bool optional;          // see NTC_PACK_OPTIONAL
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

// {pull-up, resistance at 25 C, beta, table}. The first three are Murata NCU18XH103F60RB, the pack is TDK B57861S0103F040
static const BoardNtcCfg_t BOARD_NTC_CFG[NUM_BOARD_NTCS] = {
    [BoardNtc_FET_D]   = {"fet_d",   NTC_FET_D_Channel,   {10000.0f, 10000.0f, 3434.0f, NULL}, NTC_FET_WARN_C, NTC_FET_CRITICAL_C, NTC_FET_D_ENABLED, false},
    [BoardNtc_FET_B]   = {"fet_b",   NTC_FET_B_Channel,   {10000.0f, 10000.0f, 3434.0f, NULL}, NTC_FET_WARN_C, NTC_FET_CRITICAL_C, NTC_FET_B_ENABLED, false},
    [BoardNtc_Charger] = {"charger", NTC_Charger_Channel, {10000.0f, 10000.0f, 3434.0f, NULL}, NTC_CHARGER_WARN_C, NTC_CHARGER_CRITICAL_C, NTC_CHARGER_ENABLED, false},
    [BoardNtc_Pack]    = {"pack",    Lipo_Therm_Channel,  {10000.0f, 10000.0f, 3988.0f, &NTC_RT_TDK_8016}, NTC_PACK_WARN_C, NTC_PACK_CRITICAL_C, NTC_PACK_ENABLED, NTC_PACK_OPTIONAL},
};

static BoardNtcState_t ntcState[NUM_BOARD_NTCS];

// Board sensor state, read by other tasks
static volatile float lastTempC = 0.0f;
static volatile bool readingValid = false;
static volatile bool sensorInitialized = false;

// Last register read, for the getPduTemp CLI
static volatile uint16_t lastRawReg = 0;
static volatile bool haveRaw = false;
static volatile bool haveReadStatus = false;
static volatile HAL_StatusTypeDef lastReadStatus = HAL_OK;
static volatile TickType_t lastRawTick = 0;

static float decodeRawTempC(uint16_t raw)
{
    return ((int16_t)raw / 16) * P3T1755_TEMP_LSB_C;    // signed 12 bit value in the upper bits
}

static void recordRead(HAL_StatusTypeDef status, bool gotRaw, uint16_t raw)
{
    taskENTER_CRITICAL();
    lastReadStatus = status;
    haveReadStatus = true;
    if (gotRaw) {
        lastRawReg = raw;
        haveRaw = true;
        lastRawTick = xTaskGetTickCount();
    }
    taskEXIT_CRITICAL();
}

static void setReadingState(float tempC, bool valid)
{
    taskENTER_CRITICAL();
    if (valid) {
        lastTempC = tempC;
    }
    readingValid = valid;
    taskEXIT_CRITICAL();
}

// Resets I2C1 to clear a stuck bus. Not MX_I2C1_Init() because that calls Error_Handler() if it fails
static void tempSensorRecoverI2C(void)
{
    HAL_I2C_DeInit(&I2C_HANDLE);
    if ((HAL_I2C_Init(&I2C_HANDLE) != HAL_OK) ||
        (HAL_I2CEx_ConfigAnalogFilter(&I2C_HANDLE, I2C_ANALOGFILTER_ENABLE) != HAL_OK) ||
        (HAL_I2CEx_ConfigDigitalFilter(&I2C_HANDLE, 0) != HAL_OK)) {
        ERROR_PRINT("I2C1 re-init failed\n");
    }
    sensorInitialized = false;
    setReadingState(0.0f, false);
}

HAL_StatusTypeDef tempSensorInit(void)
{
    HAL_StatusTypeDef status = HAL_I2C_IsDeviceReady(&I2C_HANDLE, P3T1755_I2C_ADDR_HAL, 2, TEMP_SENSOR_I2C_TIMEOUT_MS);
    if (status == HAL_BUSY) {    // bus is stuck
        ERROR_PRINT("I2C1 busy during P3T1755 init; resetting peripheral\n");
        tempSensorRecoverI2C();
        return HAL_BUSY;
    }
    if (status != HAL_OK) {
        ERROR_PRINT("P3T1755 temperature sensor not responding on I2C\n");
        return HAL_ERROR;
    }

    uint8_t conf = P3T1755_CONF_DEFAULT;    // written every time because the sensor keeps its config if only the MCU resets
    status = HAL_I2C_Mem_Write(&I2C_HANDLE, P3T1755_I2C_ADDR_HAL, P3T1755_REG_CONF, I2C_MEMADD_SIZE_8BIT,
                               &conf, sizeof(conf), TEMP_SENSOR_I2C_TIMEOUT_MS);
    if (status == HAL_BUSY) {
        ERROR_PRINT("I2C1 busy writing P3T1755 config; resetting peripheral\n");
        tempSensorRecoverI2C();
        return HAL_BUSY;
    }
    if (status != HAL_OK) {
        ERROR_PRINT("Failed to configure P3T1755 config register\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

HAL_StatusTypeDef tempSensorReadTempC(float *tempC)
{
    if (tempC == NULL) {
        return HAL_ERROR;
    }

    uint8_t data[2] = {0};
    HAL_StatusTypeDef status = HAL_I2C_Mem_Read(&I2C_HANDLE, P3T1755_I2C_ADDR_HAL, P3T1755_REG_TEMP, I2C_MEMADD_SIZE_8BIT,
                                                data, sizeof(data), TEMP_SENSOR_I2C_TIMEOUT_MS);
    if (status != HAL_OK) {
        recordRead(status, false, 0);
        return status;
    }

    uint16_t raw = (data[0] << 8) | data[1];
    float decodedC = decodeRawTempC(raw);
    bool corrupted = (raw & 0x0F) != 0;    // the lower 4 bits are always 0
    bool outOfRange = (decodedC < P3T1755_MIN_TEMP_C) || (decodedC > P3T1755_MAX_TEMP_C);
    if (corrupted || outOfRange) {
        recordRead(HAL_ERROR, true, raw);
        return HAL_ERROR;
    }

    recordRead(HAL_OK, true, raw);
    *tempC = decodedC;
    return HAL_OK;
}

bool tempSensorGetReading(float *tempC)
{
    taskENTER_CRITICAL();
    bool valid = readingValid;
    float cachedC = lastTempC;
    taskEXIT_CRITICAL();

    if (valid && (tempC != NULL)) {
        *tempC = cachedC;
    }
    return valid;
}

void tempSensorGetDebug(TempSensorDebug_t *out)
{
    if (out == NULL) {
        return;
    }

    taskENTER_CRITICAL();
    out->haveRaw = haveRaw;
    out->rawReg = lastRawReg;
    out->haveStatus = haveReadStatus;
    out->lastReadStatus = lastReadStatus;
    out->cachedC = lastTempC;
    out->cachedValid = readingValid;
    out->initialized = sensorInitialized;
    TickType_t readTick = lastRawTick;
    taskEXIT_CRITICAL();

    out->convertedC = out->haveRaw ? decodeRawTempC(out->rawReg) : 0.0f;
    out->ageMs = out->haveRaw ? ((xTaskGetTickCount() - readTick) * portTICK_PERIOD_MS) : 0;
}

static void handleOverTempWarning(float tempC, TickType_t now)
{
    static bool overTempActive = false;
    static bool hasWarned = false;
    static TickType_t lastWarnTick = 0;

    if (tempC >= TEMP_SENSOR_WARNING_HIGH_C) {
        overTempActive = true;
    } else if (tempC < TEMP_SENSOR_WARNING_CLEAR_C) {    // has to cool down a bit first so it doesn't flicker
        overTempActive = false;
    }

    // Warn right away the first time, then at most once a minute
    if (overTempActive && (!hasWarned || ((now - lastWarnTick) >= pdMS_TO_TICKS(TEMP_SENSOR_WARNING_DTC_PERIOD_MS)))) {
        ERROR_PRINT("PDU board temperature warning: %.2f C\n", tempC);
        sendDTC_WARNING_PDU_Board_Overheat();
        lastWarnTick = now;
        hasWarned = true;
    }
}

// Sets up the board sensor if needed, otherwise reads it. Never both in one cycle, its first conversion takes 55 ms
static void updateBoardSensor(TickType_t now)
{
    static bool initTried = false;
    static bool errorLogged = false;
    static TickType_t lastInitTick = 0;
    static TickType_t lastErrorLogTick = 0;
    static uint8_t readErrors = 0;

    if (!sensorInitialized) {
        if (!initTried || ((now - lastInitTick) >= pdMS_TO_TICKS(TEMP_SENSOR_INIT_RETRY_INTERVAL_MS))) {    // retry every 5 s
            sensorInitialized = (tempSensorInit() == HAL_OK);
            initTried = true;
            lastInitTick = now;
            readErrors = 0;
        }
        return;
    }

    float tempC = 0.0f;
    HAL_StatusTypeDef status = tempSensorReadTempC(&tempC);
    if (status == HAL_OK) {
        readErrors = 0;
        errorLogged = false;
        setReadingState(tempC, true);
        handleOverTempWarning(tempC, now);
        return;
    }

    setReadingState(0.0f, false);
    readErrors++;
    if (!errorLogged || ((now - lastErrorLogTick) >= pdMS_TO_TICKS(TEMP_SENSOR_I2C_ERROR_LOG_PERIOD_MS))) {    // don't flood the UART
        ERROR_PRINT("Failed to read P3T1755 temperature\n");
        lastErrorLogTick = now;
        errorLogged = true;
    }
    if ((status == HAL_BUSY) || (readErrors >= TEMP_SENSOR_MAX_CONSECUTIVE_ERRORS)) {    // bus is stuck, or it keeps failing
        tempSensorRecoverI2C();
        readErrors = 0;
        lastInitTick = now;
    }
}

static void sendNtcWarnDtc(BoardNtc_t ntc)
{
    switch (ntc) {
        case BoardNtc_FET_D:
        case BoardNtc_FET_B:    sendDTC_WARNING_PDU_FET_Temp_High(); break;
        case BoardNtc_Charger:  sendDTC_WARNING_PDU_Charger_Temp_High(); break;
        case BoardNtc_Pack:     sendDTC_WARNING_PDU_Pack_Temp_High(); break;
        default: break;
    }
}

static void sendNtcCriticalDtc(BoardNtc_t ntc)
{
    switch (ntc) {
        case BoardNtc_FET_D:
        case BoardNtc_FET_B:    sendDTC_CRITICAL_PDU_FET_Temp_Critical(); break;
        case BoardNtc_Charger:  sendDTC_CRITICAL_PDU_Charger_Temp_Critical(); break;
        case BoardNtc_Pack:     sendDTC_CRITICAL_PDU_Pack_Temp_Critical(PS_PACK_TEMP_HOT); break;
        default: break;
    }
}

// Only checks for too hot, too cold for the pack is checked in powerSupervisor.c
static void checkNtcLimits(BoardNtc_t ntc, float tempC, TickType_t now)
{
    BoardNtcState_t *state = &ntcState[ntc];
    const BoardNtcCfg_t *cfg = &BOARD_NTC_CFG[ntc];

    if (tempC >= cfg->warnC) {
        if (!state->warnActive) {    // warn once each time it gets hot
            ERROR_PRINT("%s temperature warning: %.2f C\n", cfg->label, tempC);
            sendNtcWarnDtc(ntc);
            state->warnActive = true;
        }
    } else if (tempC < (cfg->warnC - NTC_HYSTERESIS_C)) {
        state->warnActive = false;
    }

    if (tempC >= cfg->criticalC) {
        if (!state->criticalActive || ((now - state->lastCriticalTick) >= pdMS_TO_TICKS(NTC_CRITICAL_DTC_PERIOD_MS))) {    // repeat every 1 s
            ERROR_PRINT("%s temperature critical: %.2f C\n", cfg->label, tempC);
            sendNtcCriticalDtc(ntc);
            state->lastCriticalTick = now;
        }
        state->criticalActive = true;
    } else if (tempC < (cfg->criticalC - NTC_HYSTERESIS_C)) {
        state->criticalActive = false;
    }
}

// Coldest valid sensor on the board, false if there are none
static bool getColdestBoardTemp(float *coldestC)
{
    bool found = tempSensorGetReading(coldestC);

    for (int i = 0; i < BoardNtc_Pack; i++) {
        const NtcReading_t *reading = &ntcState[i].reading;
        if (reading->enabled && reading->valid && (!found || (reading->tempC < *coldestC))) {
            *coldestC = reading->tempC;
            found = true;
        }
    }
    return found;
}

// An unplugged pack thermistor can look like a very cold pack, but a real pack is never far colder than the board
static bool packReadingPlausible(float tempC)
{
    float boardC = 0.0f;
    bool haveBoard = getColdestBoardTemp(&boardC);
    return ntcColdReadingPlausible(tempC, NTC_PACK_COLD_CHECK_BELOW_C, haveBoard, boardC, NTC_PACK_MAX_BELOW_BOARD_C);
}

// Fills in the raw, ohms and status of the reading
static void readNtc(BoardNtc_t ntc, NtcReading_t *reading, float *tempC)
{
    const BoardNtcCfg_t *cfg = &BOARD_NTC_CFG[ntc];

    reading->raw = lvGetAdcRaw(cfg->adcChannel);
    reading->ohms = 0.0f;
    ntcCountsToOhms(&cfg->thermistor, reading->raw, &reading->ohms);
    reading->status = ntcCountsToTemp(&cfg->thermistor, reading->raw, tempC);

    if ((ntc == BoardNtc_Pack) && (reading->status == NTC_OK) && !packReadingPlausible(*tempC)) {
        reading->status = NTC_OPEN;
    }
}

static void handleGoodReading(BoardNtc_t ntc, NtcReading_t *reading, float tempC, TickType_t now)
{
    BoardNtcState_t *state = &ntcState[ntc];

    state->faultCycles = 0;
    state->faultActive = false;
    state->everValid = true;

    reading->tempC = ntcFilterUpdate(&state->filter, tempC);
    reading->valid = true;
    reading->notFitted = false;
    checkNtcLimits(ntc, reading->tempC, now);
}

static void handleBadReading(BoardNtc_t ntc, NtcReading_t *reading)
{
    BoardNtcState_t *state = &ntcState[ntc];
    const BoardNtcCfg_t *cfg = &BOARD_NTC_CFG[ntc];

    reading->notFitted = cfg->optional && (reading->status == NTC_OPEN) && !state->everValid;

    if (state->faultCycles < NTC_FAULT_DEBOUNCE_CYCLES) {
        state->faultCycles++;
    }
    if ((state->faultCycles < NTC_FAULT_DEBOUNCE_CYCLES) || state->faultActive) {    // could be a glitch, or already reported
        return;
    }

    if (reading->notFitted) {
        ERROR_PRINT("%s thermistor not detected (open since boot): its limits are NOT checked\n", cfg->label);
    } else {
        ERROR_PRINT("%s NTC %s\n", cfg->label, (reading->status == NTC_OPEN) ? "open" : "short");
    }
    sendDTC_WARNING_PDU_NTC_Sensor_Fault();

    state->faultActive = true;
    state->warnActive = false;
    state->criticalActive = false;
    ntcFilterReset(&state->filter);
    reading->valid = false;
}

static void updateNtc(BoardNtc_t ntc, TickType_t now)
{
    NtcReading_t reading = ntcState[ntc].reading;    // work on a copy so other tasks never see a half updated reading
    reading.label = BOARD_NTC_CFG[ntc].label;
    reading.enabled = BOARD_NTC_CFG[ntc].enabled;

    if (reading.enabled) {
        float tempC = 0.0f;
        readNtc(ntc, &reading, &tempC);
        if (reading.status == NTC_OK) {
            handleGoodReading(ntc, &reading, tempC, now);
        } else {
            handleBadReading(ntc, &reading);
        }
    }

    taskENTER_CRITICAL();
    ntcState[ntc].reading = reading;
    taskEXIT_CRITICAL();
}

static void invalidateNtcs(void)
{
    for (int i = 0; i < NUM_BOARD_NTCS; i++) {
        taskENTER_CRITICAL();
        ntcState[i].reading.valid = false;
        taskEXIT_CRITICAL();
        ntcFilterReset(&ntcState[i].filter);
    }
}

// Returns false if there was no ADC data to use
static bool processNtcs(TickType_t now)
{
    static uint8_t adcInvalidCycles = 0;

    if (!lvAdcDataValid()) {    // ADC1 is starting up or being restarted, so its counts are old
        if (adcInvalidCycles < NTC_ADC_INVALID_CYCLES) {    // keep the last readings for up to 1 s
            adcInvalidCycles++;
        } else {
            invalidateNtcs();
        }
        return false;
    }
    adcInvalidCycles = 0;

    for (int i = 0; i < NUM_BOARD_NTCS; i++) {
        updateNtc(i, now);
    }
    return true;
}

bool tempSensorGetNtc(BoardNtc_t ntc, NtcReading_t *out)
{
    if ((ntc >= NUM_BOARD_NTCS) || (out == NULL)) {
        return false;
    }

    taskENTER_CRITICAL();
    *out = ntcState[ntc].reading;
    taskEXIT_CRITICAL();
    return out->valid;
}

static void publishBoardTemp(float tempC)
{
    PDU_Temp = tempC;
    if (sendCAN_PDU_Temperature() != HAL_OK) {
        ERROR_PRINT("Publish PDU temperature failed!\n");
    }
}

static void publishNtcTemps(void)
{
    float temps[NUM_BOARD_NTCS];
    uint16_t faultFlags = 0;

    for (int i = 0; i < NUM_BOARD_NTCS; i++) {
        NtcReading_t reading;
        bool valid = tempSensorGetNtc(i, &reading);
        temps[i] = valid ? reading.tempC : TEMP_INVALID_C;
        if (!valid && reading.enabled) {
            faultFlags |= 1 << i;
        }
    }

    // The pack temperature is sent as LIPO_Temp from lvReport.c, only its fault flag is in this message
    Temp_NTC_FET_D = temps[BoardNtc_FET_D];
    Temp_NTC_FET_B = temps[BoardNtc_FET_B];
    Temp_NTC_Charger = temps[BoardNtc_Charger];
    Temp_NTC_Fault_Flags = faultFlags;
    if (sendCAN_PDU_Board_Temps() != HAL_OK) {
        ERROR_PRINT("Publish PDU board temps failed!\n");
    }
}

void tempSensorTask(void *pvParameters)
{
    if (registerTaskToWatch(TEMP_SENSOR_TASK_ID, pdMS_TO_TICKS(TEMP_SENSOR_WATCHDOG_TIMEOUT_MS), false, NULL) != HAL_OK) {
        ERROR_PRINT("Failed to register temp sensor task with watchdog!\n");
        Error_Handler();
    }

    const TickType_t publishInterval = pdMS_TO_TICKS(TEMP_SENSOR_CAN_PUBLISH_INTERVAL_MS);
    TickType_t xLastWakeTime = xTaskGetTickCount();
    TickType_t lastBoardPublishTick = xLastWakeTime;
    TickType_t lastNtcPublishTick = xLastWakeTime;
    bool boardPublished = false;
    bool ntcsPublished = false;

    while (1) {
        // Delay first, the board sensor needs 20 ms after power up before it can be used
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(TEMP_SENSOR_TASK_INTERVAL_MS));
        TickType_t now = xTaskGetTickCount();

        updateBoardSensor(now);
        bool ntcsRead = processNtcs(now);

        // Both messages go out as soon as there is a first reading, then every 5 s
        float boardC = 0.0f;
        if (tempSensorGetReading(&boardC) && (!boardPublished || ((now - lastBoardPublishTick) >= publishInterval))) {
            publishBoardTemp(boardC);
            boardPublished = true;
            lastBoardPublishTick = now;
        }
        if ((!ntcsPublished && ntcsRead) || ((now - lastNtcPublishTick) >= publishInterval)) {    // sent even with no valid readings
            publishNtcTemps();
            ntcsPublished = true;
            lastNtcPublishTick = now;
        }

        watchdogTaskCheckIn(TEMP_SENSOR_TASK_ID);
    }
}
