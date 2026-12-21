/*
 * PDU debug command line (UART).
 *
 * Loads are switched through the load channel manager like everywhere else (bsp.h macros / loadChannelSet), so a
 * command is a REQUEST: a load that is shed, tripped or held off by the battery protection stays off, and the list
 * commands say why. PDU_ChannelStatus is worked out and sent by loadChannelsPublishStatus(), never from here.
 *
 * A command may write ONE line with COMMAND_OUTPUT per call. Commands with more lines return pdTRUE to be called
 * again for the next line, and every call has to write something (the CLI task prints the buffer after each call).
 */
#include "controlStateMachine_mock.h"
#include "controlStateMachine.h"
#include <math.h>
#include <stdio.h>
#include <strings.h>
#include "bsp.h"
#include "debug.h"
#include "string.h"
#include "FreeRTOS.h"
#include "task.h"
#include "state_machine.h"
#include "FreeRTOS_CLI.h"
#include "lvMeasure.h"
#include "loadSensor.h"
#include "loadChannels.h"
#include "tempSensor.h"
#include "bootSafety.h"
#include "canReceive.h"
#include "pdu_can.h"

#define CLI_EVENT_TIMEOUT_MS        100U
#define CLI_TURN_ON_WAIT_MS         30U     // longer than one pass of the task that switches waiting loads on (20 ms)
#define TEST_OUTPUT_ON_TIME_MS      3000U
#define CHANNEL_CURRENT_OVERRIDE_MAX_A  100.0f

extern volatile uint8_t acc_fan_command_override;

/*********************************************************************************************************************/
/*-----------------------------------------------------Helpers-------------------------------------------------------*/
/*********************************************************************************************************************/
/*
 * A CLI parameter is a pointer into the command line and its length, not a terminated string, and the whole
 * parameter has to match (STR_EQ only compares as many characters as were typed, so "o" was both "on" and "off").
 * Upper or lower case.
 */
static bool paramIs(const char *param, BaseType_t len, const char *word)
{
    return (param != NULL) && (len > 0) && ((size_t)len == strlen(word)) &&
           (strncasecmp(param, word, (size_t)len) == 0);
}

// on / off, also 1 / 0. Returns false if it is neither.
static bool paramOnOff(const char *param, BaseType_t len, bool *on)
{
    if (paramIs(param, len, "on") || paramIs(param, len, "1"))
    {
        *on = true;
        return true;
    }
    if (paramIs(param, len, "off") || paramIs(param, len, "0"))
    {
        *on = false;
        return true;
    }
    return false;
}

// The whole parameter has to be a number
static bool paramUint(const char *param, BaseType_t len, unsigned int *value)
{
    if ((param == NULL) || (len <= 0) || (len > 9))
    {
        return false;
    }

    unsigned int result = 0U;
    for (BaseType_t i = 0; i < len; i++)
    {
        if ((param[i] < '0') || (param[i] > '9'))
        {
            return false;
        }
        result = (result * 10U) + (unsigned int)(param[i] - '0');
    }
    *value = result;
    return true;
}

// Whether a load is on and, if it was asked for and is not, why
static const char *channelStateName(PDU_Channels_t channel)
{
    if (loadChannelIsDriven(channel))
    {
        return "ON";
    }
    if (!loadChannelIsRequested(channel))
    {
        return "OFF";
    }

    uint8_t inhibits = loadChannelGetInhibits(channel);
    if ((inhibits & (LOAD_INHIBIT_TRIPPED | LOAD_INHIBIT_OVERCURRENT)) != 0U)
    {
        LoadChannelDiag_t diag;
        if (loadSensorGetChannelDiag(channel, &diag) && (diag.state == LOAD_PROT_LOCKED_OUT))
        {
            return "LOCKED OUT";
        }
        return "TRIPPED";
    }
    if ((inhibits & LOAD_INHIBIT_NOT_ALLOWED) != 0U)
    {
        return "not allowed";
    }
    if (loadChannelsGetCutoff())
    {
        return "held off";      // start-up hold, battery cut-off or watchdog reset hold: see the power command
    }
    if (loadChannelIsShed(channel))
    {
        return "shed";
    }
    if ((inhibits & LOAD_INHIBIT_CYCLING) != 0U)
    {
        return "power cycling";
    }
    return "starting";          // waiting its turn, loads are switched on 10 ms apart
}

// Give a load that was just asked for the time to be switched on, so what is reported next is where it ended up
static void waitForTurnOn(PDU_Channels_t channel)
{
    if (loadChannelIsWaiting(channel))
    {
        vTaskDelay(pdMS_TO_TICKS(CLI_TURN_ON_WAIT_MS));
    }
}

/*********************************************************************************************************************/
/*----------------------------------------------------Commands-------------------------------------------------------*/
/*********************************************************************************************************************/
BaseType_t debugUartOverCan(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    COMMAND_OUTPUT("isUartOverCanEnabled: %u\n", isUartOverCanEnabled);

    return pdFALSE;
}
static const CLI_Command_Definition_t debugUartOverCanCommandDefinition =
{
    "isUartOverCanEnabled",
    "isUartOverCanEnabled help string",
    debugUartOverCan,
    0 /* Number of parameters */
};

