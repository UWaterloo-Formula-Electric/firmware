#ifndef FANCONTROL_H

#define FANCONTROL_H

#include <stdint.h>

void fanToggleForcedOnISR(void);
void fanPduChannelsReceivedISR(uint32_t channelOnMask);

#endif /* end of include guard: FANCONTROL_H */
