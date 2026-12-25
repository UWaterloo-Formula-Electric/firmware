/* PC test stand-in for FreeRTOS.h (see pdu/Test/loadChannelsTest.c). Not part of the firmware build. */
#ifndef TEST_STUB_FREERTOS_H_
#define TEST_STUB_FREERTOS_H_

#include <stdint.h>

typedef uint32_t TickType_t;
typedef long BaseType_t;

#define pdTRUE              ((BaseType_t)1)
#define pdFALSE             ((BaseType_t)0)
#define pdMS_TO_TICKS(ms)   ((TickType_t)(ms))     // 1 kHz tick, as on the PDU

#endif /* TEST_STUB_FREERTOS_H_ */
