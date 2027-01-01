#ifndef CAN_RECEIVE_H_
#define CAN_RECEIVE_H_

#include "stdbool.h"
#include "bsp.h"

bool getHvEnableState();
bool isInverterPowered(void);
void resetInverterStatus(void);
bool isLockoutDisabled();
bool isInverterResponding(void);
bool getInverterMsgAgeMs(uint32_t *ageOut);
uint8_t getInverterVSMState();
void fakeHvState(bool on);
void fakeInverterPower(bool on);

#endif /* USER_CAN_H_ */
