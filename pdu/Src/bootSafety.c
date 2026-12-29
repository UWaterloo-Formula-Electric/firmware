/*
 * Handles the restart after the PDU's own code crashes, see bootSafety.h.
 */
#include "bootSafety.h"
#include "bsp.h"
#include "debug.h"
#include "watchdog.h"
#include "generalErrorHandler.h"
#include "pdu_can.h"
#include "pdu_dtc.h"

// RTC backup registers, they survive a reset but are cleared when the board loses power
#define SAVED_CRASH_COUNT   (RTC->BKP0R)
#define SAVED_CRASH_TYPE    (RTC->BKP1R)

static uint32_t crashCount = 0;    // crashes in a row, 0 = normal power up
static CrashType_t lastCrash = CRASH_NONE;    // what caused the reset before this boot
static volatile bool onBackupClock = false;    // crystal failed, running on the internal oscillator
static volatile uint32_t earlyErrors = 0;    // Error_Handler() calls before the RTOS was running

static void unlockBackupRegisters(void)
{
    __HAL_RCC_PWR_CLK_ENABLE();    // the unlock bit is in the PWR peripheral
    __HAL_RCC_RTC_CLK_ENABLE();    // the backup registers are in the RTC peripheral
    PWR->CR1 |= PWR_CR1_DBP;    // allow writes, they are locked after every reset
    for (volatile int i = 0; (i < 1000) && !(PWR->CR1 & PWR_CR1_DBP); i++) {    // takes a few cycles
    }
}

void bootSafetyCheckReset(void)
{
    unlockBackupRegisters();

    if (RCC->CSR & RCC_CSR_IWDGRSTF) {    // the watchdog reset us, so the code crashed
        uint32_t saved = SAVED_CRASH_TYPE;    // written by bootSafetySaveCrash() just before the reset
        bool wasSaved = (saved == CRASH_HARD_FAULT) || (saved == CRASH_STACK_OVERFLOW);    // one of the crash handlers ran
        lastCrash = wasSaved ? (CrashType_t)saved : CRASH_HANG;    // nothing saved, so the code just got stuck
        crashCount = SAVED_CRASH_COUNT + 1;    // one more than before the reset
    }

    SAVED_CRASH_COUNT = crashCount;     // 0 after any other reset
    SAVED_CRASH_TYPE = CRASH_NONE;    // so the next crash doesn't report this one again
}

void bootSafetySaveCrash(CrashType_t type)
{
    SAVED_CRASH_TYPE = type;    // sent as a DTC after the reboot, CAN doesn't work anymore at this point
    HAL_GPIO_WritePin(ERROR_LED_PORT, ERROR_LED_PIN, GPIO_PIN_SET);
}

// Same 200 MHz and bus clocks as SystemClock_Config(), but from the internal 16 MHz oscillator
static HAL_StatusTypeDef startBackupClock(void)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI | RCC_OSCILLATORTYPE_LSI;
    osc.HSIState = RCC_HSI_ON;    // internal 16 MHz oscillator
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.LSIState = RCC_LSI_ON;    // the watchdog runs on this one
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    osc.PLL.PLLM = 8;       // 16 MHz / 8, the same 2 MHz as the 8 MHz crystal / 4
    osc.PLL.PLLN = 200;    // 2 MHz * 200 = 400 MHz
    osc.PLL.PLLP = RCC_PLLP_DIV2;    // 400 MHz / 2 = 200 MHz
    osc.PLL.PLLQ = 2;
    osc.PLL.PLLR = 2;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK) {    // start the oscillator and the PLL
        return HAL_ERROR;
    }
    if (HAL_PWREx_EnableOverDrive() != HAL_OK) {    // needed to run faster than 180 MHz
        return HAL_ERROR;
    }

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;    // run from the PLL
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;    // CPU at 200 MHz
    clk.APB1CLKDivider = RCC_HCLK_DIV4;    // 50 MHz, CAN and UART timing depend on this
    clk.APB2CLKDivider = RCC_HCLK_DIV2;    // 100 MHz, used by the ADCs
    return HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_6);
}

