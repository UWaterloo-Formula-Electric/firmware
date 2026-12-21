/**
 *******************************************************************************
 * @file    bootSafety.c
 * @date    Dec 2026
 * @brief   Watchdog reset policy, crash record, crystal failure fallback and early error handling of the PDU.
 *          See bootSafety.h for what each part is for.
 *******************************************************************************
 */

#include "bootSafety.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"
#include "debug.h"
#include "watchdog.h"
#include "userCan.h"
#include "generalErrorHandler.h"
#include "pdu_can.h"
#include "pdu_dtc.h"

/*********************************************************************************************************************/
/*------------------------------------------------------Macros-------------------------------------------------------*/
/*********************************************************************************************************************/
/*
 * RTC backup registers. VBAT is tied to 3V3 on the PDU, so they keep their contents through any reset and lose them
 * when the board loses power, which is exactly the lifetime wanted here. They need no RTC clock, only write access
 * to the backup domain (PWR_CR1_DBP).
 */
#define BKP_WD_RESET_COUNT      (RTC->BKP0R)    // WD_COUNT_MAGIC | watchdog resets in a row
#define BKP_CRASH_TYPE          (RTC->BKP1R)    // CRASH_MAGIC | CrashType_t
#define BKP_CRASH_A             (RTC->BKP2R)    // hard fault: PC          stack overflow: task name [0..3]
#define BKP_CRASH_B             (RTC->BKP3R)    // hard fault: LR          stack overflow: task name [4..7]
#define BKP_CRASH_C             (RTC->BKP4R)    // hard fault: CFSR
#define BKP_CRASH_D             (RTC->BKP5R)    // hard fault: fault address

#define WD_COUNT_MAGIC          0x5AFE0000UL
#define CRASH_MAGIC             0xC0DE0000UL
#define MAGIC_MASK              0xFFFF0000UL
#define WD_COUNT_MAX            0xFFU

// STM32F767VI memory map (FLASH_END is already taken by the device header)
#define RAM_START               0x20000000UL
#define RAM_END                 0x20080000UL    // 512 K
#define CODE_START              0x08000000UL
#define CODE_END                0x08200000UL    // 2 M

/*********************************************************************************************************************/
/*-------------------------------------------------------State-------------------------------------------------------*/
/*********************************************************************************************************************/
static bool wdResetBoot = false;
static uint8_t wdResetCount = 0U;
static bool holdExpired = false;
static CrashRecord_t lastCrash;

static volatile bool clockFallback = false;     // also set from the NMI
static volatile uint32_t earlyErrors = 0U;

static bool resetReported = false;
static bool clockReported = false;
static bool earlyErrorsReported = false;
static bool countCleared = false;

/*********************************************************************************************************************/
/*------------------------------------------------Reset count / crash------------------------------------------------*/
/*********************************************************************************************************************/
static void backupDomainUnlock(void)
{
    __HAL_RCC_PWR_CLK_ENABLE();
    SET_BIT(RCC->APB1ENR, RCC_APB1ENR_RTCEN);   // RTC register interface clock (it is on after reset anyway)
    (void)READ_BIT(RCC->APB1ENR, RCC_APB1ENR_RTCEN);

    SET_BIT(PWR->CR1, PWR_CR1_DBP);
    for (volatile uint32_t i = 0U; (i < 1000U) && (READ_BIT(PWR->CR1, PWR_CR1_DBP) == 0U); i++)
    {
        // the bit reads back set after a few cycles
    }
}