typedef enum {
    CHANNEL_LIST_CURRENT,
    CHANNEL_LIST_RAW,
    CHANNEL_LIST_STATE,
} ChannelListKind_t;

// Writes one channel per call and returns pdTRUE until the last one (same mechanism as the CLI's help command), so
// the whole list comes out without going through the small debug print queue.
static BaseType_t channelListNext(char *writeBuffer, size_t writeBufferLength, ChannelListKind_t kind)
{
    static int next = 0;
    int i = next;
    PDU_Channels_t channel = (PDU_Channels_t)i;
    const char *overrideStr = loadSensorIsCurrentOverridden(channel) ? " (override)" : "";

    switch (kind)
    {
        case CHANNEL_LIST_CURRENT:
            COMMAND_OUTPUT("[%s] %s: %s %.3f A%s\r\n", channelLabels[i], channelNames[i],
                           channelStateName(channel), channelCurrents.meas_a[i], overrideStr);
            break;
        case CHANNEL_LIST_RAW:
            COMMAND_OUTPUT("[%s] %s: %lu%s\r\n", channelLabels[i], channelNames[i],
                           (unsigned long)rawADC3Buffer[i], overrideStr);
            break;
        case CHANNEL_LIST_STATE:
        default:
            COMMAND_OUTPUT("[%s] %s: %s\r\n", channelLabels[i], channelNames[i], channelStateName(channel));
            break;
    }

    next++;
    if (next >= NUM_PDU_CHANNELS)
    {
        next = 0;
        return pdFALSE;
    }
    return pdTRUE;
}

BaseType_t getChannelCurrents(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    return channelListNext(writeBuffer, writeBufferLength, CHANNEL_LIST_CURRENT);
}

static const CLI_Command_Definition_t getChannelCurrentsCommandDefinition =
{
    "getChannels",
    "getChannels:\r\n Print every load channel's label, state and current\r\n",
    getChannelCurrents,
    0,
};

BaseType_t getChannelsRaw(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    return channelListNext(writeBuffer, writeBufferLength, CHANNEL_LIST_RAW);
}

static const CLI_Command_Definition_t getChannelsRawDefinition =
{
    "adcRaw",
    "adcRaw:\r\n Print every load channel's label and raw ADC count\r\n",
    getChannelsRaw,
    0,
};

BaseType_t getChannelStates(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    return channelListNext(writeBuffer, writeBufferLength, CHANNEL_LIST_STATE);
}

static const CLI_Command_Definition_t getChannelStatesDefinition =
{
    "channelStates",
    "channelStates:\r\n List every load channel label and name with its state (and why it is off)\r\n",
    getChannelStates,
    0,
};

// One line for the current sense path, then one line per channel with everything the protection knows about it
BaseType_t getChannelDiag(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static int next = -1;

    if (next < 0)
    {
        COMMAND_OUTPUT("Current sense %s, zero %.0f counts. heat 100%% = wire limit trip\r\n",
                       loadSensorSenseValid() ? "ok" : "NOT VALID (protection paused)",
                       (double)loadSensorZeroCounts());
        next = 0;
        return pdTRUE;
    }

    PDU_Channels_t channel = (PDU_Channels_t)next;
    LoadChannelDiag_t diag;

    if (loadSensorGetChannelDiag(channel, &diag))
    {
        const char *lastFault = (diag.lastFault == LOAD_FAULT_TRIPPED) ? "trip" :
                                (diag.lastFault == LOAD_FAULT_OVERCURRENT) ? "overcur" : "none";

        // The longest possible line is 99 characters, which is all the output buffer holds. openLoad is only ever
        // set while the load is on and offStateHigh while it is off, so one of the two at most.
        COMMAND_OUTPUT("[%s] %s %.2fA raw=%u lim=%.1f heat=%u%% trips=%u last=%s%s\r\n",
                       channelLabels[next], channelStateName(channel), (double)diag.amps, (unsigned int)diag.raw,
                       (double)diag.limitAmps, (unsigned int)diag.heatPercent, (unsigned int)diag.trips, lastFault,
                       diag.openLoad ? " OPEN-LOAD" : diag.offStateHigh ? " OFF-HIGH" : "");
    }
    else
    {
        COMMAND_OUTPUT("[%s] no data\r\n", channelLabels[next]);
    }

    next++;
    if (next >= NUM_PDU_CHANNELS)
    {
        next = -1;
        return pdFALSE;
    }
    return pdTRUE;
}

static const CLI_Command_Definition_t getChannelDiagDefinition =
{
    "channelDiag",
    "channelDiag:\r\n Per channel: state, current, raw count, wire limit, heat, trips, last fault\r\n",
    getChannelDiag,
    0,
};

