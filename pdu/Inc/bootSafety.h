/**
 *******************************************************************************
 * @file    bootSafety.h
 * @date    Dec 2026
 * @brief   What the PDU does when its own processor or its own start-up goes wrong.
 *
 * The PDU powers every other board, and on the 2027 board every load switch is off unless the MCU drives its input
 * (there is no default-on circuit). So a PDU that hangs or sits in a reset loop is a car with no VCU, no BMU and no
 * brake light. This file keeps the PDU alive through the failures it can survive:
 *
 *  1. Watchdog reset. The shared handleWatchdogReset() stops the board for good after any watchdog reset, which on
 *     the PDU means the whole car stays dark until GLVMS is cycled. Here the PDU comes back up instead and reports
 *     it. Repeated resets are counted (in an RTC backup register, which survives a reset but not a power cycle):
 *     the first WD_RESET_QUICK_RECOVERIES recover at once, after that the loads are held off for WD_RESET_HOLD_MS on
 *     each boot, and from WD_RESET_LOCKOUT_COUNT in a row they stay off until GLVMS is cycled. The count is cleared
 *     after WD_RESET_HEALTHY_MS of running.
 *     Set WD_RESET_ALWAYS_LATCH_OFF to 1 to get the old behaviour back (loads off after any watchdog reset), the
 *     PDU itself still stays up on CAN and the CLI.
 *
 *  2. Crash record. A hard fault or a task stack overflow stores where it happened before the watchdog resets the
 *     board. It is printed at the next boot, sent as a DTC and shown by the "bootInfo" CLI command.
 *
 *  3. Crystal failure. If the 8 MHz crystal does not start, SystemClock_Config() fails and (before this) the board
 *     died in Error_Handler(). Now the same 200 MHz is made from the internal 16 MHz oscillator. If the crystal
 *     stops while running, the clock security system does the same switch in the NMI. The internal oscillator is
 *     only about 1 % accurate, which CAN tolerates on the bench but is not something to race on: it is reported
 *     (DTC PDU_Clock_Fallback and a flag in PDU_Power_Status).
 *
 *  4. Errors before the RTOS runs. Error_Handler() sends DTCs through queues that do not exist yet at that point
 *     and ended in endless recursion. Early errors are now counted and reported once the RTOS is up.
 *******************************************************************************
 */
#ifndef BOOT_SAFETY_H_
#define BOOT_SAFETY_H_

#include <stdint.h>
#include <stdbool.h>

/*********************************************************************************************************************/
/*------------------------------------------------Watchdog reset policy----------------------------------------------*/
/*********************************************************************************************************************/
#define WD_RESET_ALWAYS_LATCH_OFF       0       // 1 = loads stay off after ANY watchdog reset (old team behaviour)
#define WD_RESET_QUICK_RECOVERIES       2U      // this many watchdog resets in a row recover straight away
#define WD_RESET_HOLD_MS                5000U   // after that, loads are held off this long on each boot
#define WD_RESET_LOCKOUT_COUNT          6U      // this many in a row: loads stay off until GLVMS is cycled
#define WD_RESET_HEALTHY_MS             60000U  // running this long clears the count
#define BOOT_REPORT_DELAY_MS            2000U   // DTCs about the last reset go out this long after boot

typedef enum {
    CRASH_NONE = 0,
    CRASH_HARD_FAULT = 1,
    CRASH_STACK_OVERFLOW = 2,
} CrashType_t;

/* What was stored by the crash that caused the last reset (type CRASH_NONE if there was none) */
typedef struct {
    CrashType_t type;
    uint32_t pc;            // hard fault: address of the instruction that faulted (0 = fault inside an interrupt)
    uint32_t lr;            // hard fault: return address of the function that faulted
    uint32_t cfsr;          // hard fault: SCB->CFSR (which fault it was)
    uint32_t faultAddress;  // hard fault: SCB->BFAR, the address that was accessed, when CFSR says it is valid
    char taskName[9];       // stack overflow: first 8 characters of the task's name
} CrashRecord_t;

/*********************************************************************************************************************/
/*---------------------------------------------Hooks (called from main.c etc.)---------------------------------------*/
/*********************************************************************************************************************/
/* main(), first thing, BEFORE checkForWDReset() clears the reset flags */
void bootSafetyCheckReset(void);
/* main(), right after SystemClock_Config(): falls back to the internal oscillator, arms the clock security system */
void bootSafetyCheckClock(void);
/* main(), after userInit(): prints why the board reset. Replaces printWDResetState() + handleWatchdogReset() */
void bootSafetyPrintReport(void);
/* Error_Handler(): true once the RTOS is running and handleError() can do its job */
bool bootSafetyRtosRunning(void);
/* Error_Handler() before that: count it, red LED on, carry on */
void bootSafetyEarlyError(void);
/* HardFault_Handler(), with __builtin_return_address(0) */
void bootSafetyHardFault(uint32_t excReturn);
/* vApplicationStackOverflowHook(). Does not return: the watchdog resets the board */
void bootSafetyStackOverflow(const char *taskName);
/* From a task, about once a second: sends the DTCs about the last reset, clears the reset count when healthy */
void bootSafetyService(void);

/*********************************************************************************************************************/
/*-----------------------------------------------------Status--------------------------------------------------------*/
/*********************************************************************************************************************/
bool bootSafetyLoadsHeld(void);             // loads must stay off for now (repeated watchdog resets)
bool bootSafetyLoadsLockedOut(void);        // ... and will stay off until GLVMS is cycled
bool bootSafetyWatchdogResetBoot(void);     // this boot follows a watchdog reset
uint8_t bootSafetyWatchdogResetCount(void); // watchdog resets in a row, including the one before this boot
bool bootSafetyOnFallbackClock(void);       // running from the internal oscillator
uint32_t bootSafetyEarlyErrorCount(void);
void bootSafetyGetCrashRecord(CrashRecord_t *out);

#endif /* BOOT_SAFETY_H_ */