void bootSafetyCheckReset(void)
{
    // Read the flag here rather than use the shared wdReset: this runs before checkForWDReset() clears the flags
    wdResetBoot = (READ_BIT(RCC->CSR, RCC_CSR_IWDGRSTF) != 0U);

    backupDomainUnlock();

    uint32_t stored = BKP_WD_RESET_COUNT;
    uint32_t count = ((stored & MAGIC_MASK) == WD_COUNT_MAGIC) ? (stored & WD_COUNT_MAX) : 0U;
    if (wdResetBoot)
    {
        if (count < WD_COUNT_MAX)
        {
            count++;
        }
    }
    else
    {
        count = 0U;     // power on, reset button, debugger, software reset: start counting again
    }
    BKP_WD_RESET_COUNT = WD_COUNT_MAGIC | count;
    wdResetCount = (uint8_t)count;

    // Pick up what the last crash left behind, then clear it so it is reported once
    memset(&lastCrash, 0, sizeof(lastCrash));
    uint32_t type = BKP_CRASH_TYPE;
    if ((type & MAGIC_MASK) == CRASH_MAGIC)
    {
        if ((type & 0xFFU) == (uint32_t)CRASH_HARD_FAULT)
        {
            lastCrash.type = CRASH_HARD_FAULT;
            lastCrash.pc = BKP_CRASH_A;
            lastCrash.lr = BKP_CRASH_B;
            lastCrash.cfsr = BKP_CRASH_C;
            lastCrash.faultAddress = BKP_CRASH_D;
        }
        else if ((type & 0xFFU) == (uint32_t)CRASH_STACK_OVERFLOW)
        {
            uint32_t name[2] = { BKP_CRASH_A, BKP_CRASH_B };

            lastCrash.type = CRASH_STACK_OVERFLOW;
            memcpy(lastCrash.taskName, name, 8U);
            lastCrash.taskName[8] = '\0';
            for (uint32_t i = 0U; i < 8U; i++)
            {
                char c = lastCrash.taskName[i];
                if ((c != '\0') && ((c < ' ') || (c > '~')))
                {
                    lastCrash.taskName[i] = '?';    // never print garbage
                }
            }
        }
    }
    BKP_CRASH_TYPE = 0U;
}

void bootSafetyHardFault(uint32_t excReturn)
{
    uint32_t pc = 0U;
    uint32_t lr = 0U;

    // Bit 2 of EXC_RETURN: the fault happened in a task (process stack). The stacked registers are then at PSP:
    // r0 r1 r2 r3 r12 lr pc xpsr. A fault inside an interrupt used the main stack, which this handler has already
    // moved, so only the fault status is stored for those.
    if ((excReturn & 0x4U) != 0U)
    {
        uint32_t psp = __get_PSP();
        if ((psp >= RAM_START) && (psp <= (RAM_END - 32U)) && ((psp & 0x3U) == 0U))
        {
            const uint32_t *frame = (const uint32_t *)psp;
            lr = frame[5];
            pc = frame[6];
        }
    }

    uint32_t cfsr = SCB->CFSR;
    uint32_t address = 0U;
    if ((cfsr & SCB_CFSR_BFARVALID_Msk) != 0U)
    {
        address = SCB->BFAR;
    }
    else if ((cfsr & SCB_CFSR_MMARVALID_Msk) != 0U)
    {
        address = SCB->MMFAR;
    }

    BKP_CRASH_A = pc;
    BKP_CRASH_B = lr;
    BKP_CRASH_C = cfsr;
    BKP_CRASH_D = address;
    BKP_CRASH_TYPE = CRASH_MAGIC | (uint32_t)CRASH_HARD_FAULT;

    HAL_GPIO_WritePin(ERROR_LED_PORT, ERROR_LED_PIN, GPIO_PIN_SET);
    // Back to HardFault_Handler(), which spins until the watchdog resets the board (within 20 ms)
}

void bootSafetyStackOverflow(const char *taskName)
{
    char name[8] = { 0 };
    uint32_t words[2];

    if (((uint32_t)taskName >= RAM_START) && ((uint32_t)taskName <= (RAM_END - sizeof(name))))
    {
        for (uint32_t i = 0U; (i < sizeof(name)) && (taskName[i] != '\0'); i++)
        {
            name[i] = taskName[i];
        }
    }
    memcpy(words, name, sizeof(words));

    BKP_CRASH_A = words[0];
    BKP_CRASH_B = words[1];
    BKP_CRASH_TYPE = CRASH_MAGIC | (uint32_t)CRASH_STACK_OVERFLOW;

    HAL_GPIO_WritePin(ERROR_LED_PORT, ERROR_LED_PIN, GPIO_PIN_SET);

    // The task's memory is corrupt, nothing after this can be trusted. Stop here with every interrupt off: the
    // watchdog resets the board within 20 ms, all loads drop, and the reset policy above brings the PDU back.
    __disable_irq();
    while (1)
    {
    }
}

/*********************************************************************************************************************/
/*----------------------------------------------------Clock----------------------------------------------------------*/
/*********************************************************************************************************************/
/*
 * Same 200 MHz system clock and bus dividers as SystemClock_Config(), made from the internal 16 MHz oscillator:
 * 16 MHz / 8 = 2 MHz into the PLL, the same as 8 MHz crystal / 4.
 * Also called from the NMI, where HAL_GetTick() stands still. The HAL's waits are then only bounded by the watchdog,
 * which is fine: a reset ends up in the boot time fallback below.
 */
