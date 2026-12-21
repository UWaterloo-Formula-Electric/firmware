#include "controlStateMachine_mock.h"
#include "controlStateMachine.h"
#include "debug.h"
#include "string.h"
#include "state_machine.h"
#include "FreeRTOS_CLI.h"
#include "lvMeasure.h"
#include "loadSensor.h"
#include "tempSensor.h"
#include "canReceive.h"
#include "pdu_can.h"

extern volatile uint8_t acc_fan_command_override;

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
    const char *overrideStr = loadSensorIsCurrentOverridden((PDU_Channels_t)i) ? " (override)" : "";

    switch (kind)
    {
        case CHANNEL_LIST_CURRENT:
            COMMAND_OUTPUT("[%s] %s: %s %.3f A%s\r\n", channelLabels[i], channelNames[i],
                           isChannelOn((uint8_t)i) ? "ON" : "OFF", channelCurrents.meas_a[i], overrideStr);
            break;
        case CHANNEL_LIST_RAW:
            COMMAND_OUTPUT("[%s] %s: %lu%s\r\n", channelLabels[i], channelNames[i],
                           (unsigned long)rawADC3Buffer[i], overrideStr);
            break;
        case CHANNEL_LIST_STATE:
        default:
            COMMAND_OUTPUT("[%s] %s: %s\r\n", channelLabels[i], channelNames[i],
                           isChannelOn((uint8_t)i) ? "ON" : "OFF");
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
    "getChannels:\r\n Print every load channel's label, on/off state and current\r\n",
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
    "channelStates:\r\n List every load channel label and name with its on/off state\r\n",
    getChannelStates,
    0,
};

BaseType_t getBusMeasurements(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    for (int i = 0; i < NUM_ADC1_CHANNELS; i++) {
        DEBUG_PRINT("%s: %f\r\n", diagnosticChannelNames[i], busResults.busMeas_a[i]);
    }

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
    return pdFALSE;
}

static const CLI_Command_Definition_t getBusRawDefinition =
{
    "busRaw",
    "busRaw:\r\n Print all the raw ADC values for the bus measurements\r\n",
    getBusRaw,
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

    if ((valueLen == 3 && strncmp(currentParam, "off", 3) == 0) || (valueLen == 5 && strncmp(currentParam, "clear", 5) == 0)) {
        loadSensorClearCurrentOverride((PDU_Channels_t)channelIdx);
        COMMAND_OUTPUT("%s: override cleared, reporting measured current\r\n", channelLabels[channelIdx]);
        return pdFALSE;
    }

    float current;
    if (sscanf(currentParam, "%f", &current) != 1) {
        COMMAND_OUTPUT("Current must be a number in amps, or off\r\n");
        return pdFALSE;
    }

    loadSensorSetCurrentOverride((PDU_Channels_t)channelIdx, current);
    COMMAND_OUTPUT("%s: reporting %.3f A (override)\r\n", channelLabels[channelIdx], current);
    return pdFALSE;
}
static const CLI_Command_Definition_t setChannelCurrentCommandDefinition =
{
    "channelCurrent",
    "channelCurrent <label> <amps|off>:\r\n  Force a load's reported current. Labels: channelStates\r\n",
    setChannelCurrent,
    2 /* Number of parameters */
};

BaseType_t setBusVoltage(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    float voltage;

    const char *voltageParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(voltageParam, "%f", &voltage);
    COMMAND_OUTPUT("Bus voltage = %f V\n", voltage);

    ADC1_Buffer[V_Bus_Channel] = voltage * ADC1_TO_VOLTS_DIVIDER;
    return pdFALSE;
}
static const CLI_Command_Definition_t setBusVoltageCommandDefinition =
{
    "busVoltage",
    "busVoltage <voltage>:\r\n  Set bus voltage\r\n",
    setBusVoltage,
    1 /* Number of parameters */
};

