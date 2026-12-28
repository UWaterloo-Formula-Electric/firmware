#ifndef CAN_RECEIVE_H_
#define CAN_RECEIVE_H_

#include "stdbool.h"
#include "bsp.h"

bool getHvEnableState();
bool isLockoutDisabled();
bool isInverterResponding(void);
bool getHVState();
uint8_t getInverterVSMState();

#endif /* USER_CAN_H_ */
