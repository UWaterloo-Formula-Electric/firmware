/* PC test stand-in for task.h (see pdu/Test/loadChannelsTest.c). Not part of the firmware build. */
#ifndef TEST_STUB_TASK_H_
#define TEST_STUB_TASK_H_

#include "FreeRTOS.h"

TickType_t xTaskGetTickCount(void);

#endif /* TEST_STUB_TASK_H_ */
