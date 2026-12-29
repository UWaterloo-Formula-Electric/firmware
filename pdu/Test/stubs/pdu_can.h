/*
 * PC test stand-in for the generated pdu_can.h (see pdu/Test/loadChannelsTest.c). Not part of the firmware build.
 * The PDU_ChannelStatus signals, their value table (same numbers as the VAL_ lines in the DBC) and the send call.
 */
#ifndef TEST_STUB_PDU_CAN_H_
#define TEST_STUB_PDU_CAN_H_

#include <stdint.h>

typedef enum {
    HAL_OK = 0,
    HAL_ERROR = 1
} HAL_StatusTypeDef;

enum StatusPowerVCU_Values {
    StatusPowerVCU_INVALID = 0,
    StatusPowerVCU_CHANNEL_OFF = 1,
    StatusPowerVCU_CHANNEL_ON = 2,
    StatusPowerVCU_CHANNEL_OFF_FUSE_BLOWN = 3,
    StatusPowerVCU_CHANNEL_ON_FUSE_BLOWN = 4,
};

extern volatile int64_t StatusPowerCoolingPump1;
extern volatile int64_t StatusPowerCoolingPump2;
extern volatile int64_t StatusPowerRadiator1;
extern volatile int64_t StatusPowerRadiator2;
extern volatile int64_t StatusPowerAccFan1;
extern volatile int64_t StatusPowerAccFan2;
extern volatile int64_t StatusPowerAccFan3;
extern volatile int64_t StatusPowerVCU;
extern volatile int64_t StatusPowerBMU;
extern volatile int64_t StatusPowerInverter;
extern volatile int64_t StatusPowerMotec;
extern volatile int64_t StatusPowerBrakeLight;
extern volatile int64_t StatusPowerTransponder;
extern volatile int64_t StatusPowerLapBeacon;

HAL_StatusTypeDef sendCAN_PDU_ChannelStatus(void);

#endif /* TEST_STUB_PDU_CAN_H_ */
