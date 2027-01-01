#include "contactorControl.h"

#include <math.h>

#include "FreeRTOS.h"
#include "bmu_can.h"
#include "bsp.h"
#include "coilMonitor.h"
#include "debug.h"
#include "task.h"
#include "watchdog.h"

#define ADC_RESOLUTION_BITS 12
#define ADC_FS_RANGE 3.3f
#define ADC_LSB ADC_FS_RANGE / (float)((1<<ADC_RESOLUTION_BITS) - 1)
#define ADC_TO_CURRENT (ADC_LSB / CONT_SENSE_VOLTS_PER_AMP)

/// The ADC scans inputs nonstop (3.2us per scan). DMA keeps last ADC_SCANS scans (2 ms). Coil
/// currents are avg over those. AEV250 holds itself w/ short current pulses. Scans should NOT
/// be mmade slower pls (ADC1 sampling time). Could miss pulses and coil would look borked
#define ADC_SCANS 600
uint32_t contactorThermistorADCValues[ADC_SCANS][NUM_CONT_THERMISTOR_INDEX] = {0};

typedef enum {
    CONTACTOR_POS = 0,
    CONTACTOR_NEG,
    CONTACTOR_PRECHARGE,
    NUM_CONTACTORS
} Contactor_t;

static const char *const CONTACTOR_NAMES[NUM_CONTACTORS] = {"positive", "negative", "precharge"};

/// What each contactor was last told to do
static volatile ContactorState_t contactorCommands[NUM_CONTACTORS] = {CONTACTOR_OPEN, CONTACTOR_OPEN, CONTACTOR_OPEN};
/// When any of them last changed
static volatile TickType_t lastSwitchTick = 0;

/// Set on a fatal fault. Contactors can still be opened, but nothing can close them until the BMU resets
static volatile bool contactorsLatchedOpen = false;
static volatile TickType_t contactorsLatchedTick = 0;
static volatile bool amsRelayLatchedOpen = false;


bool isPosContactorCommandedClosed(void) {
    return contactorCommands[CONTACTOR_POS] == CONTACTOR_CLOSED;
}

bool isNegContactorCommandedClosed(void) {
    return contactorCommands[CONTACTOR_NEG] == CONTACTOR_CLOSED;
}

bool isAnyContactorCommandedClosed(void) {
    for (int i = 0; i < NUM_CONTACTORS; i++) {
        if (contactorCommands[i] == CONTACTOR_CLOSED) {
            return true;
        }
    }
    return false;
}

uint32_t msSinceContactorSwitched(void) {
    return (xTaskGetTickCount() - lastSwitchTick) * portTICK_PERIOD_MS;
}

/**
 * @brief Stop any contactor from closing until reset. Doesn't open them itself, so a discharge can still wait
 * for zero current before opening
 */
void latchContactorsOpen(void) {
    const UBaseType_t savedMask = taskENTER_CRITICAL_FROM_ISR();
    if (!contactorsLatchedOpen) {
        contactorsLatchedOpen = true;
        contactorsLatchedTick = xTaskGetTickCount();
    }
    taskEXIT_CRITICAL_FROM_ISR(savedMask);
}

bool areContactorsLatchedOpen(uint32_t *forMs) {
    if (!contactorsLatchedOpen) {
        return false;
    }
    if (forMs != NULL) {
        *forMs = (xTaskGetTickCount() - contactorsLatchedTick) * portTICK_PERIOD_MS;
    }
    return true;
}

static void writeContactorPin(Contactor_t contactor, bool close) {
    switch (contactor) {
        case CONTACTOR_POS:
            if (close) {
                CONT_POS_CLOSE;
            } else {
                CONT_POS_OPEN;
            }
            break;
        case CONTACTOR_NEG:
            if (close) {
                CONT_NEG_CLOSE;
            } else {
                CONT_NEG_OPEN;
            }
            break;
        case CONTACTOR_PRECHARGE:
            if (close) {
                PCDC_PC;
            } else {
                PCDC_DC;
            }
            break;
        default:
            break;
    }
}

/// Call from a critical section
static void commandContactor(Contactor_t contactor, ContactorState_t state) {
    if (contactorCommands[contactor] != state) {
        contactorCommands[contactor] = state;
        lastSwitchTick = xTaskGetTickCount();
    }
    writeContactorPin(contactor, state == CONTACTOR_CLOSED);
}

static void setContactor(Contactor_t contactor, ContactorState_t state) {
    const bool close = (state == CONTACTOR_CLOSED);

    const UBaseType_t savedMask = taskENTER_CRITICAL_FROM_ISR();
    const bool blocked = close && contactorsLatchedOpen;
    if (!blocked) {
        commandContactor(contactor, state);
    }
    taskEXIT_CRITICAL_FROM_ISR(savedMask);

    if (blocked) {
        ERROR_PRINT("Not closing %s contactor, latched open after a fault\n", CONTACTOR_NAMES[contactor]);
    } else {
        DEBUG_PRINT("%s %s contactor\n", close ? "Closed" : "Opened", CONTACTOR_NAMES[contactor]);
    }
}