BaseType_t mockCritical(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEvent(&mainFsmHandle, EV_HV_CriticalFailure, portMAX_DELAY);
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
    if (STR_EQ(onOffParam, "on", paramLen)) {
        onOff = true;
    } else if (STR_EQ(onOffParam, "off", paramLen)) {
        onOff = false;
    } else {
        COMMAND_OUTPUT("Unknown parameter\n");
        return pdFALSE;
    }

    const char * boardParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (STR_EQ(boardParam, "BMU", paramLen)) {
        COMMAND_OUTPUT("Turning BMU %s\n", onOff?"on":"off");
        if (onOff) {
            BMU_EN;
            StatusPowerBMU = StatusPowerBMU_CHANNEL_ON;
        } else {
            BMU_DISABLE;
            StatusPowerBMU = StatusPowerBMU_CHANNEL_OFF;
        }
    } else if (STR_EQ(boardParam, "VCU", paramLen)) {
        COMMAND_OUTPUT("Turning VCU %s\n", onOff?"on":"off");
        if (onOff) {
            VCU_EN;
            StatusPowerVCU = StatusPowerVCU_CHANNEL_ON;
        } else {
            VCU_DISABLE;
            StatusPowerVCU = StatusPowerVCU_CHANNEL_OFF;
        }
    } else if (STR_EQ(boardParam, "MOTEC", paramLen)) {
        COMMAND_OUTPUT("Turning MOTEC %s\n", onOff?"on":"off");
        if (onOff) {
            MOTEC_EN;
            StatusPowerMotec = StatusPowerMotec_CHANNEL_ON;
        } else {
            MOTEC_DISABLE;
            StatusPowerMotec = StatusPowerMotec_CHANNEL_OFF;
        }
    } else if (STR_EQ(boardParam, "ALL", paramLen)) {
        COMMAND_OUTPUT("Turning ALL %s\n", onOff?"on":"off");
        if (onOff) {
            turnBoardsOn();
        } else {
            turnBoardsOff();
        }
    } else {
        COMMAND_OUTPUT("Unknown parameter\n");
    }

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }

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
    if (paramLen == 2 && strncmp(onOffParam, "on", 2) == 0) {
        onOff = true;
    } else if (paramLen == 3 && strncmp(onOffParam, "off", 3) == 0) {
        onOff = false;
    } else {
        COMMAND_OUTPUT("Second parameter must be on or off\r\n");
        return pdFALSE;
    }

    const char *labelParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    int channel = channelFromLabel(labelParam, (size_t)paramLen);
    if (channel < 0) {
        COMMAND_OUTPUT("Unknown channel label. Run channelStates to list the labels\r\n");
        return pdFALSE;
    }

    // toggleChannel logs the load name and its new state
    toggleChannel((uint8_t)channel, onOff);

    return pdFALSE;
}

static const CLI_Command_Definition_t channelEnableCommandDefinition =
{
    "channel",
    "channel <label> <on|off>:\r\n  Switch a load on/off. Labels: run channelStates\r\n",
    channelEnableCommand,
    2 /* Number of parameters */
};

BaseType_t powerPathCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char *pathParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    bool isLipo = (paramLen == 4 && strncmp(pathParam, "lipo", 4) == 0);
    bool isDcdc = (paramLen == 4 && strncmp(pathParam, "dcdc", 4) == 0);
    if (!isLipo && !isDcdc)
    {
        COMMAND_OUTPUT("First parameter must be lipo or dcdc\r\n");
        return pdFALSE;
    }

    const char *onOffParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);
    bool connect = false;
    if (paramLen == 2 && strncmp(onOffParam, "on", 2) == 0)
    {
        connect = true;
    }
    else if (!(paramLen == 3 && strncmp(onOffParam, "off", 3) == 0))
    {
        COMMAND_OUTPUT("Second parameter must be on or off\r\n");
        return pdFALSE;
    }

    if (isLipo && connect)
    {
        LIPO_PATH_CONNECT;
    }
    else if (isLipo)
    {
        LIPO_PATH_DISCONNECT;
    }
    else if (connect)
    {
        DCDC_PATH_CONNECT;
    }
    else
    {
        DCDC_PATH_DISCONNECT;
    }

    COMMAND_OUTPUT("%s path %s\r\n", isLipo ? "lipo" : "dcdc", connect ? "connected" : "DISCONNECTED");
    return pdFALSE;
}

