/**
  *****************************************************************************
  * @file    imdDriver.c
  * @author  Richard Matthews
  * @brief   Module containing functions to read IMD status
  * @details The IMD (Bender ISO175C-32-SS) is an insulation monitoring
  * device which monitors the resistance between the HV Bus and the chassis
  * ground. It reports a fault if the insulation drop below a certain value.
  * The IMD communicates with the BMU through a gpio pin indicating a boolean
  * fault status (OK or FAIL) and the CAN bus.
  *
  ******************************************************************************
  */

#include "imdDriver.h"
#include "bsp.h"
#include "debug.h"
#include "bmu_dtc.h"
#include "state_machine.h"
#include "controlStateMachine.h"
#include "bmu_can.h"
#include "tssi.h"
#include "userCan.h"

static ImdData_s lastImdData;
static TickType_t lastImdDataTick = 0;
static bool hasImdData = false;

/* Last IMD_Response frame, captured as one unit by the CAN RX callback. Reading the
 * generated IMD_Response_* signals directly is not safe: a response with a different index
 * arriving between the index check and the data read yields a garbage threshold. */
typedef struct ImdResponse {
    uint8_t index;
    uint8_t data1;
    uint8_t data2;
} ImdResponse_s;

static volatile ImdResponse_s imdResponse = { IMD_REQUEST_UNUSED_BYTE, 0U, 0U };

void imdStoreResponse(uint8_t index, uint8_t data1, uint8_t data2) {
    imdResponse.index = index;
    imdResponse.data1 = data1;
    imdResponse.data2 = data2;
}

static ImdResponse_s imdTakeResponseSnapshot(void) {
    ImdResponse_s snapshot;
    taskENTER_CRITICAL();
    snapshot.index = imdResponse.index;
    snapshot.data1 = imdResponse.data1;
    snapshot.data2 = imdResponse.data2;
    taskEXIT_CRITICAL();
    return snapshot;
}

// IMD J1939 requests use command-specific DLCs, so the generated fixed-DLC
// sender cannot be used for every request type.
static HAL_StatusTypeDef imdSendRequest(uint8_t *data, uint32_t length) {
    return sendCanMessage(IMD_REQUEST_CAN_ID, length, data);
}

bool getImdData(ImdData_s *data, uint32_t *ageMs) {
    taskENTER_CRITICAL();
    const bool isReceived = hasImdData;
    if (isReceived) {
        *data = lastImdData;
        *ageMs = (xTaskGetTickCount() - lastImdDataTick) * portTICK_PERIOD_MS;
    }
    taskEXIT_CRITICAL();
    return isReceived;
}

void updateImdData(const ImdData_s *ImdData) {
    lastImdData = *ImdData;
    lastImdDataTick = xTaskGetTickCount();
    hasImdData = true;
}

void imdReportFault(uint16_t faults) {
    static bool isReported = false;

    taskENTER_CRITICAL();
    const bool wasReported = isReported;
    isReported = true;
    taskEXIT_CRITICAL();
    if (wasReported) {
        return;
    }

    tssiSetFault();
    reportHvFault();
    sendDTC_FATAL_IMD_Failure(faults);
}

HAL_StatusTypeDef imdSetIsolationThresholdError(uint16_t thresholdKohm) {
    if (thresholdKohm < IMD_ISOLATION_THRESHOLD_ERROR_MIN_KOHM ||
        thresholdKohm > IMD_ISOLATION_THRESHOLD_ERROR_MAX_KOHM) {
        return HAL_ERROR;
    }

    uint8_t unlockRequest[] = {
        IMD_WRITE_LOCK_INDEX,
        IMD_WRITE_ENABLE_VALUE,
    };
    HAL_StatusTypeDef status = imdSendRequest(unlockRequest, sizeof(unlockRequest));
    if (status != HAL_OK) {
        return status;
    }

    vTaskDelay(pdMS_TO_TICKS(IMD_REQUEST_SPACING_MS));

    uint8_t setThresholdRequest[] = {
        IMD_THRESHOLD_ERROR_SET_INDEX,
        thresholdKohm & 0xFFU,
        (thresholdKohm >> 8) & 0xFFU,
    };
    status = imdSendRequest(setThresholdRequest, sizeof(setThresholdRequest));
    if (status != HAL_OK) {
        return status;
    }

    vTaskDelay(pdMS_TO_TICKS(IMD_REQUEST_SPACING_MS));

    uint8_t lockRequest[] = {
        IMD_WRITE_LOCK_INDEX,
        IMD_WRITE_DISABLE_VALUE,
    };
    return imdSendRequest(lockRequest, sizeof(lockRequest));
}

HAL_StatusTypeDef imdRequestIsolationThresholdError() {
    taskENTER_CRITICAL();
    imdStoreResponse(IMD_REQUEST_UNUSED_BYTE, 0U, 0U);
    taskEXIT_CRITICAL();
    uint8_t request[] = {
        IMD_THRESHOLD_ERROR_GET_INDEX,
    };
    return imdSendRequest(request, sizeof(request));
}

bool imdGetIsolationThresholdError(uint16_t *thresholdKohm) {
    if (thresholdKohm == NULL) {
        return false;
    }

    const ImdResponse_s response = imdTakeResponseSnapshot();
    if (response.index != IMD_THRESHOLD_ERROR_GET_INDEX) {
        ERROR_PRINT("Response Index is not as expected: 0x%x\r\n", response.index);
        return false;
    }

    *thresholdKohm = (uint16_t)(response.data1 | (response.data2 << 8));

    return *thresholdKohm >= IMD_ISOLATION_THRESHOLD_ERROR_MIN_KOHM &&
           *thresholdKohm <= IMD_ISOLATION_THRESHOLD_ERROR_MAX_KOHM;
}