BaseType_t getBusMeasurements(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static int next = 0;

    if (next < NUM_ADC1_CHANNELS)
    {
        COMMAND_OUTPUT("%s: %f\r\n", diagnosticChannelNames[next], (double)busResults.busMeas_a[next]);
        next++;
        return pdTRUE;
    }

    COMMAND_OUTPUT("I_Main (both paths): %f\r\n", (double)busResults.meas_s.I_Main_A);
    next = 0;
    return pdFALSE;
}

static const CLI_Command_Definition_t getBusMeasurementCommandDefinition =
{
    "getBusMeas",
    "getBusMeas:\r\n Print all voltages/currents on the bus\r\n",
    getBusMeasurements,
    0,
};

BaseType_t getBusRaw(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    printRawADCVals();
    writeBuffer[0] = '\0';
    return pdFALSE;
}

static const CLI_Command_Definition_t getBusRawDefinition =
{
    "busRaw",
    "busRaw:\r\n Print all the raw ADC values for the bus measurements\r\n",
    getBusRaw,
    0,
};

// Sources, battery state, load shedding and faults as the power supervisor sees them
BaseType_t getPowerStatus(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static int line = 0;
    static LvPowerStatus_t status;

    if (line == 0)
    {
        lvGetPowerStatus(&status);  // one snapshot for all the lines
    }

    switch (line)
    {
        case 0:
            COMMAND_OUTPUT("Bus %.2f V | DCDC %.2f V %.1f A (imon %.1f) | LiPo %.2f V %.1f A (imon %.1f)\r\n",
                           (double)status.vBus, (double)status.vDcdc, (double)status.iDcdc, (double)status.imonDcdc,
                           (double)status.vLipo, (double)status.iLipo, (double)status.imonLipo);
            break;
        case 1:
            COMMAND_OUTPUT("Source %s | battery %s | shed level %u | loads %s\r\n",
                           status.supervisorRunning ? psSourceName(status.supervisor.source) : "(supervisor not run)",
                           psBatteryName(status.supervisor.battery), (unsigned int)status.supervisor.shedLevel,
                           status.loadsHeld ? "HELD OFF" : "free");
            break;
        case 2:
            COMMAND_OUTPUT("DCDC: present=%u supplying=%u fault=%u overvolt=%u missing=%u FLT=%s test switch=%s\r\n",
                           status.supervisor.dcdcPresent, status.supervisor.dcdcSupplying,
                           status.supervisor.dcdcPathFault, status.supervisor.dcdcOvervoltage,
                           status.supervisor.dcdcMissing, status.dcdcFltPin ? "ACTIVE" : "none",
                           status.dcdcPathOff ? "OFF" : "on");
            break;
        case 3:
            COMMAND_OUTPUT("LiPo: supplying=%u fault=%u FLT=%s path=%s%s | pack temp %s | FET overtemp=%u\r\n",
                           status.supervisor.lipoSupplying, status.supervisor.lipoPathFault,
                           status.lipoFltPin ? "ACTIVE" : "none", status.lipoPathOpen ? "OPEN" : "closed",
                           status.lipoPathForcedOpen ? " (CLI)" : "", psPackTempName(status.supervisor.packTrip),
                           status.supervisor.pathOvertemp);
            break;
        case 4:
        default:
            COMMAND_OUTPUT("ADC1 %s restarts=%lu | VREF+ %.0f mV%s | sense %s zero=%.0f | flags 0x%04X\r\n",
                           status.adcValid ? "ok" : "FAULT", (unsigned long)status.adcRestarts,
                           (double)status.vrefMv, status.vrefFault ? " FAULT" : "",
                           loadSensorSenseValid() ? "ok" : "FAULT", (double)loadSensorZeroCounts(),
                           (unsigned int)status.flags);
            line = 0;
            return pdFALSE;
    }

    line++;
    return pdTRUE;
}

static const CLI_Command_Definition_t getPowerStatusDefinition =
{
    "power",
    "power:\r\n Print sources, battery state, load shedding and power path faults\r\n",
    getPowerStatus,
    0,
};