// Stays on the internal oscillator until the next boot
static void useBackupClock(void)
{
    onBackupClock = true;    // reported by bootSafetyService()
    HAL_RCC_DisableCSS();    // no crystal left to watch
    __HAL_RCC_HSE_CONFIG(RCC_HSE_OFF);    // leave the crystal off, even if it starts working later
    if (startBackupClock() != HAL_OK) {    // no usable clock, CAN would run at the wrong speed
        while (1) {    // at boot the loads are still off, while running the watchdog resets us
        }
    }
}

void bootSafetyCheckClock(void)
{
    if (__HAL_RCC_GET_SYSCLK_SOURCE() == RCC_SYSCLKSOURCE_STATUS_PLLCLK) {    // crystal is fine
        HAL_RCC_EnableCSS();    // NMI_Handler() calls HAL_RCC_CSSCallback() if it fails later
        return;
    }

    useBackupClock();
    earlyErrors = 0;    // these came from SystemClock_Config(), the clock is sorted out now
}

// Crystal failed while running. HW already switched to internal oscillator
void HAL_RCC_CSSCallback(void)
{
    useBackupClock();
}

void bootSafetyEarlyError(void)
{
    earlyErrors++;    // can't be reported yet, bootSafetyService() does it later
    HAL_GPIO_WritePin(ERROR_LED_PORT, ERROR_LED_PIN, GPIO_PIN_SET);
}

bool bootSafetyLoadsLockedOut(void)
{
    return crashCount >= CRASH_LOCKOUT_COUNT;    // stays that way until GLVMS is cycled or the MCU is reset by hand
}

bool bootSafetyLoadsHeld(void)
{
    if (crashCount == 0) {    // normal power up
        return false;
    }
    return bootSafetyLoadsLockedOut() || (HAL_GetTick() < CRASH_LOADS_OFF_MS);    // keeps crashing, or only just rebooted
}

void bootSafetyService(void)
{
    static bool started = false;    // true after the first call
    static bool clockReported = false;    // each DTC is only sent once
    static bool crashReported = false;
    uint32_t uptimeMs = HAL_GetTick();

    if (!started) {    // first call, the RTOS is running so errors can be reported now
        started = true;

        char resetCause[PRINT_QUEUE_STRING_SIZE];
        formatResetCause(resetCause, sizeof(resetCause));    // power on, watchdog, reset button, ...
        DEBUG_PRINT("%s", resetCause);

        if (earlyErrors > 0) {    // a peripheral didn't start
            ERROR_PRINT("%lu error(s) before the RTOS was running\n", earlyErrors);
            handleError();    // sends a fatal DTC and faults the car
        }
    }

    if (onBackupClock && !clockReported && (uptimeMs >= BOOT_DTC_DELAY_MS)) {    // it can also fail while running
        clockReported = true;
        ERROR_PRINT("Crystal failed: running from the internal oscillator\n");
        sendDTC_WARNING_PDU_Clock_Fallback();
    }

    if ((lastCrash != CRASH_NONE) && !crashReported && (uptimeMs >= BOOT_DTC_DELAY_MS)) {    // other boards are up by now
        crashReported = true;
        ERROR_PRINT("PDU crashed (%s), %lu in a row%s\n", bootSafetyCrashName(lastCrash), crashCount,
                    bootSafetyLoadsLockedOut() ? ". Loads stay off until GLVMS is cycled" : "");
        sendDTC_WARNING_PDU_Crashed(lastCrash);    // the type is the data of the DTC
    }

    if ((crashCount > 0) && !bootSafetyLoadsLockedOut() && (uptimeMs >= CRASH_FORGET_MS)) {    // running fine again
        crashCount = 0;
        SAVED_CRASH_COUNT = 0;    // the next crash counts as the first one again
    }
}

CrashType_t bootSafetyLastCrash(void)
{
    return lastCrash;
}

const char *bootSafetyCrashName(CrashType_t type)
{
    switch (type) {
        case CRASH_NONE:            return "none";
        case CRASH_HARD_FAULT:      return "hard fault";
        case CRASH_STACK_OVERFLOW:  return "stack overflow";
        case CRASH_HANG:            return "hang";
        default:                    return "?";
    }
}

uint32_t bootSafetyCrashCount(void)
{
    return crashCount;
}

bool bootSafetyOnBackupClock(void)
{
    return onBackupClock;
}

uint32_t bootSafetyEarlyErrorCount(void)
{
    return earlyErrors;
}
