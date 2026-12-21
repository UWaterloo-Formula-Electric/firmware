#ifndef CANRECEIVE_H

#define CANRECEIVE_H

#include <stdint.h>

/*
 * Inverter fault codes (MC_Fault_Codes, 100 Hz). The CAN receive interrupt combines the four fault words and, when
 * any bit is set, sends EV_Cycle_MC to the main state machine once and then waits: "resetting" stays set until the
 * state machine has dealt with the fault and calls inverterFaultRearm().
 */
extern volatile uint8_t resetting;

// Post fault in the upper 32 bits, run fault in the lower 32. Task context only (not from an interrupt).
uint64_t inverterFaultCodeGet(void);

// Let the next non-zero fault code raise EV_Cycle_MC again
void inverterFaultRearm(void);

#endif /* end of include guard: CANRECEIVE_H */