// Why the board last reset, and what it is doing about it
BaseType_t getBootInfo(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static int line = 0;

    switch (line)
    {
        case 0:
            COMMAND_OUTPUT("Watchdog reset before this boot: %s (%u in a row) | loads %s\r\n",
                           bootSafetyWatchdogResetBoot() ? "YES" : "no", (unsigned int)bootSafetyWatchdogResetCount(),
                           bootSafetyLoadsLockedOut() ? "LOCKED OUT until GLVMS is cycled" :
                           bootSafetyLoadsHeld() ? "held off for now" : "not held");
            break;
        case 1:
            COMMAND_OUTPUT("Clock: %s | errors during start-up: %lu\r\n",
                           bootSafetyOnFallbackClock() ? "INTERNAL OSCILLATOR (crystal failed)" : "crystal",
                           (unsigned long)bootSafetyEarlyErrorCount());
            break;
        case 2:
        default:
        {
            CrashRecord_t crash;
            bootSafetyGetCrashRecord(&crash);

            if (crash.type == CRASH_HARD_FAULT)
            {
                COMMAND_OUTPUT("Last crash: hard fault PC 0x%08lX LR 0x%08lX CFSR 0x%08lX address 0x%08lX\r\n",
                               (unsigned long)crash.pc, (unsigned long)crash.lr, (unsigned long)crash.cfsr,
                               (unsigned long)crash.faultAddress);
            }
            else if (crash.type == CRASH_STACK_OVERFLOW)
            {
                COMMAND_OUTPUT("Last crash: stack overflow in task '%s'\r\n", crash.taskName);
            }
            else
            {
                COMMAND_OUTPUT("Last crash: none recorded\r\n");
            }
            line = 0;
            return pdFALSE;
        }
    }

    line++;
    return pdTRUE;
}

static const CLI_Command_Definition_t getBootInfoDefinition =
{
    "bootInfo",
    "bootInfo:\r\n Print watchdog resets, the clock source and the last crash record\r\n",
    getBootInfo,
    0,
};

BaseType_t setChannelCurrent(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t labelLen;
    BaseType_t valueLen;

    const char *labelParam = FreeRTOS_CLIGetParameter(commandString, 1, &labelLen);
    const char *currentParam = FreeRTOS_CLIGetParameter(commandString, 2, &valueLen);

    int channelIdx = channelFromLabel(labelParam, (size_t)labelLen);
    if (channelIdx < 0) {
        COMMAND_OUTPUT("Unknown channel label. Run channelStates to list the labels\r\n");
        return pdFALSE;
    }

    if (paramIs(currentParam, valueLen, "off") || paramIs(currentParam, valueLen, "clear")) {
        loadSensorClearCurrentOverride((PDU_Channels_t)channelIdx);
        COMMAND_OUTPUT("%s: override cleared, reporting measured current\r\n", channelLabels[channelIdx]);
        return pdFALSE;
    }

    float current;
    if ((currentParam == NULL) || (sscanf(currentParam, "%f", &current) != 1) || !isfinite(current) ||
        (current < 0.0f) || (current > CHANNEL_CURRENT_OVERRIDE_MAX_A)) {
        COMMAND_OUTPUT("Current must be a number of amps from 0 to %.0f, or off\r\n",
                       (double)CHANNEL_CURRENT_OVERRIDE_MAX_A);
        return pdFALSE;
    }

    loadSensorSetCurrentOverride((PDU_Channels_t)channelIdx, current);
    COMMAND_OUTPUT("%s: reporting %.3f A (override). While the load is on its protection acts on this\r\n",
                   channelLabels[channelIdx], (double)current);
    return pdFALSE;
}
static const CLI_Command_Definition_t setChannelCurrentCommandDefinition =
{
    "channelCurrent",
    "channelCurrent <label> <amps|off>:\r\n  Force a load's reported current (protection acts on it)\r\n",
    setChannelCurrent,
    2 /* Number of parameters */
};

BaseType_t mockCritical(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    if (fsmSendEvent(&mainFsmHandle, EV_HV_CriticalFailure, CLI_EVENT_TIMEOUT_MS) == HAL_OK) {
        COMMAND_OUTPUT("Critical failure event sent\r\n");
    } else {
        COMMAND_OUTPUT("Failed to send the event\r\n");
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t criticalCommandDefinition =
{
    "critical",
    "critical:\r\n  Generates a HV critical failure event\r\n",
    mockCritical,
    0 /* Number of parameters */
};

BaseType_t boardEnableCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * onOffParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);

    bool onOff = false;
    if (!paramOnOff(onOffParam, paramLen, &onOff)) {
        COMMAND_OUTPUT("Second parameter must be on or off\r\n");
        return pdFALSE;
    }

    const char * boardParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (paramIs(boardParam, paramLen, "BMU")) {
        COMMAND_OUTPUT("Turning BMU %s\n", onOff?"on":"off");
        if (onOff) {
            BMU_EN;
        } else {
            BMU_DISABLE;
        }
    } else if (paramIs(boardParam, paramLen, "VCU")) {
        COMMAND_OUTPUT("Turning VCU %s\n", onOff?"on":"off");
        if (onOff) {
            VCU_EN;
        } else {
            VCU_DISABLE;
        }
    } else if (paramIs(boardParam, paramLen, "MOTEC")) {
        COMMAND_OUTPUT("Turning MOTEC %s\n", onOff?"on":"off");
        if (onOff) {
            MOTEC_EN;
        } else {
            MOTEC_DISABLE;
        }
    } else if (paramIs(boardParam, paramLen, "ALL")) {
        COMMAND_OUTPUT("Turning ALL %s\n", onOff?"on":"off");
        if (onOff) {
            turnBoardsOn();
        } else {
            turnBoardsOff();
        }
    } else {
        COMMAND_OUTPUT("First parameter must be BMU, VCU, MOTEC or ALL\r\n");
        return pdFALSE;
    }

    (void)loadChannelsPublishStatus();

    return pdFALSE;
}