static const CLI_Command_Definition_t powerPathCommandDefinition =
{
    "path",
    "path <lipo|dcdc> <on|off>:\r\n  Connect/cut a power path (off from the battery cuts the board)\r\n",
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

    if (STR_EQ(param, "enable", paramLen)) {
        fsmSendEventISR(&mainFsmHandle, EV_EM_Enable);
    } else if (STR_EQ(param, "disable", paramLen)) {
        fsmSendEventISR(&mainFsmHandle, EV_EM_Disable);
    } else {
        COMMAND_OUTPUT("Unknown parameter\n");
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
    uint8_t main_index;
    main_index = fsmGetState(&mainFsmHandle);
    if (main_index >= 0 && main_index < STATE_ANY){
        COMMAND_OUTPUT("Main: %s\n", PDU_Main_States_String[main_index]);
    }else{
        COMMAND_OUTPUT("Error: main state index out of range. Main State Index: %u\n", main_index);
    }
    return pdFALSE;

}
static const CLI_Command_Definition_t printStateCommandDefinition =
{
    "state",
    "state:\r\n  Output current state of all state machines\r\n",
    printState,
    0 /* Number of parameters */
};
BaseType_t testOutput(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    RADIATOR_1_EN;
    HAL_Delay(3000);
    RADIATOR_1_DISABLE;
    ACC_FANS_1_EN;
    HAL_Delay(3000);
    ACC_FANS_1_DISABLE;
    PUMP_1_EN; 
    HAL_Delay(3000);
    PUMP_1_DISABLE; 
    PUMP_2_EN;
    HAL_Delay(3000); 
    PUMP_2_DISABLE;
    INVERTER_EN; 
    HAL_Delay(3000);
    INVERTER_DISABLE;
    HAL_Delay(3000);
    BRAKE_LIGHT_ENABLE;
    HAL_Delay(3000);
    BRAKE_LIGHT_DISABLE;
    TRANSPONDER_EN;
    HAL_Delay(3000);
    TRANSPONDER_DISABLE;
    RADIATOR_2_EN;
    HAL_Delay(3000);
    RADIATOR_2_DISABLE;
    ACC_FANS_3_EN;
    HAL_Delay(3000);
    ACC_FANS_3_DISABLE;
    LAP_BEACON_EN;
    HAL_Delay(3000);
    LAP_BEACON_DISABLE;

    return pdFALSE;
}
static const CLI_Command_Definition_t testOutputCommandDefinition =
{
    "testOutput",
    "testOutput:\r\n  Cycle through each of the outputs in 3s intervals.\r\n",
    testOutput,
    0 /* Number of parameters */
};

BaseType_t controlFans(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
	
    BaseType_t paramLen;
    unsigned int selection;

    const char *selectionParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(selectionParam, "%u", &selection);
    
    switch (selection)
    {
        case 0:
            DEBUG_PRINT("Turning all fans off!\r\n");
            ACC_FANS_1_DISABLE;
            ACC_FANS_2_DISABLE;
            ACC_FANS_3_DISABLE;
            RADIATOR_1_DISABLE;
            RADIATOR_2_DISABLE;
            acc_fan_command_override = 0;
            StatusPowerAccFan1 = StatusPowerAccFan1_CHANNEL_OFF;
            StatusPowerAccFan2 = StatusPowerAccFan2_CHANNEL_OFF;
            StatusPowerAccFan3 = StatusPowerAccFan3_CHANNEL_OFF;
            StatusPowerRadiator1 = StatusPowerRadiator1_CHANNEL_OFF;
            StatusPowerRadiator2 = StatusPowerRadiator2_CHANNEL_OFF;
            break;
        case 1:
            DEBUG_PRINT("Turning radiator fan on!\r\n");
            RADIATOR_1_EN;
            RADIATOR_2_EN;
            StatusPowerRadiator1 = StatusPowerRadiator1_CHANNEL_ON;
            StatusPowerRadiator2 = StatusPowerRadiator2_CHANNEL_ON;
            break;
        case 2:
            DEBUG_PRINT("Turning accumulator fans on!\r\n");
            acc_fan_command_override = 1;
            ACC_FANS_1_EN;
            ACC_FANS_2_EN;
            ACC_FANS_3_EN;
            StatusPowerAccFan1 = StatusPowerAccFan1_CHANNEL_ON;
            StatusPowerAccFan2 = StatusPowerAccFan2_CHANNEL_ON;
            StatusPowerAccFan3 = StatusPowerAccFan3_CHANNEL_ON;
            break;
        case 3:
            DEBUG_PRINT("Turning all fans on!\r\n");
            acc_fan_command_override = 1;
            ACC_FANS_1_EN;
            ACC_FANS_2_EN;
            ACC_FANS_3_EN;
            RADIATOR_1_EN;
            RADIATOR_2_EN;
            StatusPowerAccFan1 = StatusPowerAccFan1_CHANNEL_ON;
            StatusPowerAccFan2 = StatusPowerAccFan2_CHANNEL_ON;
            StatusPowerAccFan3 = StatusPowerAccFan3_CHANNEL_ON;
            StatusPowerRadiator1 = StatusPowerRadiator1_CHANNEL_ON;
            StatusPowerRadiator2 = StatusPowerRadiator2_CHANNEL_ON;
            break;
        default:
            DEBUG_PRINT("Error: reached default case in controlFans!\r\n");
            break;
    }

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t controlFansCommandDefinition =
{
    "controlFans",
    "controlFans <0|1|2|3>:\r\n  Controls the power to the fans\r\n 0: Both off, 1: Radiator Fan On, 2: Acc. Fans On, 3: Both on\r\n",
    controlFans,
    1 /* Number of parameters */
};

BaseType_t controlPumps(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
	
    BaseType_t paramLen;
    unsigned int selection;

    const char *selectionParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(selectionParam, "%u", &selection);
    if (selection & 0x1)
	{
		PUMP_1_EN;
        StatusPowerCoolingPump1 = StatusPowerCoolingPump1_CHANNEL_ON; 
        DEBUG_PRINT("Pump 1 on\n");
    }
	else
	{
		PUMP_1_DISABLE;
        StatusPowerCoolingPump1 = StatusPowerCoolingPump1_CHANNEL_OFF; 
        DEBUG_PRINT("Pump 1 off\n");
    }
	if (selection & 0x2)
	{
		PUMP_2_EN;
        StatusPowerCoolingPump2 = StatusPowerCoolingPump2_CHANNEL_ON; 
        DEBUG_PRINT("Pump 2 on\n");
    }
	else
	{
		PUMP_2_DISABLE;
        StatusPowerCoolingPump2 = StatusPowerCoolingPump2_CHANNEL_OFF; 
        DEBUG_PRINT("Pump 2 off\n");
    }
    

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t controlPumpsCommandDefinition =
{
    /* TODO: Verify location of pump 1 and pump 2*/
    "controlPumps",
    "controlPumps <0|1|2|3>:\r\n  Controls the power to the pumps \r\n 0: Both off, 1: Right On, 2: Left On, 3: Both on\r\n",
    controlPumps,
    1 /* Number of parameters */
};

BaseType_t invEnable(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    unsigned int selection;

    const char *selectionParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(selectionParam, "%u", &selection);
    if (selection == 1)
	{
		INVERTER_EN;
        StatusPowerInverter = StatusPowerInverter_CHANNEL_ON;
	}
	else if (selection == 0)
	{
		INVERTER_DISABLE;
        StatusPowerInverter = StatusPowerInverter_CHANNEL_OFF;
	}

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t invEnableCommandDefinition =
{
    "invEnable",
    "invEnable <0|1>:\r\n Turn off/on motor controller\r\n",
    invEnable,
    1 /* Number of parameters */
};

BaseType_t fakeBrake(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
	
    BaseType_t paramLen;
    unsigned int brakeValue;

    const char *selectionParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(selectionParam, "%u", &brakeValue);

    // Validate input
    if (brakeValue > 100 || brakeValue < 0){
        DEBUG_PRINT("Error: invalid brake percent. Acceptable range is 0-100!\r\n");
        return pdFALSE;
    }
    
    BrakePercent = brakeValue;

    return pdFALSE;
}

static const CLI_Command_Definition_t fakeBrakeCommandDefinition =
{
    "fakeBrake",
    "fakeBrake <brakeValue>:\r\n  Mock value for BrakePercent \r\n",
    fakeBrake,
    1 /* Number of parameters */
};

BaseType_t auxEnable(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    unsigned int channel, power;

    const char *channelParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    const char *stateParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);

    sscanf(channelParam, "%u", &channel);
    sscanf(stateParam, "%u", &power);

    // Validate channel input
    if (channel < 1 || channel > 4) {
        DEBUG_PRINT("Error: Invalid channel in auxEnable!\r\n");
        return pdFALSE;
    }

    switch (channel)
    {
        case 1:
            if (power) { 
                TRANSPONDER_EN;
                StatusPowerTransponder = StatusPowerTransponder_CHANNEL_ON;  
            } else { 
                TRANSPONDER_DISABLE;
                StatusPowerTransponder = StatusPowerTransponder_CHANNEL_OFF;  
            }
            break;
        case 2:
            if (power) {
                RADIATOR_2_EN; 
                StatusPowerRadiator2 = StatusPowerRadiator2_CHANNEL_ON;  
            } else {
                RADIATOR_2_DISABLE;
                StatusPowerRadiator2 = StatusPowerRadiator2_CHANNEL_OFF;  
            }
            break;
        case 3:
            if (power) {
                ACC_FANS_3_EN; 
                StatusPowerAccFan3 = StatusPowerAccFan3_CHANNEL_ON;  
            } else {
                ACC_FANS_3_DISABLE;
                StatusPowerAccFan3 = StatusPowerAccFan3_CHANNEL_OFF;  
            }
            break;
        case 4:
            if (power) {
                LAP_BEACON_EN; 
                StatusPowerLapBeacon = StatusPowerLapBeacon_CHANNEL_ON;  
            } else {
                LAP_BEACON_DISABLE;
                StatusPowerLapBeacon = StatusPowerLapBeacon_CHANNEL_OFF;  
            }
            break;
        default:
            DEBUG_PRINT("Error: reached default case in auxEnable!\r\n");
            break;
    }

    if (sendCAN_PDU_ChannelStatus() != HAL_OK) {
        ERROR_PRINT("Failed to send pdu channel status CAN message\n");
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t auxEnableCommandDefinition =
{
    "auxEnable",
    "auxEnable <channel> <0|1>:\r\n Turn auxiliary <channel> off/on\r\n",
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
    if (FreeRTOS_CLIRegisterCommand(&debugUartOverCanCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&criticalCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&emEnableDisableCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&printStateCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setBusVoltageCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setChannelCurrentCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&testOutputCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&boardEnableCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&channelEnableCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&powerPathCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&powerPathStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getChannelCurrentsCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getChannelsRawDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getChannelStatesDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&controlPumpsCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&controlFansCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&invEnableCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&fakeBrakeCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&auxEnableCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getBusRawDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getBusMeasurementCommandDefinition) != pdPASS){
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getPduTempCommandDefinition) != pdPASS){
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getTempsCommandDefinition) != pdPASS){
        return HAL_ERROR;
    }

    return HAL_OK;
}