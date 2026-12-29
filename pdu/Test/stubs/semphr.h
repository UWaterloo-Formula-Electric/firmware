/* PC test stand-in for semphr.h (see pdu/Test/loadChannelsTest.c). Not part of the firmware build. */
#ifndef TEST_STUB_SEMPHR_H_
#define TEST_STUB_SEMPHR_H_

#include "FreeRTOS.h"

typedef void *SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticksToWait);
BaseType_t xSemaphoreGive(SemaphoreHandle_t mutex);

#endif /* TEST_STUB_SEMPHR_H_ */