static const CLI_Command_Definition_t boardEnableCommandDefinition =
{
    "board",
    "board <BMU|VCU|MOTEC|ALL> <on|off>:\r\n  Turn on/off board\r\n",
    boardEnableCommand,
    2 /* Number of parameters */
};

BaseType_t channelEnableCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * onOffParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);

    bool onOff = false;
    if (!paramOnOff(onOffParam, paramLen, &onOff)) {
        COMMAND_OUTPUT("Second parameter must be on or off\r\n");
        return pdFALSE;
    }

    const char *labelParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    int channelIdx = channelFromLabel(labelParam, (size_t)paramLen);
    if (channelIdx < 0) {
        COMMAND_OUTPUT("Unknown channel label. Run channelStates to list the labels\r\n");
        return pdFALSE;
    }

    PDU_Channels_t channel = (PDU_Channels_t)channelIdx;

    // Off then on also re-arms a load that is locked out after tripping
    loadChannelSet(channel, onOff);
    if (onOff) {
        waitForTurnOn(channel);
    }
    (void)loadChannelsPublishStatus();

    // What it was asked for and where it actually ended up
    COMMAND_OUTPUT("%s [%s]: asked for %s, now %s\r\n", channelNames[channelIdx], channelLabels[channelIdx],
                   onOff ? "on" : "off", channelStateName(channel));

    return pdFALSE;
}

static const CLI_Command_Definition_t channelEnableCommandDefinition =
{
    "channel",
    "channel <label> <on|off>:\r\n  Switch a load on/off. Labels: run channelStates\r\n",
    channelEnableCommand,
    2 /* Number of parameters */
};

/*
 * Bench test switches for the two power paths.
 *   lipo off   holds the LiPo path open. With no DCDC the board loses power about 0.1 s later.
 *   lipo on    gives the path back to the power supervisor. It does not force the path closed: if the battery
 *              protection wants it open (low voltage, pack over temperature) it stays open.
 *   dcdc       MCU_DCDC_PATH_OFF, only used for testing. The supervisor treats the DCDC as absent while it is off.
 */
BaseType_t powerPathCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char *pathParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    bool isLipo = paramIs(pathParam, paramLen, "lipo");
    bool isDcdc = paramIs(pathParam, paramLen, "dcdc");
    if (!isLipo && !isDcdc)
    {
        COMMAND_OUTPUT("First parameter must be lipo or dcdc\r\n");
        return pdFALSE;
    }

    const char *onOffParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);
    bool connect = false;
    if (!paramOnOff(onOffParam, paramLen, &connect))
    {
        COMMAND_OUTPUT("Second parameter must be on or off\r\n");
        return pdFALSE;
    }

    if (isLipo)
    {
        lvSetLipoPathForcedOpen(!connect);
        if (connect)
        {
            COMMAND_OUTPUT("lipo path handed back to the power supervisor (see the power command)\r\n");
        }
        else
        {
            COMMAND_OUTPUT("lipo path held OPEN. With no DCDC the board loses power now\r\n");
        }
    }
    else
    {
        if (connect)
        {
            DCDC_PATH_CONNECT;
        }
        else
        {
            DCDC_PATH_DISCONNECT;
        }
        COMMAND_OUTPUT("dcdc path %s\r\n", connect ? "connected" : "DISCONNECTED");
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t powerPathCommandDefinition =
{
    "path",
    "path <lipo|dcdc> <on|off>:\r\n  Open a power path / give it back (lipo off, no DCDC = board off)\r\n",
    powerPathCommand,
    2 /* Number of parameters */
};

BaseType_t powerPathStatusCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    (void)commandString;
    COMMAND_OUTPUT("lipo %s FLT=%s | dcdc %s FLT=%s\r\n",
                   READ_LIPO_PATH_DISCONNECTED ? "OFF" : "on", (READ_LIPO_FLT_PIN == GPIO_PIN_RESET) ? "ACTIVE" : "none",
                   READ_DCDC_PATH_DISCONNECTED ? "OFF" : "on", (READ_DCDC_FLT_PIN == GPIO_PIN_RESET) ? "ACTIVE" : "none");
    return pdFALSE;
}

static const CLI_Command_Definition_t powerPathStatusCommandDefinition =
{
    "pathStatus",
    "pathStatus:\r\n  Print the state and fault pin of the lipo and dcdc power paths\r\n",
    powerPathStatusCommand,
    0 /* Number of parameters */
};