static HAL_StatusTypeDef startPllOnHsi(bool enableOverDrive)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI | RCC_OSCILLATORTYPE_LSI;
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.LSIState = RCC_LSI_ON;      // SystemClock_Config() never got to it (the HAL gives up at the crystal)
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    osc.PLL.PLLM = 8;
    osc.PLL.PLLN = 200;
    osc.PLL.PLLP = RCC_PLLP_DIV2;
    osc.PLL.PLLQ = 2;
    osc.PLL.PLLR = 2;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
    {
        return HAL_ERROR;
    }

    if (enableOverDrive && (HAL_PWREx_EnableOverDrive() != HAL_OK))
    {
        return HAL_ERROR;
    }

    // A failed HAL_RCC_ClockConfig() leaves both APB dividers at 16, so set all of it again
    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV4;
    clk.APB2CLKDivider = RCC_HCLK_DIV2;
    return HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_6);
}

void bootSafetyCheckClock(void)
{
    bool onPll = (__HAL_RCC_GET_SYSCLK_SOURCE() == RCC_SYSCLKSOURCE_STATUS_PLLCLK);
    bool pllFromCrystal = (READ_BIT(RCC->PLLCFGR, RCC_PLLCFGR_PLLSRC) == RCC_PLLCFGR_PLLSRC_HSE);

    if (onPll && pllFromCrystal)
    {
        // Normal start. From here on a crystal failure raises the NMI instead of freezing the processor.
        HAL_RCC_EnableCSS();
        return;
    }

    // The crystal (or the PLL on it) did not start. Leave the crystal off so it cannot come and go underneath us.
    clockFallback = true;
    __HAL_RCC_HSE_CONFIG(RCC_HSE_OFF);
    if (startPllOnHsi(true) == HAL_OK)
    {
        // Everything Error_Handler() counted so far came from SystemClock_Config() and is dealt with
        earlyErrors = 0U;
    }
}

/* Clock security system: the crystal stopped while running. Called from the NMI through HAL_RCC_NMI_IRQHandler(). */
void HAL_RCC_CSSCallback(void)
{
    // The hardware has already switched the system clock to the internal oscillator (16 MHz, no PLL) and turned
    // the crystal off. Get back to 200 MHz before the slow clock makes the watchdog task late.
    clockFallback = true;
    HAL_RCC_DisableCSS();
    (void)startPllOnHsi(false);
}

/*********************************************************************************************************************/
/*------------------------------------------------Early errors-------------------------------------------------------*/
/*********************************************************************************************************************/
bool bootSafetyRtosRunning(void)
{
    return xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED;
}

void bootSafetyEarlyError(void)
{
    earlyErrors++;
    // The LED pin may not be configured yet (errors from SystemClock_Config() come before MX_GPIO_Init()),
    // in which case this does nothing. bootSafetyService() reports the error later either way.
    HAL_GPIO_WritePin(ERROR_LED_PORT, ERROR_LED_PIN, GPIO_PIN_SET);
}

/*********************************************************************************************************************/
/*----------------------------------------------------Reporting------------------------------------------------------*/
/*********************************************************************************************************************/
bool bootSafetyLoadsLockedOut(void)
{
#if WD_RESET_ALWAYS_LATCH_OFF
    return wdResetBoot;
#else
    return wdResetBoot && (wdResetCount >= WD_RESET_LOCKOUT_COUNT);
#endif
}

bool bootSafetyLoadsHeld(void)
{
    if (!wdResetBoot)
    {
        return false;
    }
    if (bootSafetyLoadsLockedOut())
    {
        return true;
    }
    if (wdResetCount <= WD_RESET_QUICK_RECOVERIES)
    {
        return false;
    }

    // Latched, so the hold does not come back when the millisecond counter wraps after 49 days
    if (!holdExpired && (HAL_GetTick() >= WD_RESET_HOLD_MS))
    {
        holdExpired = true;
    }
    return !holdExpired;
}

bool bootSafetyWatchdogResetBoot(void)
{
    return wdResetBoot;
}

uint8_t bootSafetyWatchdogResetCount(void)
{
    return wdResetCount;
}

bool bootSafetyOnFallbackClock(void)
{
    return clockFallback;
}

uint32_t bootSafetyEarlyErrorCount(void)
{
    return earlyErrors;
}

void bootSafetyGetCrashRecord(CrashRecord_t *out)
{
    if (out != NULL)
    {
        *out = lastCrash;
    }
}

