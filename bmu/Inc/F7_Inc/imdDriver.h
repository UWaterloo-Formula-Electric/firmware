#ifndef IMD_H
#define IMD_H

#include <stdbool.h>
#include <stdint.h>

#include "bsp.h"

typedef enum {
	IMD_INITIALIZATION,
    IMD_OPERATIONAL,
    IMD_SELF_TEST,
} ImdStatus_e;

typedef struct ImdData {
    uint16_t isoRes;
    uint8_t isoStatus;
    uint8_t measurementCounter;
    uint16_t faults;
    uint8_t deviceStatus;
} ImdData_s;

typedef enum ImdFaults_e {
    DEVICE_ERROR_ACTIVE = 0,
    HV_POS_CONN_FAILURE,
    HV_NEG_CONN_FAILURE,
    EARTH_CONN_FAILURE,
    ISO_ALARM,
    ISO_WARNING,
    ISO_OUTDATED,
    UNBALANCE_ALARM,
    UNDERVOLTAGE_ALARM,
    UNSAFE_TO_START,
    EARTHLIFT_OPEN,
} ImdFaults_e;

#define IMD_FAULTS_UNKNOWN 0

#define IMD_ISOLATION_THRESHOLD_ERROR_MIN_KOHM 30U
#define IMD_ISOLATION_THRESHOLD_ERROR_MAX_KOHM 2000U

#define IMD_CLI_RESPONSE_WAIT_MS 150U
#define IMD_RULES_REFERENCE_PACK_VOLTAGE 600U
#define IMD_RULES_ERROR_THRESHOLD_OHMS_PER_VOLT 500U
#define IMD_RULES_ERROR_THRESHOLD_MIN_KOHM \
    ((IMD_RULES_REFERENCE_PACK_VOLTAGE * IMD_RULES_ERROR_THRESHOLD_OHMS_PER_VOLT) / 1000U)

#define IMD_REQUEST_CAN_ID 0x18EFF401U
#define IMD_REQUEST_UNUSED_BYTE 0xFFU
#define IMD_WRITE_LOCK_INDEX 0x6BU
#define IMD_WRITE_ENABLE_VALUE 0xFCU
#define IMD_WRITE_DISABLE_VALUE 0xFDU
#define IMD_THRESHOLD_ERROR_GET_INDEX 0x46U
#define IMD_THRESHOLD_ERROR_SET_INDEX 0x47U
#define IMD_REQUEST_SPACING_MS 120U

/// Store an IMD_Info_General frame. Only call from the CAN interrupt
void updateImdData(const ImdData_s *ImdData);
/// The last IMD_Info_General frame and how old it is. Returns false if there hasn't been one yet
bool getImdData(ImdData_s *data, uint32_t *ageMs);
/// Take HV down and turn on the fault lights, until the BMU resets. faults are the bits of ImdFaults_e
void imdReportFault(uint16_t faults);
HAL_StatusTypeDef imdSetIsolationThresholdError(uint16_t thresholdKohm);
HAL_StatusTypeDef imdRequestIsolationThresholdError();
bool imdGetIsolationThresholdError(uint16_t *thresholdKohm);
void imdStoreResponse(uint8_t index, uint8_t data1, uint8_t data2);

#endif