BaseType_t mockEMEnableDisable(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    uint32_t event;

    if (paramIs(param, paramLen, "enable")) {
        event = EV_EM_Enable;
    } else if (paramIs(param, paramLen, "disable")) {
        event = EV_EM_Disable;
    } else {
        COMMAND_OUTPUT("Parameter must be enable or disable\r\n");
        return pdFALSE;
    }

    // This is a task, not an interrupt: the ISR version of this call must not be used here
    if (fsmSendEvent(&mainFsmHandle, event, CLI_EVENT_TIMEOUT_MS) == HAL_OK) {
        COMMAND_OUTPUT("EM %s event sent\r\n", (event == EV_EM_Enable) ? "enable" : "disable");
    } else {
        COMMAND_OUTPUT("Failed to send the event\r\n");
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t emEnableDisableCommandDefinition =
{
    "em",
    "em <enable|disable>:\r\n  Generates either em <enable|disable> event\r\n",
    mockEMEnableDisable,
    1 /* Number of parameters */
};

BaseType_t printState(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    COMMAND_OUTPUT("Main: %s\n", mainStateName(fsmGetState(&mainFsmHandle)));
    return pdFALSE;

}
static const CLI_Command_Definition_t printStateCommandDefinition =
{
    "state",
    "state:\r\n  Output current state of all state machines\r\n",
    printState,
    0 /* Number of parameters */
};

/*
 * Bench check of the outputs: each load in turn is switched on for 3 s, its state and current are printed and it is
 * switched off again. One load per call, so a line comes out every 3 s and the CLI task sleeps in between.
 * Loads that are already on are left alone (use "board ALL off" first to include the boards), and the inverter is
 * only included while the VCU is off, because switching it makes the PDU tell the VCU that the motor controllers
 * are on. Not for a car that is running.
 */
BaseType_t testOutput(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static int next = 0;
    PDU_Channels_t channel = (PDU_Channels_t)next;

    if (loadChannelIsRequested(channel))
    {
        COMMAND_OUTPUT("[%s] %s: skipped, it is already asked for (%s)\r\n", channelLabels[next], channelNames[next],
                       channelStateName(channel));
    }
    else if ((channel == INV_Channel) && loadChannelIsRequested(VCU_Channel))
    {
        COMMAND_OUTPUT("[%s] %s: skipped while the VCU is on (use invEnable)\r\n", channelLabels[next],
                       channelNames[next]);
    }
    else
    {
        loadChannelSet(channel, true);
        vTaskDelay(pdMS_TO_TICKS(TEST_OUTPUT_ON_TIME_MS));

        const char *state = channelStateName(channel);
        float amps = channelCurrents.meas_a[next];
        LoadChannelDiag_t diag;
        bool openLoad = loadSensorGetChannelDiag(channel, &diag) && diag.openLoad;

        loadChannelSet(channel, false);

        COMMAND_OUTPUT("[%s] %s: %s %.3f A%s\r\n", channelLabels[next], channelNames[next], state, (double)amps,
                       openLoad ? " (open load: nothing connected?)" : "");
    }

    next++;
    if (next >= NUM_PDU_CHANNELS)
    {
        next = 0;
        return pdFALSE;
    }
    return pdTRUE;
}
static const CLI_Command_Definition_t testOutputCommandDefinition =
{
    "testOutput",
    "testOutput:\r\n  Bench only. Each load that is off: on for 3 s, print state and current, off\r\n",
    testOutput,
    0 /* Number of parameters */
};

BaseType_t controlFans(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    unsigned int selection;

    const char *selectionParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (!paramUint(selectionParam, paramLen, &selection) || (selection > 3U)) {
        COMMAND_OUTPUT("Parameter must be 0, 1, 2 or 3\r\n");
        return pdFALSE;
    }

    switch (selection)
    {
        case 0:
            COMMAND_OUTPUT("Turning all fans off!\r\n");
            ACC_FANS_1_DISABLE;
            ACC_FANS_2_DISABLE;
            ACC_FANS_3_DISABLE;
            RADIATOR_1_DISABLE;
            RADIATOR_2_DISABLE;
            acc_fan_command_override = 0;
            break;
        case 1:
            COMMAND_OUTPUT("Turning radiator fan on!\r\n");
            RADIATOR_1_EN;
            RADIATOR_2_EN;
            break;
        case 2:
            COMMAND_OUTPUT("Turning accumulator fans on!\r\n");
            acc_fan_command_override = 1;
            ACC_FANS_1_EN;
            ACC_FANS_2_EN;
            ACC_FANS_3_EN;
            break;
        case 3:
        default:
            COMMAND_OUTPUT("Turning all fans on!\r\n");
            acc_fan_command_override = 1;
            ACC_FANS_1_EN;
            ACC_FANS_2_EN;
            ACC_FANS_3_EN;
            RADIATOR_1_EN;
            RADIATOR_2_EN;
            break;
    }

    (void)loadChannelsPublishStatus();

    return pdFALSE;
}
static const CLI_Command_Definition_t controlFansCommandDefinition =
{
    "controlFans",
    "controlFans <0|1|2|3>:\r\n 0: all fans off, 1: radiator fans on, 2: acc. fans on, 3: all on\r\n",
    controlFans,
    1 /* Number of parameters */
};

BaseType_t controlPumps(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    unsigned int selection;

    const char *selectionParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (!paramUint(selectionParam, paramLen, &selection) || (selection > 3U)) {
        COMMAND_OUTPUT("Parameter must be 0, 1, 2 or 3\r\n");
        return pdFALSE;
    }

    if (selection & 0x1)
    {
        PUMP_1_EN;
    }
    else
    {
        PUMP_1_DISABLE;
    }
    if (selection & 0x2)
    {
        PUMP_2_EN;
    }
    else
    {
        PUMP_2_DISABLE;
    }

    (void)loadChannelsPublishStatus();

    COMMAND_OUTPUT("Pump 1 %s, pump 2 %s\r\n", (selection & 0x1) ? "on" : "off", (selection & 0x2) ? "on" : "off");
    return pdFALSE;
}
static const CLI_Command_Definition_t controlPumpsCommandDefinition =
{
    "controlPumps",
    "controlPumps <0|1|2|3>:\r\n 0: both off, 1: pump 1 (HC1) on, 2: pump 2 (HC2) on, 3: both on\r\n",
    controlPumps,
    1 /* Number of parameters */
};

BaseType_t invEnable(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    bool on = false;

    const char *selectionParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (!paramOnOff(selectionParam, paramLen, &on)) {
        COMMAND_OUTPUT("Parameter must be 0 or 1\r\n");
        return pdFALSE;
    }

    if (on)
    {
        INVERTER_EN;
        waitForTurnOn(INV_Channel);
    }
    else
    {
        INVERTER_DISABLE;
    }

    // The VCU takes this message as "motor controllers on / off", whatever the state machine is doing
    (void)loadChannelsPublishStatus();

    COMMAND_OUTPUT("Inverter: asked for %s, now %s\r\n", on ? "on" : "off", channelStateName(INV_Channel));
    return pdFALSE;
}
static const CLI_Command_Definition_t invEnableCommandDefinition =
{
    "invEnable",
    "invEnable <0|1>:\r\n Turn off/on motor controller\r\n",
    invEnable,
    1 /* Number of parameters */
};

/*
 * Sets the brake signal as if a VCU_Data message had arrived and runs the brake light logic on it. With the VCU
 * running, its next message (it sends them continuously) puts the real value back.
 */
BaseType_t fakeBrake(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    unsigned int brakeValue;

    const char *selectionParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    // Validate input
    if (!paramUint(selectionParam, paramLen, &brakeValue) || (brakeValue > 100U)) {
        COMMAND_OUTPUT("Error: invalid brake percent. Acceptable range is 0-100!\r\n");
        return pdFALSE;
    }

    BrakePercent = brakeValue;
    CAN_Msg_VCU_Data_Callback();

    COMMAND_OUTPUT("BrakePercent = %u, brake light %s\r\n", brakeValue, channelStateName(Brake_Light_Channel));

    return pdFALSE;
}

static const CLI_Command_Definition_t fakeBrakeCommandDefinition =
{
    "fakeBrake",
    "fakeBrake <brakeValue>:\r\n  Mock value for BrakePercent (0-100), drives the brake light\r\n",
    fakeBrake,
    1 /* Number of parameters */
};

BaseType_t auxEnable(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    unsigned int auxChannel;
    bool power = false;

    const char *channelParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    bool channelOk = paramUint(channelParam, paramLen, &auxChannel) && (auxChannel >= 1U) && (auxChannel <= 4U);

    const char *stateParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);
    bool stateOk = paramOnOff(stateParam, paramLen, &power);

    if (!channelOk || !stateOk) {
        COMMAND_OUTPUT("Usage: auxEnable <1-4> <0|1>\r\n");
        return pdFALSE;
    }

    PDU_Channels_t channel;
    switch (auxChannel)
    {
        case 1:  channel = Transponder_Channel; break;
        case 2:  channel = Radiator_Channel_2; break;
        case 3:  channel = ACC_Fans_Channel_3; break;
        case 4:
        default: channel = Lap_Beacon_Channel; break;
    }

    loadChannelSet(channel, power);
    if (power) {
        waitForTurnOn(channel);
    }
    (void)loadChannelsPublishStatus();

    COMMAND_OUTPUT("%s: asked for %s, now %s\r\n", channelNames[channel], power ? "on" : "off",
                   channelStateName(channel));

    return pdFALSE;
}

static const CLI_Command_Definition_t auxEnableCommandDefinition =
{
    "auxEnable",
    "auxEnable <1-4> <0|1>:\r\n Off/on for 1: Transponder, 2: Rad. fan 2, 3: Acc. fan 5, 4: Lap beacon\r\n",
    auxEnable,
    2 /* Number of parameters */
};

BaseType_t getPduTemp(char *writeBuffer, size_t writeBufferLength, const char *commandString)
{
    (void)commandString;

    GPIO_PinState alertPin = READ_TEMP_ALERT_PIN;
    const char *alertStr = (alertPin == GPIO_PIN_RESET) ? "ACTIVE" : "INACTIVE";

    // Raw/converted come from the temp task's last I2C read (the CLI never touches the bus itself, so it can't
    // collide with the task). cached is what gets published on CAN.
    TempSensorDebug_t dbg;
    tempSensorGetDebug(&dbg);

    const char *statusStr = "NONE";
    if (dbg.haveStatus)
    {
        statusStr = (dbg.lastReadStatus == HAL_OK)   ? "OK"   :
                    (dbg.lastReadStatus == HAL_BUSY) ? "BUSY" :
                    (dbg.lastReadStatus == HAL_TIMEOUT) ? "TMO" : "ERR";
    }

    // Everything on one line (output buffer is only 100 chars)
    if (dbg.haveRaw)
    {
        COMMAND_OUTPUT("Temp raw=0x%04X conv=%.2fC cache=%.2fC %s ALERT=%s rd=%s age=%lums\r\n",
                       (unsigned)dbg.rawReg, dbg.convertedC, dbg.cachedC, dbg.cachedValid ? "valid" : "INVALID",
                       alertStr, statusStr, (unsigned long)dbg.ageMs);
    }
    else
    {
        COMMAND_OUTPUT("Temp raw=none conv=none cache=%.2fC %s ALERT=%s rd=%s init=%s\r\n",
                       dbg.cachedC, dbg.cachedValid ? "valid" : "INVALID", alertStr, statusStr,
                       dbg.initialized ? "yes" : "no");
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t getPduTempCommandDefinition =
{
    "getPduTemp",
    "getPduTemp:\r\n Print raw, converted and cached PDU temp, ALERT pin and last read status\r\n",
    getPduTemp,
    0 /* Number of parameters */
};

BaseType_t getTemps(char *writeBuffer, size_t writeBufferLength, const char *commandString)
{
    (void)commandString;
    static uint8_t index = 0U;

    NtcReading_t reading;
    bool valid = tempSensorGetNtc((BoardNtc_t)index, &reading);
    const char *statusStr = (reading.status == NTC_OK) ? "OK" : (reading.status == NTC_OPEN) ? "OPEN" : "SHORT";

    if (!reading.enabled)
    {
        COMMAND_OUTPUT("%s: disabled\r\n", reading.label ? reading.label : "none");
    }
    else if (reading.notFitted)
    {
        // Optional thermistor that has read open ever since boot: most likely unplugged
        COMMAND_OUTPUT("%s: raw=%u not detected (open since boot), NO protection from it\r\n",
                       reading.label ? reading.label : "none", (unsigned)reading.raw);
    }
    else if (valid)
    {
        COMMAND_OUTPUT("%s: raw=%u R=%.0f T=%.2fC %s\r\n", reading.label, (unsigned)reading.raw, reading.ohms, reading.tempC, statusStr);
    }
    else
    {
        COMMAND_OUTPUT("%s: raw=%u R=%.0f T=invalid %s\r\n", reading.label ? reading.label : "none", (unsigned)reading.raw, reading.ohms, statusStr);
    }

    index++;
    if (index >= NUM_BOARD_NTCS)
    {
        index = 0U;
        return pdFALSE;
    }
    return pdTRUE;
}

static const CLI_Command_Definition_t getTempsCommandDefinition =
{
    "temps",
    "temps:\r\n Print raw, resistance, temp and fault state of each board NTC\r\n",
    getTemps,
    0 /* Number of parameters */
};

HAL_StatusTypeDef mockStateMachineInit()
{
    static const CLI_Command_Definition_t *const commands[] = {
        &debugUartOverCanCommandDefinition,
        &criticalCommandDefinition,
        &emEnableDisableCommandDefinition,
        &printStateCommandDefinition,
        &setChannelCurrentCommandDefinition,
        &testOutputCommandDefinition,
        &boardEnableCommandDefinition,
        &channelEnableCommandDefinition,
        &powerPathCommandDefinition,
        &powerPathStatusCommandDefinition,
        &getPowerStatusDefinition,
        &getBootInfoDefinition,
        &getChannelCurrentsCommandDefinition,
        &getChannelsRawDefinition,
        &getChannelStatesDefinition,
        &getChannelDiagDefinition,
        &controlPumpsCommandDefinition,
        &controlFansCommandDefinition,
        &invEnableCommandDefinition,
        &fakeBrakeCommandDefinition,
        &auxEnableCommandDefinition,
        &getBusRawDefinition,
        &getBusMeasurementCommandDefinition,
        &getPduTempCommandDefinition,
        &getTempsCommandDefinition,
    };

    for (size_t i = 0U; i < (sizeof(commands) / sizeof(commands[0])); i++) {
        if (FreeRTOS_CLIRegisterCommand(commands[i]) != pdPASS) {
            return HAL_ERROR;
        }
    }

    return HAL_OK;
}
