/*
 * Handles the restart after the PDU's own code crashes. Every crash ends the same way: the code stops, the watchdog resets
 * the MCU about 20 ms later and every load goes off. After the reboot this file:
 *   1. holds the loads off for a moment, so the BMU loses power and opens the contactors
 *   2. keeps them off if the PDU has crashed too many times in a row
 *   3. sends a warning DTC with the type of crash
 * It only decides, lvMeasure.c and loadChannels.c do the switching.
 *
 * If there is a crystal failure, we switch to the internal oscillator and continue operation with a warning DTC.
 */
#ifndef BOOT_SAFETY_H_
#define BOOT_SAFETY_H_

#include <stdint.h>
#include <stdbool.h>

#define CRASH_LOADS_OFF_MS      1000    // loads stay off this long after a crash. TODO: check on the bench that the BMU resets
#define CRASH_LOCKOUT_COUNT     3       // this many in a row: loads stay off until GLVMS is cycled
#define CRASH_FORGET_MS         60000   // ran this long without crashing: start counting again
#define BOOT_DTC_DELAY_MS       2000    // gives the other boards time to boot before the DTCs are sent

// Values match the data of the PDU_Crashed DTC
typedef enum {
    CRASH_NONE = 0,
    CRASH_HARD_FAULT = 1,
    CRASH_STACK_OVERFLOW = 2,
    CRASH_HANG = 3,             // the watchdog reset the MCU, but nothing was saved
} CrashType_t;

// Called from main.c, in this order
void bootSafetyCheckReset(void);    // before checkForWDReset(), that clears the reset flags
void bootSafetyCheckClock(void);    // after SystemClock_Config()

// Called when something goes wrong
void bootSafetySaveCrash(CrashType_t type);     // the caller then has to loop until the watchdog resets the MCU
void bootSafetyEarlyError(void);                // Error_Handler() before the RTOS is running

void bootSafetyService(void);       // call about once a second from a task, sends the DTCs

bool bootSafetyLoadsHeld(void);         // loads have to stay off for now
bool bootSafetyLoadsLockedOut(void);    // loads have to stay off until GLVMS is cycled
CrashType_t bootSafetyLastCrash(void);  // CRASH_NONE if this boot isn't after a crash
const char *bootSafetyCrashName(CrashType_t type);
uint32_t bootSafetyCrashCount(void);    // crashes in a row
bool bootSafetyOnBackupClock(void);     // crystal failed, running on the internal oscillator
uint32_t bootSafetyEarlyErrorCount(void);

#endif /* BOOT_SAFETY_H_ */