/*
 * One line of the start-up report, sent straight to the debug UART (blocking, the RTOS is not running yet).
 *
 * Not printf(): whether newlib buffers stdout by line or by kilobyte depends on _fstat()/_isatty(), which are empty
 * stubs in this project, and a report that sits in a buffer is no use.
 *
 * The watchdog is already running here (MX_IWDG_Init() comes before userInit()) and nothing feeds it until the
 * watchdog task has started. It is 20 ms with a typical LSI and can be as short as 14 ms (LSI up to 47 kHz), and a
 * line takes up to 4 ms to send at 230400 baud. So it is fed after every line: the long report after a crash must
 * not be the reason for the next reset, and the rest of the start-up gets a full period from the last line.
 */
static void reportLine(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void reportLine(const char *format, ...)
{
    char line[PRINT_QUEUE_STRING_SIZE];
    va_list args;

    va_start(args, format);
    int length = vsnprintf(line, sizeof(line), format, args);
    va_end(args);

    if (length > 0)
    {
        if ((size_t)length >= sizeof(line))
        {
            length = (int)sizeof(line) - 1;     // was cut short to fit
        }
        (void)HAL_UART_Transmit(&DEBUG_UART_HANDLE, (uint8_t *)line, (uint16_t)length, UART_PRINT_TIMEOUT);
    }
    (void)watchdogRefresh();
}

/* Before the scheduler starts. Replaces the shared printWDResetState() + handleWatchdogReset() on the PDU. */
void bootSafetyPrintReport(void)
{
    char resetCause[PRINT_QUEUE_STRING_SIZE];

    (void)watchdogRefresh();
    formatResetCause(resetCause, sizeof(resetCause));
    reportLine("%s", resetCause);

    if (wdResetBoot)
    {
        reportLine("Watchdog reset occured!!! (%u in a row)\n", (unsigned int)wdResetCount);
        if (bootSafetyLoadsLockedOut())
        {
            reportLine("Too many in a row: loads stay OFF until GLVMS is cycled\n");
        }
        else if (wdResetCount > WD_RESET_QUICK_RECOVERIES)
        {
            reportLine("Loads are held off for %u ms\n", (unsigned int)WD_RESET_HOLD_MS);
        }
    }

    if (lastCrash.type == CRASH_HARD_FAULT)
    {
        reportLine("Last crash: hard fault at PC 0x%08lX, LR 0x%08lX\n", lastCrash.pc, lastCrash.lr);
        reportLine("            CFSR 0x%08lX, address 0x%08lX\n", lastCrash.cfsr, lastCrash.faultAddress);
    }
    else if (lastCrash.type == CRASH_STACK_OVERFLOW)
    {
        reportLine("Last crash: stack overflow in task '%s'\n", lastCrash.taskName);
    }

    if (clockFallback)
    {
        reportLine("CRYSTAL DID NOT START: running from the internal oscillator\n");
    }
    if (earlyErrors != 0U)
    {
        reportLine("%lu error(s) during start-up\n", earlyErrors);
    }
}

void bootSafetyService(void)
{
    uint32_t uptimeMs = HAL_GetTick();

    // Something failed before the RTOS was up (a peripheral init). Handle it the way Error_Handler() would have.
    if ((earlyErrors != 0U) && !earlyErrorsReported)
    {
        earlyErrorsReported = true;
        ERROR_PRINT("%lu error(s) during start-up, before the RTOS was running\n", earlyErrors);
        handleError();
    }

    // Can also be set long after boot (clock security system), so it is checked every time
    if (clockFallback && !clockReported)
    {
        clockReported = true;
        ERROR_PRINT("Crystal failed: running from the internal oscillator\n");
        sendDTC_WARNING_PDU_Clock_Fallback();
    }

    if (!resetReported && (uptimeMs >= BOOT_REPORT_DELAY_MS))
    {
        resetReported = true;
        if (wdResetBoot)
        {
            sendDTC_WARNING_PDU_Watchdog_Recovered(wdResetCount);
            if (bootSafetyLoadsLockedOut())
            {
                ERROR_PRINT("Loads are locked off after %u watchdog resets in a row\n", (unsigned int)wdResetCount);
                sendDTC_FATAL_WatchdogReset();
            }
        }
        if (lastCrash.type != CRASH_NONE)
        {
            uint32_t offset = 0U;
            if ((lastCrash.pc >= CODE_START) && (lastCrash.pc < CODE_END))
            {
                offset = lastCrash.pc - CODE_START;    // fits the DTC data field exactly (it goes through a float)
            }
            sendDTC_WARNING_PDU_Crashed(offset);
        }
    }

    // Ran long enough to call it healthy: the next watchdog reset counts as the first again
    if (!countCleared && (uptimeMs >= WD_RESET_HEALTHY_MS))
    {
        countCleared = true;
        BKP_WD_RESET_COUNT = WD_COUNT_MAGIC;
    }
}