/**
 * @brief Control negative contactor
 *
 * @param state The state to set contactor to
 */
void setNegContactor(ContactorState_t state) {
    setContactor(CONTACTOR_NEG, state);
}

/**
 * @brief Control positive contactor
 *
 * @param state The state to set contactor to
 */
void setPosContactor(ContactorState_t state) {
    setContactor(CONTACTOR_POS, state);
}

/**
 * @brief Control precharge discharge contactor
 *
 * @param state The state to set contactor to. Note for PCDC contactor closed
 * means precharge mode, open means discharge mode
 */
void setPrechargeContactor(ContactorState_t state) {
    setContactor(CONTACTOR_PRECHARGE, state);
}

/**
 * @brief Opens all contactors at the same time, and turns the DC-DC off (safe state)
 */
void openAllContactors() {
    const UBaseType_t savedMask = taskENTER_CRITICAL_FROM_ISR();
    DC_DC_OFF;
    for (int i = 0; i < NUM_CONTACTORS; i++) {
        commandContactor((Contactor_t)i, CONTACTOR_OPEN);
    }
    taskEXIT_CRITICAL_FROM_ISR(savedMask);

    DEBUG_PRINT("Opened all contactors\n");
}

void amsRelayClose(void) {
#if IS_BOARD_F7
    const UBaseType_t savedMask = taskENTER_CRITICAL_FROM_ISR();
    if (!amsRelayLatchedOpen) {
        AMS_CONT_CLOSE;
    }
    taskEXIT_CRITICAL_FROM_ISR(savedMask);
#endif
}

void amsRelayLatchOpen(void) {
#if IS_BOARD_F7
    const UBaseType_t savedMask = taskENTER_CRITICAL_FROM_ISR();
    amsRelayLatchedOpen = true;
    AMS_CONT_OPEN;
    taskEXIT_CRITICAL_FROM_ISR(savedMask);
#endif
}

bool isAmsRelayLatchedOpen(void) {
    return amsRelayLatchedOpen;
}

/**
 * @brief Initialize contactor current sesning using DMA
 */
HAL_StatusTypeDef contactorCurrentSenseInit() {
    if (HAL_ADC_Start_DMA(&CONT_SENSE_ADC_HANDLE, contactorThermistorADCValues[0],
                          ADC_SCANS * NUM_CONT_THERMISTOR_INDEX) != HAL_OK) {
        ERROR_PRINT("Failed to start contactor current sense and thermistor ADC conversions.\r\n");
        Error_Handler();
        return HAL_ERROR;
    }

    return HAL_OK;
}

static float getAverageAmps(contactorThermistorIndex_e index) {
    uint32_t sum = 0;
    for (int i = 0; i < ADC_SCANS; i++) {
        sum += contactorThermistorADCValues[i][index];
    }
    return sum * ADC_TO_CURRENT / ADC_SCANS;
}

/**
 * @brief The coil currents, averaged over the last 2 ms
 */
void getContactorCurrent(float *posContCurrent, float *negContCurrent) {
    *posContCurrent = getAverageAmps(CONT_POS_SENSE_INDEX);
    *negContCurrent = getAverageAmps(CONT_NEG_SENSE_INDEX);
}

/**
 * @brief The BMU's own 12V supply. Reads 0 V until contCurrentSenseTask starts the ADC
 */
float getLvSupplyVolts(void) {
    return contactorThermistorADCValues[0][V_GLV_SENSE_INDEX] * (ADC_LSB) * V_GLV_DIVIDER_RATIO;
}

void contCurrentSenseTask(void *pvParameters) {
    static float posCurrent = 0.0f;
    static float negCurrent = 0.0f;

    if (registerTaskToWatch(CONT_CURRENT_SENSE_TASK_ID, 2 * pdMS_TO_TICKS(CONTACTOR_SENSE_PERIOD), false, NULL) != HAL_OK) {
        ERROR_PRINT("Failed to register contactor current sense task with watchdog!\n");
        Error_Handler();
    }

    if (contactorCurrentSenseInit() != HAL_OK) {
        ERROR_PRINT("Failed to init contactor current sense task\n");
        Error_Handler();
    }

    TickType_t xLastWakeTime = xTaskGetTickCount();

    while (1) {
        getContactorCurrent(&posCurrent, &negCurrent);

        posContCurrent = posCurrent;
        negContCurrent = negCurrent;
        sendCAN_BMU_contactorCurrent(); // Prints its own error if it fails

        checkContactorCoils(posCurrent, negCurrent); // Takes HV down by itself if a coil fails
        watchdogTaskCheckIn(CONT_CURRENT_SENSE_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(CONTACTOR_SENSE_PERIOD));
    }
}