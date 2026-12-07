/**
  *****************************************************************************
  * @file    controlStateMachine_mock.c
  * @author  Richard Matthews
  * @brief   Module containing CLI commands for the BMU
  * @details This file contains implementations of all the BMU specific CLI
  * commands availabe on the BMU command line interface (CLI).
  ******************************************************************************
  */

#include "controlStateMachine_mock.h"
#include "debug.h"
#include "string.h"
#include "math.h"
#include "state_machine.h"
#include "FreeRTOS_CLI.h"
#include "task.h"
#include "cmsis_os.h"
#include "prechargeDischarge.h"
#include "contactorControl.h"
#include "bmu_can.h"
#include "controlStateMachine.h"
#include "testData.h"
#include "filters.h"
#include "sense.h"
#include "chargerControl.h"
#include "userCan.h"
#include "canHeartbeat.h"
#include "batteries.h"
#include "faultMonitor.h"
#include "ltc_chip.h"
#include "ltc_common.h"
#include "ltc_chip_interface.h"
#include "imdDriver.h"
#include "bmu_dtc.h"
#include "canReceive.h"


extern bool HITL_Precharge_Mode;
extern float HITL_VPACK;
extern uint32_t brakeAndHallAdcVals[2];
extern float adjustedCellIR;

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

BaseType_t getBrakePressure(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    COMMAND_OUTPUT("Brake %f %%, (adcVal: %lu)\n",
                   ((float)brakeAndHallAdcVals[BRAKE_HALL_ADC_CHANNEL_BRAKE]) / BRAKE_ADC_DIVIDER,
                   brakeAndHallAdcVals[BRAKE_HALL_ADC_CHANNEL_BRAKE]);

    return pdFALSE;
}
static const CLI_Command_Definition_t getBrakePressureCommandDefinition =
{
    "getBrake",
    "getBrake:\r\n Get brake pressure\r\n",
    getBrakePressure,
    0 /* Number of parameters */
};

static void warnImdErrorThresholdBelowRulesMinimum(char *writeBuffer, size_t writeBufferLength,
                                                   uint32_t thresholdKohm)
{
    if (thresholdKohm < IMD_RULES_ERROR_THRESHOLD_MIN_KOHM) {
        COMMAND_OUTPUT("WARNING: Rules specify 500 ohms/V; at %uV the minimum is %u kOhm\n",
                       IMD_RULES_REFERENCE_PACK_VOLTAGE,
                       IMD_RULES_ERROR_THRESHOLD_MIN_KOHM);
    }
}

BaseType_t setImdErrorThreshold(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    uint32_t thresholdKohm;
    const char *param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (param == NULL || sscanf(param, "%lu", &thresholdKohm) != 1) {
        COMMAND_OUTPUT("Usage: setImdErrorThreshold <kOhm>\n");
        return pdFALSE;
    }

    if (thresholdKohm < IMD_ISOLATION_THRESHOLD_ERROR_MIN_KOHM ||
        thresholdKohm > IMD_ISOLATION_THRESHOLD_ERROR_MAX_KOHM) {
        COMMAND_OUTPUT("IMD error threshold must be %u-%u kOhm\n",
                       IMD_ISOLATION_THRESHOLD_ERROR_MIN_KOHM,
                       IMD_ISOLATION_THRESHOLD_ERROR_MAX_KOHM);
        return pdFALSE;
    }

    warnImdErrorThresholdBelowRulesMinimum(writeBuffer, writeBufferLength, thresholdKohm);

    if (imdSetIsolationThresholdError((uint16_t)thresholdKohm) != HAL_OK) {
        COMMAND_OUTPUT("Failed to send IMD error threshold request\n");
        return pdFALSE;
    }

    COMMAND_OUTPUT("Requested IMD error threshold set to %lu kOhm\n", thresholdKohm);
    return pdFALSE;
}
static const CLI_Command_Definition_t setImdErrorThresholdCommandDefinition =
{
    "setImdErrorThreshold",
    "setImdErrorThreshold <kOhm>:\r\n Set IMD isolation error threshold\r\n",
    setImdErrorThreshold,
    1 /* Number of parameters */
};

BaseType_t getImdErrorThreshold(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    uint16_t thresholdKohm = 0;

    if (imdRequestIsolationThresholdError() != HAL_OK) {
        COMMAND_OUTPUT("Failed to send IMD error threshold read request\n");
        return pdFALSE;
    }

    vTaskDelay(pdMS_TO_TICKS(IMD_CLI_RESPONSE_WAIT_MS));

    if (!imdGetIsolationThresholdError(&thresholdKohm)) {
        COMMAND_OUTPUT("No valid IMD error threshold response received: %d\n", thresholdKohm);
        return pdFALSE;
    }

    COMMAND_OUTPUT("IMD error threshold: %u kOhm\n", thresholdKohm);
    warnImdErrorThresholdBelowRulesMinimum(writeBuffer, writeBufferLength, thresholdKohm);
    return pdFALSE;
}
static const CLI_Command_Definition_t getImdErrorThresholdCommandDefinition =
{
    "getImdErrorThreshold",
    "getImdErrorThreshold:\r\n Read IMD isolation error threshold\r\n",
    getImdErrorThreshold,
    0 /* Number of parameters */
};

BaseType_t setBrakePressure(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    float brakePressure;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(param, "%f", &brakePressure);
    brakeAndHallAdcVals[BRAKE_HALL_ADC_CHANNEL_BRAKE] = brakePressure * BRAKE_ADC_DIVIDER;
    COMMAND_OUTPUT("Setting brake to %f %%, (adcVal: %lu)\n", brakePressure, brakeAndHallAdcVals[BRAKE_HALL_ADC_CHANNEL_BRAKE]);

    return pdFALSE;
}
static const CLI_Command_Definition_t brakePressureCommandDefinition =
{
    "brake",
    "brake <val>:\r\n Set brake pressure to val \r\n",
    setBrakePressure,
    1 /* Number of parameters */
};

float output[DATA_LENGTH];
BaseType_t testLowPassFilter(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    const int BLOCK_SIZE = 20;
    float *samplePointer = data;
    float *outputPointer = output;

    filtersInit();

    uint32_t startTime = getRunTimeCounterValue();
    for (int i=0; i<DATA_LENGTH / BLOCK_SIZE; i++) {
        samplePointer = &(data[i*BLOCK_SIZE]);
        outputPointer = &(output[i*BLOCK_SIZE]);
        lowPassFilter(samplePointer, BLOCK_SIZE, outputPointer);
    }
    uint32_t elapsedTime = getRunTimeCounterValue() - startTime;

    DEBUG_PRINT("Filtered data length %d in %lu us\n", DATA_LENGTH, elapsedTime*50);
    DEBUG_PRINT("outputData = [\n");
    vTaskDelay(10);
    for (int j=0; j<DATA_LENGTH; j++) {
        DEBUG_PRINT("%f,\n", output[j]);
        vTaskDelay(2);
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t testLowPassFilterCommandDefinition =
{
    "lowPass",
    "lowPass:\r\n Print output of low pass filter\r\n",
    testLowPassFilter,
    0 /* Number of parameters */
};

#define BATT_INFO_CELLS_PER_SEGMENT (CELLS_PER_BOARD * NUM_BOARDS_PER_SEGMENT)

BaseType_t printBattInfo(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{

    static int cellIdx = -6;
    static bool segmentHeaderPrinted = false;

    float IBus, VBus, VBatt, packVoltage;

    getIBus(&IBus);
    getVBus(&VBus);
    getVBatt(&VBatt);

    if (cellIdx == -6) {
        COMMAND_OUTPUT("IBUS\tVBUS\tVBATT\r\n");
        cellIdx = -5;
        return pdTRUE;
    } else if (cellIdx == -5) {
        COMMAND_OUTPUT("%f\t%f\t%f\r\n\n", IBus, VBus, VBatt);
        cellIdx = -4;
        return pdTRUE;
    } else if (cellIdx == -4) {
        COMMAND_OUTPUT("MinVoltage\tMaxVoltage\tMinTemp\tMaxTemp\tPackVoltage\r\n");
        cellIdx = -3;
        return pdTRUE;
    } else if (cellIdx == -3) {
		getPackVoltage(&packVoltage);
        COMMAND_OUTPUT("%f\t%f\t%f\t%f\t%f\r\n\n", VoltageCellMin, VoltageCellMax, TempCellMin, TempCellMax, packVoltage);
        cellIdx = -2;
        return pdTRUE;
    } else if (cellIdx == -2) {
    	COMMAND_OUTPUT("*Note Temp is not related to a specific cell number\r\n\n");
    	cellIdx = -1;
    	return pdTRUE;
	}
	else if (cellIdx == -1) {
        COMMAND_OUTPUT("Index\tCell Voltage(V)\tTemp Channel(degC)\r\n");
        cellIdx = 0;
        return pdTRUE;
    }
    else if (cellIdx % BATT_INFO_CELLS_PER_SEGMENT == 0 && !segmentHeaderPrinted) {
        // Separator at the start of each segment. Temp channels are split the same number per segment,
        // so both columns line up with it
        const int segment = cellIdx / BATT_INFO_CELLS_PER_SEGMENT;
        COMMAND_OUTPUT("-- Segment %d (board %d): #%d-%d --\r\n", segment + 1, segment * NUM_BOARDS_PER_SEGMENT,
                       cellIdx + 1, cellIdx + BATT_INFO_CELLS_PER_SEGMENT);
        segmentHeaderPrinted = true;
        return pdTRUE;
    }
    // Note that the temperature channels are not correlated with the voltage cell
	else if(cellIdx >= NUM_VOLTAGE_CELLS && cellIdx < NUM_TEMP_CELLS){
        COMMAND_OUTPUT("%d\t(N/A)\t%f\r\n", cellIdx+1, TempChannel[cellIdx]);
    } else if(cellIdx >= 0 && cellIdx < NUM_VOLTAGE_CELLS && cellIdx < NUM_TEMP_CELLS) {
        COMMAND_OUTPUT("%d\t%f\t%f\r\n", cellIdx+1, VoltageCell[cellIdx], TempChannel[cellIdx]);
    }
	else {
		// Do nothing
	}
	++cellIdx;
	segmentHeaderPrinted = false;
    if (cellIdx >= NUM_VOLTAGE_CELLS && cellIdx >= NUM_TEMP_CELLS) {
        cellIdx = -6;
        return pdFALSE;
    } else {
        vTaskDelay(1); // Hack to avoid overflowing our serial buffer
        return pdTRUE;
    }
}
static const CLI_Command_Definition_t printBattInfoCommandDefinition =
{
    "battInfo",
    "battInfo:\r\n Print info about battery pack\r\n",
    printBattInfo,
    0 /* Number of parameters */
};

BaseType_t setCellVoltage(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    int cellIdx;

    const char *idxParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    const char *voltageParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);

    sscanf(idxParam, "%u", &cellIdx);

    if (cellIdx < 0 || cellIdx >= NUM_VOLTAGE_CELLS) {
        COMMAND_OUTPUT("Cell Index must be between 0 and %d\n", NUM_VOLTAGE_CELLS);
        return pdFALSE;
    }

    sscanf(voltageParam, "%f", &VoltageCell[cellIdx]);
    COMMAND_OUTPUT("VoltageCell[%d] = %fV\n", cellIdx, VoltageCell[cellIdx]);
#if IS_BOARD_NUCLEO_F7 || !defined(ENABLE_AMS)
    if( VoltageCell[cellIdx] > DEFAULT_LIMIT_OVERVOLTAGE || VoltageCell[cellIdx] < DEFAULT_LIMIT_UNDERVOLTAGE )
    { 
        TSSI_GREEN_OFF;
        TSSI_RED_ON; 
        AMS_CONT_OPEN;
        sendDTC_FATAL_AMS_Failure();
        if (fsmSendEventUrgent(&fsmHandle, EV_HV_Fault, pdMS_TO_TICKS(500)) != HAL_OK) {
            ERROR_PRINT("Failed to send EV_HV_Fault\n");
        }
    }
#endif
    return pdFALSE;
}
static const CLI_Command_Definition_t setCellVoltageCommandDefinition =
{
    "voltageCell",
    "voltageCell <idx> <voltage>:\r\n Set a cells voltage\r\n",
    setCellVoltage,
    2 /* Number of parameters */
};

BaseType_t setChannelTemp(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    int cellIdx;

    const char *idxParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    const char *tempParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);

    sscanf(idxParam, "%u", &cellIdx);

    if (cellIdx < 0 || cellIdx >= NUM_TEMP_CELLS) {
        COMMAND_OUTPUT("Cell Index must be between 0 and %d\n", NUM_TEMP_CELLS);
        return pdFALSE;
    }

    sscanf(tempParam, "%f", &TempChannel[cellIdx]);
    COMMAND_OUTPUT("TempChannel[%d] = %fdegC\n", cellIdx, TempChannel[cellIdx]);
    return pdFALSE;
}
static const CLI_Command_Definition_t setChannelTempCommandDefinition =
{
    "tempChannel",
    "tempChannel <idx> <temp>:\r\n Set a channels temperature\r\n",
    setChannelTemp,
    2 /* Number of parameters */
};

BaseType_t mockThermistorRead(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    float temp;

    const char *p1 = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (p1 == NULL) {
        COMMAND_OUTPUT("Usage: mockThermistor <degC>\r\n       mockThermistor clear\r\n");
        return pdFALSE;
    }

    if (paramLen == 5 && strncmp(p1, "clear", 5) == 0) {
        batt_clear_mock_all_thermistors();
        COMMAND_OUTPUT("Cleared thermistor read mock (all channels use ADC conversion)\r\n");
        return pdFALSE;
    }

    sscanf(p1, "%f", &temp);
    batt_set_mock_all_thermistors(temp);
    COMMAND_OUTPUT("mockThermistor: all %u channels -> %f degC on next batt_read_thermistors\r\n",
                   (unsigned)NUM_TEMP_CELLS, temp);
    return pdFALSE;
}

static const CLI_Command_Definition_t mockThermistorReadCommandDefinition =
{
    "mockThermistor",
    "mockThermistor <degC>:\r\n All AMS thermistor reads use this temp\r\n mockThermistor clear:\r\n Use ADC conversion again\r\n",
    mockThermistorRead,
    1 /* Number of parameters */
};

BaseType_t printHVMeasurements(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    float IBus, VBus, VBatt;
    getIBus(&IBus);
    getVBus(&VBus);
    getVBatt(&VBatt);

    COMMAND_OUTPUT("IShunt: %f\nVBus: %f\nVBatt: %f\n", IBus, VBus, VBatt);
    return pdFALSE;
}
static const CLI_Command_Definition_t printHVMeasurementsCommandDefinition =
{
    "hvMeasure",
    "hvMeasure:\r\n  Output current hv measurements\r\n",
    printHVMeasurements,
    0 /* Number of parameters */
};

BaseType_t setVBatt(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    float VBatt;
    sscanf(param, "%f", &VBatt);
    COMMAND_OUTPUT("Setting VBatt %f\n", VBatt);

    cliSetVBatt(VBatt);

    return pdFALSE;
}
static const CLI_Command_Definition_t vBattCommandDefinition =
{
    "VBatt",
    "VBatt <val>:\r\n Set VBatt to val\r\n",
    setVBatt,
    1 /* Number of parameters */
};
BaseType_t setVBus(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    float VBus;
    sscanf(param, "%f", &VBus);
    COMMAND_OUTPUT("Setting VBus %f\n", VBus);

    cliSetVBus(VBus);
    return pdFALSE;
}
static const CLI_Command_Definition_t vBusCommandDefinition =
{
    "VBus",
    "VBus <val>:\r\n Set VBus to val\r\n",
    setVBus,
    1 /* Number of parameters */
};

BaseType_t setIBus(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    float current;
    sscanf(param, "%f", &current);

    COMMAND_OUTPUT("setting bus current %f\n", current);

    cliSetIBus(current);

    return pdFALSE;
}
static const CLI_Command_Definition_t currentCommandDefinition =
{
    "busCurrent",
    "busCurrent <val>:\r\n Set bus current to val\r\n",
    setIBus,
    1 /* Number of parameters */
};


BaseType_t sendHVFault(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEventISR(&fsmHandle, EV_HV_Fault);
    return pdFALSE;
}
static const CLI_Command_Definition_t hvFaultCommandDefinition =
{
    "hvFault",
    "hvFault:\r\n Send hv fault event\r\n",
    sendHVFault,
    0 /* Number of parameters */
};

BaseType_t fakeHV_Toggle(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEventISR(&fsmHandle, EV_HV_Toggle);
    return pdFALSE;
}
static const CLI_Command_Definition_t hvToggleCommandDefinition =
{
    "hvToggle",
    "hvToggle:\r\n Send hv toggle event\r\n",
    fakeHV_Toggle,
    0 /* Number of parameters */
};

/* Names must stay in sync with BMU_Events_t in bmu/Inc/controlStateMachine.h (BMU FSM, not PDU). */
static const char *const bmu_event_names[] = {
    "EV_Init",
    "EV_HV_Toggle",
    "EV_Precharge_Finished",
    "EV_Discharge_Finished",
    "EV_PrechargeDischarge_Fail",
    "EV_HV_Fault",
    "EV_IMD_Ready",
    "EV_FaultMonitorReady",
    "EV_Enter_Charge_Mode",
    "EV_Charge_Start",
    "EV_Notification_Done",
    "EV_Charge_Error",
    "EV_Notification_Stop",
    "EV_Cockpit_BRB_Pressed",
    "EV_Cockpit_BRB_Unpressed",
    "EV_Balance_Start",
    "EV_Balance_Stop",
    "EV_ANY",
};

BaseType_t mockFsmEvent(char *writeBuffer, size_t writeBufferLength,
                        const char *commandString)
{
    (void)writeBuffer;
    (void)writeBufferLength;

    BaseType_t paramLen;
    const char *param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    if (param == NULL) {
        COMMAND_OUTPUT("mockFsmEvent: need <id> or list (BMU fsmHandle; see BMU_Events_t)\r\n");
        return pdFALSE;
    }

    if (paramLen == 4 && strncmp(param, "list", 4) == 0) {
        COMMAND_OUTPUT("BMU_Events_t (bmu/Inc/controlStateMachine.h):\r\n");
        for (uint32_t i = 0; i <= (uint32_t)EV_ANY; i++) {
            COMMAND_OUTPUT("  %2u  %s\r\n", (unsigned)i, bmu_event_names[i]);
        }
        return pdFALSE;
    }

    unsigned long id_ul;
    if (sscanf(param, "%lu", &id_ul) != 1) {
        COMMAND_OUTPUT("mockFsmEvent: invalid id (use decimal or \"list\")\r\n");
        return pdFALSE;
    }

    if (id_ul > (unsigned long)EV_ANY) {
        COMMAND_OUTPUT("mockFsmEvent: id must be 0..%u\r\n", (unsigned)EV_ANY);
        return pdFALSE;
    }

    const uint32_t id = (uint32_t)id_ul;
    if (fsmSendEvent(&fsmHandle, id, portMAX_DELAY) != HAL_OK) {
        COMMAND_OUTPUT("mockFsmEvent: fsmSendEvent failed for %s (%lu)\r\n",
                     bmu_event_names[id], id_ul);
        return pdFALSE;
    }

    COMMAND_OUTPUT("mockFsmEvent: sent %s (%lu)\r\n", bmu_event_names[id], id_ul);
    return pdFALSE;
}

static const CLI_Command_Definition_t mockFsmEventCommandDefinition =
{
    "mockFsmEvent",
    "mockFsmEvent <id>|list:\r\n Post BMU FSM event by id (BMU_Events_t). Use \"list\" for ids.\r\n",
    mockFsmEvent,
    1 /* Number of parameters */
};

BaseType_t fakeEnter_Charge_Mode(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEventISR(&fsmHandle, EV_Enter_Charge_Mode);
    return pdFALSE;
}
static const CLI_Command_Definition_t fakeEnterChargeModeCommandDefinition =
{
    "enterChargeMode",
    "enterChargeMode:\r\n Send EV_Enter_Charge_Mode event\r\n",
    fakeEnter_Charge_Mode,
    0 /* Number of parameters */
};

BaseType_t printState(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    uint8_t index;
    index = fsmGetState(&fsmHandle);
    if ( index >= 0 && index < STATE_ANY ){
        COMMAND_OUTPUT("State: %s\n", BMU_states_string[index]);
    } else {
        COMMAND_OUTPUT("Error: state index out of range. Index: %u\n", index);
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t printStateCommandDefinition =
{
    "state",
    "state:\r\n  Output current state of state machine\r\n",
    printState,
    0 /* Number of parameters */
};

extern bool gChargeMode;

#define OK_DOWN(ok) ((ok) ? "ok" : "DOWN")
// For the car-only IL points, which aren't checked on the charge cart
#define CAR_IL_OK_DOWN(ok) (CHARGE_CART_MODE ? "skipped" : OK_DOWN(ok))
#define ON_OFF(on) ((on) ? "on" : "off")
#if IS_BOARD_F7
#define PIN_SET(port, pin) (HAL_GPIO_ReadPin((port), (pin)) == GPIO_PIN_SET)
#endif

// One line per call (the CLI output buffer only holds one line), so the output doesn't get dropped
BaseType_t printStatus(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static int line = 0;
    BaseType_t more = pdTRUE;

    switch (line) {
        case 0: {
            uint32_t state = fsmGetState(&fsmHandle);
            COMMAND_OUTPUT("State: %s | charge mode %s\r\n",
                           state < STATE_ANY ? BMU_states_string[state] : "unknown", ON_OFF(gChargeMode));
            break;
        }
        case 1:
            COMMAND_OUTPUT("IL: BOTS %s, EBOX %s, BSPD %s, HVD %s, AMS %s\r\n",
                           CAR_IL_OK_DOWN(getBOTS_Status()), OK_DOWN(getEbox_Il_Status()),
                           CAR_IL_OK_DOWN(getBSPD_Status()), OK_DOWN(getHVD_Status()), OK_DOWN(getAMS_Status()));
            break;
        case 2:
            COMMAND_OUTPUT("IL: IMD %s, CBRB %s, TSMS %s, HW check %s\r\n",
                           OK_DOWN(getIMD_Status()), OK_DOWN(getCBRB_Status()), OK_DOWN(getTSMS_Status()),
                           OK_DOWN(getHwCheck_Status()));
            break;
        case 3: {
            // The raw pins, which charge cart mode doesn't skip. 1 = loop powered at that point
            char pinsText[80];
            formatIlRawPins(getIlRawPins(), pinsText, sizeof(pinsText));
            COMMAND_OUTPUT("IL pins: %s\r\n", pinsText);
            break;
        }
        case 4:
#if IS_BOARD_F7
            COMMAND_OUTPUT("Commanded: POS %s, NEG %s, PRE %s, AMS relay %s, DCDC %s\r\n",
                           PIN_SET(CONT_POS_GPIO_Port, CONT_POS_Pin) ? "closed" : "open",
                           PIN_SET(CONT_NEG_GPIO_Port, CONT_NEG_Pin) ? "closed" : "open",
                           PIN_SET(CONT_PRE_GPIO_Port, CONT_PRE_Pin) ? "closed" : "open",
                           PIN_SET(AMS_CONT_GPIO_Port, AMS_CONT_Pin) ? "closed" : "open",
                           ON_OFF(PIN_SET(CONT_DC_DC_GPIO_Port, CONT_DC_DC_Pin)));
#else
            COMMAND_OUTPUT("Contactors: F7 only\r\n");
#endif
            break;
        case 5: {
            float IBus = 0, VBus = 0, VBatt = 0, packVoltage = 0;
            getIBus(&IBus);
            getVBus(&VBus);
            getVBatt(&VBatt);
            getPackVoltage(&packVoltage);
            COMMAND_OUTPUT("Pack %.1f V | VBATT %.1f V | VBUS %.1f V | IBUS %.3f A\r\n",
                           packVoltage, VBatt, VBus, IBus);
            break;
        }
        case 6:
            COMMAND_OUTPUT("Cells %.3f to %.3f V | Temps %.1f to %.1f C\r\n",
                           VoltageCellMin, VoltageCellMax, TempCellMin, TempCellMax);
            break;
        case 7: {
            uint32_t errors = 0, redErrors = 0;
            getBatteryErrorCounts(&errors, &redErrors);
            COMMAND_OUTPUT("Battery task: fail bits 0x%lX | errors %lu | red errors %lu\r\n",
                           (unsigned long)BatteryTaskFailure, (unsigned long)errors, (unsigned long)redErrors);
            break;
        }
        default:
            COMMAND_OUTPUT("Heartbeat checks %s | PDU %s, VCU %s, DCU %s\r\n",
                           ON_OFF(heartbeatEnabled), ON_OFF(PDU_heartbeatEnabled),
                           ON_OFF(VCU_F7_heartbeatEnabled), ON_OFF(DCU_heartbeatEnabled));
            more = pdFALSE;
            break;
    }

    line = more ? line + 1 : 0;
    return more;
}
static const CLI_Command_Definition_t printStatusCommandDefinition =
{
    "status",
    "status:\r\n  BMU state, shutdown loop, contactors, pack readings, error counters and heartbeat checks\r\n",
    printStatus,
    0 /* Number of parameters */
};

BaseType_t maxChargeCurrentCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    float current;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(param, "%f", &current);

    COMMAND_OUTPUT("setting max charge current %f\n", current);
    if (setMaxChargeCurrent(current) != HAL_OK) {
        ERROR_PRINT("Failed to set max charge current\n");
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t maxChargeCurrentCommandDefinition =
{
    "maxChargeCurrent",
    "maxChargeCurrent <current>:\r\n  set the max current the charger will output\r\n",
    maxChargeCurrentCommand,
    1 /* Number of parameters */
};

// The CAN error status register's last error code (LEC)
static const char *const CAN_LAST_ERROR_NAMES[] = {
    "none", "stuff", "form", "no ACK", "bit recessive", "bit dominant", "CRC", "none (set by software)"
};
#define CAN_LEC_NONE            0
#define CAN_LEC_NO_ACK          3
#define CAN_LEC_SET_BY_SOFTWARE 7

typedef struct {
    bool started;
    bool busOff;
    unsigned long rxErrors;
    uint32_t lastError; ///< CAN_LEC_* or another CAN_LAST_ERROR_NAMES index
} CanControllerState_t;

/*
 * Prints a CAN controller's state and error counters from its error status register. They tell "nothing on the bus"
 * (no frames, error counters at 0) apart from wiring, termination or bitrate problems (receive errors, stuff/form/CRC
 * errors) and nothing ACKing the BMU's frames
 */
static CanControllerState_t printCanControllerState(CAN_HandleTypeDef *hcan)
{
    const uint32_t esr = hcan->Instance->ESR;
    const unsigned long txErrors = (esr & CAN_ESR_TEC) >> CAN_ESR_TEC_Pos;
    const CanControllerState_t state = {
        .started = (HAL_CAN_GetState(hcan) == HAL_CAN_STATE_LISTENING),
        .busOff = (esr & CAN_ESR_BOFF) != 0,
        .rxErrors = (esr & CAN_ESR_REC) >> CAN_ESR_REC_Pos,
        .lastError = (esr & CAN_ESR_LEC) >> CAN_ESR_LEC_Pos,
    };
    const char *busState = state.busOff ? "BUS-OFF" : ((esr & CAN_ESR_EPVF) ? "error passive" : "ok");

    DEBUG_PRINT("  controller: %s, bus %s, TX errors %lu, RX errors %lu\n",
                state.started ? "started" : "NOT started", busState, txErrors, state.rxErrors);
    DEBUG_PRINT("  last bus error: %s\n", CAN_LAST_ERROR_NAMES[state.lastError]);
    return state;
}

// Receive errors, or a last error that's a real bus error rather than none, no ACK or set by software
static bool canHasBusErrors(const CanControllerState_t *state)
{
    return state->rxErrors > 0
           || (state->lastError != CAN_LEC_NONE && state->lastError != CAN_LEC_NO_ACK
               && state->lastError != CAN_LEC_SET_BY_SOFTWARE);
}

BaseType_t chargerStatusCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    // NOTE: COMMAND_OUTPUT can only be used once per command (it overwrites the
    // CLI write buffer), so all the multi-line output goes through DEBUG_PRINT,
    // matching getCellTemps and the other multi-line commands here.
    uint32_t rawCount = getChargerRawRxCount();

    DEBUG_PRINT("Charger CAN bus (hcan1):\n");
    DEBUG_PRINT("  raw frames received: %lu\n", (unsigned long)rawCount);
    if (rawCount > 0) {
        DEBUG_PRINT("  last raw ext ID:     0x%lX\n", (unsigned long)getChargerRawLastId());
    } else {
        DEBUG_PRINT("  last raw ext ID:     (none seen)\n");
    }

    const CanControllerState_t can = printCanControllerState(&CHARGER_CAN_HANDLE);
    if (!can.started) {
        DEBUG_PRINT("  -> charger CAN isn't started, run enterChargeMode\n");
    } else if (can.busOff) {
        DEBUG_PRINT("  -> bus-off lasts until reset: fix the wiring, then power cycle\n");
    } else if (canHasBusErrors(&can)) {
        DEBUG_PRINT("  -> bus errors: check CANH/CANL swap, termination (~60 ohm) and bitrate\n");
    } else if (can.lastError == CAN_LEC_NO_ACK) {
        DEBUG_PRINT("  -> nothing ACKs the BMU's frames: charger off or not on this bus\n");
    } else if (rawCount == 0) {
        DEBUG_PRINT("  -> no frames and no errors: charger not transmitting (power/enable) or not connected\n");
    }

    if (!chargerStatusEverReceived()) {
        DEBUG_PRINT("  ChargeStatus frames: NONE parsed - charger silent or wrong ID\n");
    } else {
        ChargerStatus status;
        checkChargerStatus(&status);
        DEBUG_PRINT("  last ChargeStatus:   %lu ms ago\n", (unsigned long)chargerStatusAgeMs());
        DEBUG_PRINT("  output: %f V, %f A\n", status.voltage, status.current);
        DEBUG_PRINT("  HWFail %u OverTemp %u InputV %u Starting %u Comms %u\n",
                       (uint16_t)status.HWFail, (uint16_t)status.OverTemp,
                       (uint16_t)status.InputVoltageStatus,
                       (uint16_t)status.StartingStatus,
                       (uint16_t)status.CommunicationState);
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t chargerStatusCommandDefinition =
{
    "chargerStatus",
    "chargerStatus:\r\n  print charger CAN diagnostics (raw frame count, last ID, controller errors, parsed status)\r\n",
    chargerStatusCommand,
    0 /* Number of parameters */
};

BaseType_t carCanStatusCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    // Multi-line output goes through DEBUG_PRINT, like chargerStatus
    DEBUG_PRINT("Car CAN bus (%s):\n", STRINGIZE(CAN_HANDLE));
    const CanControllerState_t can = printCanControllerState(&CAN_HANDLE);

    const uint32_t extCount = getCarRawExtRxCount();
    if (extCount > 0) {
        DEBUG_PRINT("  extended ID frames received: %lu (boards, IMD), last ID 0x%lX\n", (unsigned long)extCount,
                    (unsigned long)getCarRawExtLastId());
    } else {
        DEBUG_PRINT("  extended ID frames received: 0 (boards, IMD)\n");
    }
    DEBUG_PRINT("  standard ID frames received: %lu (IVT, inverter)\n", (unsigned long)getCarRawStdRxCount());

    uint32_t heartbeatAgeMs = 0;
    const bool heartbeatSeen = getChargeCartHeartbeatAgeMs(&heartbeatAgeMs);
    if (heartbeatSeen) {
        DEBUG_PRINT("  charge cart heartbeat: %lu ms ago\n", (unsigned long)heartbeatAgeMs);
    } else {
        DEBUG_PRINT("  charge cart heartbeat: never received\n");
    }

    // Queued only means it went into the BMU's CAN send queue, not that the charge cart got it
    bool chargeEnOn = false;
    bool chargeEnQueued = false;
    uint32_t chargeEnAgeMs = 0;
    if (getLastChargeEnSend(&chargeEnOn, &chargeEnQueued, &chargeEnAgeMs)) {
        DEBUG_PRINT("  ChargeEN last sent: %s, %lu ms ago, %s\n", chargeEnOn ? "On" : "Off",
                    (unsigned long)chargeEnAgeMs, chargeEnQueued ? "queued" : "FAILED to queue");
    } else {
        DEBUG_PRINT("  ChargeEN last sent: never since boot (startCharge sends it)\n");
    }

    if (!can.started) {
        DEBUG_PRINT("  -> car CAN isn't started (the control task starts it at boot)\n");
    } else if (can.busOff) {
        DEBUG_PRINT("  -> bus-off lasts until reset: fix the wiring, then power cycle\n");
    } else if (canHasBusErrors(&can)) {
        DEBUG_PRINT("  -> bus errors: check CANH/CANL swap, termination (~60 ohm) and bitrate\n");
    } else if (can.lastError == CAN_LEC_NO_ACK) {
        DEBUG_PRINT("  -> nothing ACKs the BMU's frames: nothing else on this bus is powered, or the BMU isn't on it\n");
    }
    if (!heartbeatSeen) {
        DEBUG_PRINT("  -> no charge cart heartbeat: its controller is off, not on this bus, or not sending one\n");
    } else if (heartbeatAgeMs >= HEARTBEAT_TIMEOUT_TICKS * portTICK_PERIOD_MS) {
        DEBUG_PRINT("  -> charge cart heartbeat has stopped\n");
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t carCanStatusCommandDefinition =
{
    "carCanStatus",
    "carCanStatus:\r\n  print car CAN diagnostics (controller errors, frames received, charge cart heartbeat, last "
    "ChargeEN sent)\r\n",
    carCanStatusCommand,
    0 /* Number of parameters */
};

BaseType_t startChargeCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEvent(&fsmHandle, EV_Charge_Start, portMAX_DELAY);
    return pdFALSE;
}
static const CLI_Command_Definition_t startChargeCommandDefinition =
{
    "startCharge",
    "startCharge:\r\n  start charging\r\n",
    startChargeCommand,
    0 /* Number of parameters */
};

BaseType_t stopChargeCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEvent(&fsmHandle, EV_Notification_Stop, portMAX_DELAY);
    return pdFALSE;
}
static const CLI_Command_Definition_t stopChargeCommandDefinition =
{
    "stopCharge",
    "stopCharge:\r\n  stop charging\r\n",
    stopChargeCommand,
    0 /* Number of parameters */
};

BaseType_t chargeCartHeartbeatMockCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    CAN_Msg_ChargeCart_Heartbeat_Callback();
    return pdFALSE;
}
static const CLI_Command_Definition_t chargeCartHeartbeatMockCommandDefinition =
{
    "ccHeartbeat",
    "ccHeartbeat:\r\n  mock charge cart heartbeat receive\r\n",
    chargeCartHeartbeatMockCommand,
    0 /* Number of parameters */
};

BaseType_t setPosCont(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    int contState;

    const char *idxParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(idxParam, "%u", &contState);
    switch (contState)
    {
        case 0:
            setPosContactor(CONTACTOR_OPEN);
        break;

        case 1:
            setPosContactor(CONTACTOR_CLOSED);
        break;

        default:
            COMMAND_OUTPUT("Cell Index must be between 0 and %d\n", NUM_VOLTAGE_CELLS);
            return pdFALSE;    
        break;
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t setPosContCommandDefinition =
{
    "setPosCont",
    "setPosCont <state>:\r\n sets the state of the positive contactor, 1-> closed , 0-> open\r\n",
    setPosCont,
    1 /* Number of parameters */
};

BaseType_t setNegCont(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    int contState;

    const char *idxParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(idxParam, "%u", &contState);
    switch (contState)
    {
        case 0:
            setNegContactor(CONTACTOR_OPEN);
        break;

        case 1:
            setNegContactor(CONTACTOR_CLOSED);
        break;

        default:
            COMMAND_OUTPUT("Cell Index must be between 0 and %d\n", NUM_VOLTAGE_CELLS);
            return pdFALSE;    
        break;
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t setNegContCommandDefinition =
{
    "setNegCont",
    "setNegCont <state>:\r\n sets the state of the negative contactor, 1-> closed , 0-> open\r\n",
    setNegCont,
    1 /* Number of parameters */
};

BaseType_t setPCDC(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    int contState;

    const char *idxParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    sscanf(idxParam, "%u", &contState);
    switch (contState)
    {
        case 0:
            setPrechargeContactor(CONTACTOR_OPEN);
        break;

        case 1:
            setPrechargeContactor(CONTACTOR_CLOSED);
        break;

        default:
            COMMAND_OUTPUT("Cell Index must be between 0 and %d\n", NUM_VOLTAGE_CELLS);
            return pdFALSE;    
        break;
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t setPCDCCommandDefinition =
{
    "setPCDC",
    "setPCDC <state>:\r\n sets the state of the precharge / Discharge relay, 1-> precharge , 0-> dishcage\r\n",
    setPCDC,
    1 /* Number of parameters */
};

BaseType_t getStateBusHVSendPeriod(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    uint32_t current_period = cliGetStateBusHVSendPeriod();
    COMMAND_OUTPUT("The current state bus HV CAN send period: %lu\r\n", current_period);

    return pdFALSE;
}
static const CLI_Command_Definition_t getStateBusHVSendPeriodCommandDefinition =
{
    "getStateBusHVSendPeriod",
    "getStateBusHVSendPeriod:\r\n Get the state bus HV CAN send period\r\n",
    getStateBusHVSendPeriod,
    0 /* Number of parameters */
};

BaseType_t setStateBusHVSendPeriod(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    uint32_t period_ms;

    const char *idxParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (idxParam[0] == '-') {
        COMMAND_OUTPUT("The publishing time (in ms) must be greater than 0");
    } else {
        sscanf(idxParam, "%lu", &period_ms);
        cliSetStateBusHVSendPeriod(period_ms);
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t setStateBusHVSendPeriodCommandDefinition =
{
    "setStateBusHVSendPeriod",
    "setStateBusHVSendPeriod <period>:\r\n  set the period/interval for sending state bus HV CAN messages\r\n",
    setStateBusHVSendPeriod,
    1 /* Number of parameters */
};

BaseType_t sendChargerCLICommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    DEBUG_PRINT("Sending charger command\n");
    if (sendChargerCommand(30,1,1) != HAL_OK) {
        DEBUG_PRINT("Failed to send charger command\n");
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t sendChargerCLICommandDefinition =
{
    "chargeCommand",
    "chargeCommand:\r\n  send charge command to charger\r\n",
    sendChargerCLICommand,
    0 /* Number of parameters */
};

BaseType_t chargerCanStartCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    DEBUG_PRINT("Starting charger CAN\n");

    if (canStart(&CHARGER_CAN_HANDLE) != HAL_OK) {
        ERROR_PRINT("Failed to start charger can\n");
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t chargerCanStartCommandDefinition =
{
    "canStartCharger",
    "canStartCharger:\r\n  Start charger can\r\n",
    chargerCanStartCommand,
    0 /* Number of parameters */
};


BaseType_t startCellBalancing(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEventISR(&fsmHandle, EV_Balance_Start);
    return pdFALSE;
}
static const CLI_Command_Definition_t startBalanceCommandDefinition =
{
    "startBalance",
    "startBalance:\r\n Start cell balancing\r\n",
    startCellBalancing,
    0 /* Number of parameters */
};


BaseType_t stopCellBalancing(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEventISR(&fsmHandle, EV_Balance_Stop);
    return pdFALSE;
}
static const CLI_Command_Definition_t stopBalanceCommandDefinition =
{
    "stopBalance",
    "stopBalance:\r\n Stop cell balancing command\r\n",
    stopCellBalancing,
    0 /* Number of parameters */
};

BaseType_t balanceNowCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char *onOffParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    uint32_t state = fsmGetState(&fsmHandle);

    if (STR_EQ(onOffParam, "on", paramLen)) {
        if (state == STATE_HV_Disable) {
            setBalanceNow(true);
            fsmSendEventISR(&fsmHandle, EV_Balance_Start);
        } else if (state == STATE_Balancing) {
            setBalanceNow(true);
        } else if (state == STATE_Charging) {
            // Cell voltages read under charge current aren't good enough to balance on
            COMMAND_OUTPUT("Can't balance now while charging, run stopCharge first\n");
            return pdFALSE;
        } else {
            COMMAND_OUTPUT("Can't balance now in state %s, BMU must be HV disabled or balancing\n",
                           state < STATE_ANY ? BMU_states_string[state] : "unknown");
            return pdFALSE;
        }
        COMMAND_OUTPUT("Balancing now, stops once cells are balanced\n");
    } else if (STR_EQ(onOffParam, "off", paramLen)) {
        setBalanceNow(false);
        if (state == STATE_Balancing) {
            fsmSendEventISR(&fsmHandle, EV_Balance_Stop);
        }
        COMMAND_OUTPUT("Stopped balanceNow\n");
    } else {
        COMMAND_OUTPUT("Unknown parameter, use on or off\n");
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t balanceNowCommandDefinition =
{
    "balanceNow",
    "balanceNow <on|off>:\r\n Balance right away without the charger, stops once cells are balanced. Not allowed while charging\r\n",
    balanceNowCommand,
    1 /* Number of parameters */
};

BaseType_t balanceCellCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    int cellIdx;

    const char *idxParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    sscanf(idxParam, "%u", &cellIdx);

    if (cellIdx < 0 || cellIdx >= NUM_VOLTAGE_CELLS) {
        COMMAND_OUTPUT("Cell Index must be between 0 and %d\n", NUM_VOLTAGE_CELLS-1);
        return pdFALSE;
    }

    const char * onOffParam = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);

    bool onOff = false;
    if (STR_EQ(onOffParam, "on", paramLen)) {
        onOff = true;
        COMMAND_OUTPUT("Setting cell: %d to balance\n",cellIdx);
    } else if (STR_EQ(onOffParam, "off", paramLen)) {
        onOff = false;
        COMMAND_OUTPUT("Setting cell: %d to not balance\n",cellIdx);
    } else {
        COMMAND_OUTPUT("Unkown parameter\n");
        return pdFALSE;
    }
    balance_cell(cellIdx, onOff);
    return pdFALSE;
}
static const CLI_Command_Definition_t balanceCellCommandDefinition =
{
    "balanceCell",
    "balanceCell <cell number> <on|off>:\r\n set the state of the balance ressistor for a specific cell\r\n",
    balanceCellCommand,
    2 /* Number of parameters */
};

BaseType_t hitlPrechargeModeCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;

    const char *packVoltageString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    uint32_t intVPack;
    sscanf(packVoltageString, "%lu", &intVPack);

    HITL_VPACK = intVPack;
    HITL_Precharge_Mode = true;

    COMMAND_OUTPUT("HITL PC Mode, VPACK = %f\n", HITL_VPACK);
    return pdFALSE;
}
static const CLI_Command_Definition_t hitlPrechargeModeCommandDefinition =
{
    "hitlPC",
    "hitlPC <VPACK>:\r\n enables hitl precharge mode, setting pack voltage\r\n",
    hitlPrechargeModeCommand,
    1 /* Number of parameters */
};

BaseType_t bspdStatusCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    COMMAND_OUTPUT("BSPD State %s\n", CHARGE_CART_MODE ? "skipped (CHARGE_CART_MODE)" : getBSPD_Status()?"OK":"Fault");
    return pdFALSE;
}
static const CLI_Command_Definition_t bspdStatusCommandDefinition =
{
    "bspdStatus",
    "bspdStatus:\r\n get bspd status\r\n",
    bspdStatusCommand,
    0 /* Number of parameters */
};

BaseType_t tsmsStatusCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    COMMAND_OUTPUT("tsms State %s\n", getTSMS_Status()?"OK":"Fault");
    return pdFALSE;
}
static const CLI_Command_Definition_t tsmsStatusCommandDefinition =
{
    "tsmsStatus",
    "tsmsStatus:\r\n get tsms status\r\n",
    tsmsStatusCommand,
    0 /* Number of parameters */
};

BaseType_t hvdStatusCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    COMMAND_OUTPUT("hvd State %s\n", getHVD_Status()?"OK":"Fault");
    return pdFALSE;
}
static const CLI_Command_Definition_t hvdStatusCommandDefinition =
{
    "hvdStatus",
    "hvdStatus:\r\n get hvd status\r\n",
    hvdStatusCommand,
    0 /* Number of parameters */
};

BaseType_t sendCellCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;

    const char *cellIdxString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    int cellIdx;
    sscanf(cellIdxString, "%d", &cellIdx);

    setSendOnlyOneCell(cellIdx);

    COMMAND_OUTPUT("Sending cell %d over CAN\n", cellIdx);
    return pdFALSE;
}
static const CLI_Command_Definition_t sendCellCommandDefinition =
{
    "sendCell",
    "sendCell <cellIdx>:\r\n Send over CAN one group of 3 cells (not all)\r\n",
    sendCellCommand,
    1 /* Number of parameters */
};

BaseType_t stopSendCellCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    clearSendOnlyOneCell();

    COMMAND_OUTPUT("Stopping sending only one cell group over CAN\n");
    return pdFALSE;
}
static const CLI_Command_Definition_t stopSendCellCommandDefinition =
{
    "stopSendCell",
    "stopSendCell <cellIdx>:\r\n Send over CAN all cells\r\n",
    stopSendCellCommand,
    0 /* Number of parameters */
};

extern bool skip_il;
BaseType_t forceChargeModeCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;

    const char *cellIdxString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    int mode;
    sscanf(cellIdxString, "%d", &mode);

	setChargeMode(mode);
	skip_il = mode;
    return pdFALSE;
}

static const CLI_Command_Definition_t forceChargeModeCommandDefinition =
{
    "forceChargeMode",
    "forceChargeMode:\r\n Set precharge mode to 0: PC_MotorController, 1: PC_Charger. Force this change\r\n Please only do this if you know what you're doing\r\n",
    forceChargeModeCommand,
    1 /* Number of parameters */
};

extern volatile float limit_overvoltage;
BaseType_t setOverVoltageLimitCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;

    const char *cellIdxString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    float limit;
    sscanf(cellIdxString, "%f", &limit);
	limit_overvoltage = limit;
    return pdFALSE;
}

static const CLI_Command_Definition_t setOverVoltageLimitCommandDefinition =
{
    "setOverVoltageLimit",
    "setOverVoltageLimit:\r\n Set the overvoltage limit for the battery (pass in a float) \r\n",
    setOverVoltageLimitCommand,
    1 /* Number of parameters */
};

extern volatile float limit_undervoltage;
BaseType_t setUnderVoltageLimitCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;

    const char *cellIdxString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    float limit;
    sscanf(cellIdxString, "%f", &limit);
	limit_undervoltage = limit;
    return pdFALSE;
}

static const CLI_Command_Definition_t setUnderVoltageLimitCommandDefinition =
{
    "setUnderVoltageLimit",
    "setUnderVoltageLimit:\r\n Set the undervoltage limit for the battery (pass in a float) \r\n",
    setUnderVoltageLimitCommand,
    1 /* Number of parameters */
};


BaseType_t cbrbStatusCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    COMMAND_OUTPUT("cbrb State %s\n", getCBRB_Status()?"OK":"Fault");
    return pdFALSE;
}

static const CLI_Command_Definition_t cbrbStatusCommandDefinition =
{
    "cbrbStatus",
    "cbrbStatus:\r\n \r\n",
    cbrbStatusCommand,
    0 /* Number of parameters */
};

BaseType_t balanceCellsCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;


    const char * onOffParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    bool onOff = false;
    if (STR_EQ(onOffParam, "on", paramLen)) {
        onOff = true;
        COMMAND_OUTPUT("Setting all cells to balance\n");
    } else if (STR_EQ(onOffParam, "off", paramLen)) {
        onOff = false;
        COMMAND_OUTPUT("Setting all cells to not balance\n");
    } else {
        COMMAND_OUTPUT("Unkown parameter\n");
        return pdFALSE;
    }
    for(int i = 0;i < NUM_VOLTAGE_CELLS;i++)
	{
		balance_cell(i, onOff);
	}
    return pdFALSE;
}

static const CLI_Command_Definition_t balanceCellsCommandDefinition =
{
    "balanceCells",
    "balanceCells:\r\n \r\n",
    balanceCellsCommand,
    1 /* Number of parameters */
};


BaseType_t socCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
	COMMAND_OUTPUT("State of Charge %f %% \n", StateBatteryChargeHV);
    return pdFALSE;
}

static const CLI_Command_Definition_t socCommandDefinition =
{
    "soc",
    "soc:\r\n Print system state of charge \n",
    socCommand,
    0 /* Number of parameters */
};

BaseType_t getCellIRCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
	COMMAND_OUTPUT("AdjustedCellIR: %f (default %f)\n", adjustedCellIR, ADJUSTED_CELL_IR_DEFAULT);
    return pdFALSE;
}

static const CLI_Command_Definition_t getCellIRCommandDefinition =
{
    "getCellIR",
    "getCellIR:\r\n \r\n",
    getCellIRCommand,
    0 /* Number of parameters */
};

BaseType_t setCellIRCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char *newCellIR = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    float cellIR;
    sscanf(newCellIR, "%f", &cellIR);

    if (cellIR < 0.0 || cellIR > 0.01){
        COMMAND_OUTPUT("invalid cell IR [0,0.01]\r\n");
    }else{
	    adjustedCellIR = cellIR;
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t setCellIRCommandDefinition =
{
    "setCellIR",
    "setCellIR: [0,0.01]\r\n \r\n",
    setCellIRCommand,
    1 /* Number of parameters */
};

BaseType_t getCellVoltages(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    // Make these static so their state persists across command calls
    static int cellIdx = -1;
    static float cell_voltages[NUM_VOLTAGE_CELLS];

    // First time the command is hit
    if (cellIdx == -1) {
        if (batt_spi_wakeup(true) != HAL_OK) {
            ERROR_PRINT("Failed to wake up boards\n");
            return pdFALSE;
        }

        // If the board was asleep, configuration is lost AND the reference is off.
        batt_write_config();

        // The first read broadcasts ADCV. Because the reference was off, the chip takes
        // t_REFUP (4.4ms) + t_CONV to finish, but batt_read_cell_voltages only waits
        // CELL_CONVERSION_DELAY_US. This dummy read will likely return 0x8000 for the
        // first registers, but importantly it forces the reference to power up.
        batt_read_cell_voltages(cell_voltages);
        
        // Wait an extra 5ms to ensure the delayed conversion from the first read 
        // finishes completely and doesn't interfere.
        vTaskDelay(pdMS_TO_TICKS(5));

        // Now the reference is fully powered up. This second read will complete within
        // the normal conversion time and return valid measurements.
        if (batt_read_cell_voltages(cell_voltages) != HAL_OK) {
            COMMAND_OUTPUT("Error reading cell voltages\n");
            return pdFALSE;
        }
        
        COMMAND_OUTPUT("Cell Voltages:\n");
        cellIdx = 0;
        return pdTRUE; // Tell FreeRTOS CLI to call this function again
    }

    // Subsequent calls: output one cell at a time
    int board = cellIdx / CELLS_PER_BOARD;
    int cell = cellIdx % CELLS_PER_BOARD;
    COMMAND_OUTPUT("Board %d, Cell %d: %f V\n", board, cell, cell_voltages[cellIdx]);
    
    cellIdx++;

    // If we have printed all cells, return pdFALSE to stop
    if (cellIdx >= NUM_VOLTAGE_CELLS) {
        cellIdx = -1; // Reset for the next time the user runs the command
        return pdFALSE;
    }

    return pdTRUE; // More cells to print, call this function again
}

static const CLI_Command_Definition_t getCellVoltagesCommandDefinition =
{
    "getCellVoltages",
    "getCellVoltages:\r\n \r\n",
    getCellVoltages,
    0 /* Number of parameters */
};

BaseType_t getCellTemps(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    // Make these static so their state persists across command calls
    static int tempIdx = -1;
    static float cell_temps[NUM_TEMP_CELLS];

    // First time the command is hit
    if (tempIdx == -1) {
        if (batt_spi_wakeup(true) != HAL_OK) {
            ERROR_PRINT("Failed to wake up boards\n");
            return pdFALSE;
        }

        if (batt_read_cell_temps(cell_temps) != HAL_OK) {
            COMMAND_OUTPUT("Error reading cell temperatures\n");
            return pdFALSE;
        }
        vTaskDelay(pdMS_TO_TICKS(50));

        // Second read after the first pass has settled the mux and ADC
        if (batt_read_cell_temps(cell_temps) != HAL_OK) {
            COMMAND_OUTPUT("Error reading cell temperatures\n");
            return pdFALSE;
        }

        COMMAND_OUTPUT("Cell Temperatures:\n");
        tempIdx = 0;
        return pdTRUE; // Tell FreeRTOS CLI to call this function again
    }

    // Subsequent calls: output one channel at a time
    // Same layout as batt_read_thermistors: [board][chip][channel]
    int board = tempIdx / (THERMISTORS_PER_SEGMENT * NUM_LTC_CHIPS_PER_BOARD);
    int chip = (tempIdx / THERMISTORS_PER_SEGMENT) % NUM_LTC_CHIPS_PER_BOARD;
    int channel = tempIdx % THERMISTORS_PER_SEGMENT;
    COMMAND_OUTPUT("Board %d, Chip %d, Channel %d: %f degC\n", board, chip, channel, cell_temps[tempIdx]);

    tempIdx++;

    if (tempIdx >= NUM_TEMP_CELLS) {
        tempIdx = -1; // Reset for the next time the user runs the command
        return pdFALSE;
    }

    return pdTRUE; // More channels to print, call this function again
}

static const CLI_Command_Definition_t getCellTempsCommandDefinition =
{
    "getCellTemps",
    "getCellTemps:\r\n Print all cell temperatures\r\n",
    getCellTemps,
    0 /* Number of parameters */
};

BaseType_t getCellVoltagesADSV(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    /* Same state machine as getCellVoltages: static 1D array, one line per CLI callback. */
    static int cellIdx = -1;
    static float cell_voltages[NUM_VOLTAGE_CELLS];

    if (cellIdx == -1) {
        if (batt_spi_wakeup(true) != HAL_OK) {
            ERROR_PRINT("Failed to wake up boards\n");
            return pdFALSE;
        }

        batt_write_config();

        /* Dummy ADSV capture (reference / pipeline warmup), same idea as dummy ADCV in getCellVoltages. */
        batt_read_cell_voltages_ADSV(cell_voltages);
        vTaskDelay(pdMS_TO_TICKS(5));

        if (batt_read_cell_voltages_ADSV(cell_voltages) != HAL_OK) {
            COMMAND_OUTPUT("Error reading cell voltages (ADSV)\n");
            return pdFALSE;
        }

        COMMAND_OUTPUT("Cell Voltages (ADSV):\n");
        cellIdx = 0;
        return pdTRUE;
    }

    int board = cellIdx / CELLS_PER_BOARD;
    int cell = cellIdx % CELLS_PER_BOARD;
    COMMAND_OUTPUT("Board %d, Cell %d: %f V\n", board, cell, cell_voltages[cellIdx]);

    cellIdx++;

    if (cellIdx >= NUM_VOLTAGE_CELLS) {
        cellIdx = -1;
        return pdFALSE;
    }

    return pdTRUE;
}
static const CLI_Command_Definition_t getCellVoltagesADSVCommandDefinition =
{
    "getCellVoltagesADSV",
    "getCellVoltagesADSV:\r\n Print all cell voltages\r\n",
    getCellVoltagesADSV,
    0 /* Number of parameters */
};

/*
 * Open wire check on every AMS chip that answers. Unlike the battery task's check it doesn't need every configured
 * board to answer, so it works with one segment on the bench while NUM_SEGMENTS is 5. Prints which chips answered,
 * then each open cell, then a summary
 */
BaseType_t getOpenCommand(char *writeBuffer, size_t writeBufferLength,
                          const char *commandString)
{
#if LTC_CHIP == ADBMS_CHIP_6830B
    static int line = -1;
    static bool deviceOk[NUM_DEVICES];
    static float c[NUM_VOLTAGE_CELLS];
    static float sEvenOn[NUM_VOLTAGE_CELLS];
    static float sOddOn[NUM_VOLTAGE_CELLS];
    static uint8_t openCells[NUM_VOLTAGE_CELLS];
    static int numOpen = 0;
    static int numSkipped = 0;
    static int numUnchecked = 0;

    if (line == -1) {
        if (batt_open_wire_scan(deviceOk, c, sEvenOn, sOddOn) != HAL_OK) {
            COMMAND_OUTPUT("getOpen: AMS read failed\r\n");
            return pdFALSE;
        }

        numOpen = 0;
        numSkipped = 0;
        numUnchecked = 0;
        for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++) {
            const int board = cell / CELLS_PER_BOARD;
            const int chip = (cell % CELLS_PER_BOARD) / CELLS_PER_CHIP;
            if (!deviceOk[board * NUM_LTC_CHIPS_PER_BOARD + chip]) {
                numUnchecked++;
            } else if (batt_open_wire_reason(cell, c[cell], sEvenOn[cell], sOddOn[cell]) != NULL) {
                openCells[numOpen++] = cell;
            } else if (!batt_cell_can_discharge(cell)) {
                // Only got the C-ADC check
                numSkipped++;
            }
        }
        line = 0;
    }

    // One line per call: each board, then each open cell, then the summary
    if (line < NUM_BOARDS) {
        const int board = line;
        COMMAND_OUTPUT("Board %d (segment %d): chip 0 %s, chip 1 %s\r\n", board, board / NUM_BOARDS_PER_SEGMENT + 1,
                       deviceOk[board * NUM_LTC_CHIPS_PER_BOARD] ? "ok" : "NO REPLY",
                       deviceOk[board * NUM_LTC_CHIPS_PER_BOARD + 1] ? "ok" : "NO REPLY");
    } else if (line < NUM_BOARDS + numOpen) {
        const int cell = openCells[line - NUM_BOARDS];
        COMMAND_OUTPUT("Cell %d (#%d) %s: C %.4f, S even %.4f, S odd %.4f V\r\n", cell, cell + 1,
                       batt_open_wire_reason(cell, c[cell], sEvenOn[cell], sOddOn[cell]),
                       c[cell], sEvenOn[cell], sOddOn[cell]);
    } else {
        COMMAND_OUTPUT("%d open, %d C-ADC check only (NO_DISCHARGE_CELLS), %d not checked (no reply)\r\n",
                       numOpen, numSkipped, numUnchecked);
        line = -1;
        return pdFALSE;
    }

    line++;
    return pdTRUE;
#else
    COMMAND_OUTPUT("getOpen only supports the ADBMS6830\r\n");
    return pdFALSE;
#endif
}

static const CLI_Command_Definition_t getOpenCommandDefinition =
{
    "getOpen",
    "getOpen:\r\n Open wire check on every AMS chip that answers, works with fewer segments connected than NUM_SEGMENTS\r\n",
    getOpenCommand,
    0 /* Number of parameters */
};

/*
 * Every cell's open wire ratios on one board, passing or not, to see each channel's margin against the
 * OPEN_WIRE_SWITCH_ON/OFF limits (ltc_chip.h). Per cell: its C-ADC voltage, its S-ADC reading over that with its own
 * open wire switch on ("on") and with only its neighbours' on ("off"), and why it fails if it does. Then each chip's
 * lowest, median and highest "on" ratio. Works with fewer segments connected than NUM_SEGMENTS, like getOpen
 */
BaseType_t getOpenBoardCommand(char *writeBuffer, size_t writeBufferLength,
                               const char *commandString)
{
#if LTC_CHIP == ADBMS_CHIP_6830B
    static int line = -1;
    static int board = 0;
    static bool deviceOk[NUM_DEVICES];
    static float c[NUM_VOLTAGE_CELLS];
    static float sEvenOn[NUM_VOLTAGE_CELLS];
    static float sOddOn[NUM_VOLTAGE_CELLS];

    if (line == -1) {
        BaseType_t paramLen;
        const char *boardParam = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
        if (boardParam == NULL || sscanf(boardParam, "%d", &board) != 1 || board < 0 || board >= NUM_BOARDS) {
            COMMAND_OUTPUT("Board must be 0 to %d\r\n", NUM_BOARDS - 1);
            return pdFALSE;
        }
        if (batt_open_wire_scan(deviceOk, c, sEvenOn, sOddOn) != HAL_OK) {
            COMMAND_OUTPUT("getOpenBoard: AMS read failed\r\n");
            return pdFALSE;
        }
        COMMAND_OUTPUT("Board %d (segment %d): on limits %.2f-%.2f, off limits %.2f-%.2f\r\n", board,
                       board / NUM_BOARDS_PER_SEGMENT + 1, OPEN_WIRE_SWITCH_ON_RATIO_MIN, OPEN_WIRE_SWITCH_ON_RATIO_MAX,
                       OPEN_WIRE_SWITCH_OFF_RATIO_MIN, OPEN_WIRE_SWITCH_OFF_RATIO_MAX);
        line = 0;
        return pdTRUE;
    }

    if (line < CELLS_PER_BOARD) {
        // One line per cell
        const int cell = board * CELLS_PER_BOARD + line;
        const int chip = line / CELLS_PER_CHIP;
        const int channel = line % CELLS_PER_CHIP + 1; // The datasheet's channel number
        float on, off;
        if (!deviceOk[board * NUM_LTC_CHIPS_PER_BOARD + chip]) {
            COMMAND_OUTPUT("Cell %d (#%d) chip %d ch %d: NO REPLY\r\n", cell, cell + 1, chip, channel);
        } else if (!batt_open_wire_ratios(cell, c[cell], sEvenOn[cell], sOddOn[cell], &on, &off)) {
            COMMAND_OUTPUT("Cell %d (#%d) chip %d ch %d: C %.4f, C at 0 V\r\n", cell, cell + 1, chip, channel, c[cell]);
        } else {
            const char *reason = batt_open_wire_reason(cell, c[cell], sEvenOn[cell], sOddOn[cell]);
            COMMAND_OUTPUT("Cell %d (#%d) chip %d ch %d: C %.4f on %.3f off %.3f%s%s\r\n", cell, cell + 1, chip,
                           channel, c[cell], on, off, reason != NULL ? " " : "",
                           reason != NULL ? reason : (batt_cell_can_discharge(cell) ? "" : " C check only"));
        }
    } else {
        // One summary line per chip, of the cells whose S-ADC readings count
        const int chip = line - CELLS_PER_BOARD;
        float ratios[CELLS_PER_CHIP];
        int lowestCell = -1;
        int highestCell = -1;
        int n = 0;
        for (int i = 0; i < CELLS_PER_CHIP; i++) {
            const int cell = board * CELLS_PER_BOARD + chip * CELLS_PER_CHIP + i;
            float on, off;
            if (!deviceOk[board * NUM_LTC_CHIPS_PER_BOARD + chip] || !batt_cell_can_discharge(cell)
                || !batt_open_wire_ratios(cell, c[cell], sEvenOn[cell], sOddOn[cell], &on, &off)) {
                continue;
            }
            // Insertion sort, for the median
            int j = n++;
            for (; j > 0 && ratios[j - 1] > on; j--) {
                ratios[j] = ratios[j - 1];
            }
            ratios[j] = on;
            if (j == 0) {
                lowestCell = cell;
            }
            if (j == n - 1) {
                highestCell = cell;
            }
        }

        if (n == 0) {
            COMMAND_OUTPUT("Chip %d on: no readings\r\n", chip);
        } else {
            const float median = (n % 2) ? ratios[n / 2] : (ratios[n / 2 - 1] + ratios[n / 2]) / 2.0f;
            COMMAND_OUTPUT("Chip %d on: lowest %.3f (cell %d), median %.3f, highest %.3f (cell %d)\r\n", chip,
                           ratios[0], lowestCell, median, ratios[n - 1], highestCell);
        }

        if (chip == NUM_LTC_CHIPS_PER_BOARD - 1) {
            line = -1;
            return pdFALSE;
        }
    }

    line++;
    return pdTRUE;
#else
    COMMAND_OUTPUT("getOpenBoard only supports the ADBMS6830\r\n");
    return pdFALSE;
#endif
}

static const CLI_Command_Definition_t getOpenBoardCommandDefinition =
{
    "getOpenBoard",
    "getOpenBoard <board>:\r\n Every cell's open wire ratios on one AMS board, passing or not, and each chip's spread\r\n",
    getOpenBoardCommand,
    1 /* Number of parameters */
};

/*
 * C-ADC minus S-ADC of every cell, from the redundant readings the battery task takes each pass, for picking CTH. The
 * worst cell first, then one line per cell. Information only
 */
BaseType_t csDiffCommand(char *writeBuffer, size_t writeBufferLength,
                         const char *commandString)
{
#if LTC_CHIP == ADBMS_CHIP_6830B && CS_DIFF_LOG_ENABLED
    static int line = -1;
    float latest, lowest, highest;

    if (line == -1) {
        int worstCell;
        const uint32_t samples = batt_get_cs_diff_samples(&worstCell);
        if (samples == 0 || !batt_get_cs_diff(worstCell, &latest, &lowest, &highest)) {
            COMMAND_OUTPUT("csDiff: nothing logged yet\r\n");
            return pdFALSE;
        }
        COMMAND_OUTPUT("C-S over %lu readings: worst cell %d (#%d), %+.2f to %+.2f mV\r\n", (unsigned long)samples,
                       worstCell, worstCell + 1, lowest * 1000.0f, highest * 1000.0f);
        line = 0;
        return pdTRUE;
    }

    if (batt_get_cs_diff(line, &latest, &lowest, &highest)) {
        COMMAND_OUTPUT("Cell %d (#%d): now %+.2f, min %+.2f, max %+.2f mV\r\n", line, line + 1,
                       latest * 1000.0f, lowest * 1000.0f, highest * 1000.0f);
    } else {
        COMMAND_OUTPUT("Cell %d (#%d): no reading\r\n", line, line + 1);
    }

    line++;
    if (line >= NUM_VOLTAGE_CELLS) {
        line = -1;
        return pdFALSE;
    }
    return pdTRUE;
#else
    COMMAND_OUTPUT("csDiff needs the ADBMS6830 and CS_DIFF_LOG_ENABLED\r\n");
    return pdFALSE;
#endif
}

static const CLI_Command_Definition_t csDiffCommandDefinition =
{
    "csDiff",
    "csDiff:\r\n Each cell's C-ADC minus S-ADC (now, min, max) since boot or csDiffReset, for picking CTH\r\n",
    csDiffCommand,
    0 /* Number of parameters */
};

BaseType_t csDiffResetCommand(char *writeBuffer, size_t writeBufferLength,
                              const char *commandString)
{
#if LTC_CHIP == ADBMS_CHIP_6830B && CS_DIFF_LOG_ENABLED
    batt_reset_cs_diff();
    COMMAND_OUTPUT("C-S log cleared\r\n");
#else
    COMMAND_OUTPUT("csDiffReset needs the ADBMS6830 and CS_DIFF_LOG_ENABLED\r\n");
#endif
    return pdFALSE;
}

static const CLI_Command_Definition_t csDiffResetCommandDefinition =
{
    "csDiffReset",
    "csDiffReset:\r\n Clear the csDiff log\r\n",
    csDiffResetCommand,
    0 /* Number of parameters */
};

/*
 * Each cell's open wire ratios over the battery task's open wire tests, to find a sense tap that only goes high
 * resistance now and then. One line per cell that strayed from a healthy channel's ratios, then the range of every
 * other cell, to check the healthy ratios fit this pack. Information only
 */
BaseType_t owLogCommand(char *writeBuffer, size_t writeBufferLength,
                        const char *commandString)
{
#if LTC_CHIP == ADBMS_CHIP_6830B && OPEN_WIRE_LOG_ENABLED
    static int cell = -1;
    static int numStrayed = 0;
    float onLowest, onHighest, offLowest, offHighest;
    uint32_t strays;

    if (cell == -1) {
        const uint32_t tests = batt_get_open_wire_log_tests();
        if (tests == 0) {
            COMMAND_OUTPUT("owLog: no open wire test logged yet\r\n");
            return pdFALSE;
        }
        COMMAND_OUTPUT("Open wire ratios over %lu tests. A stray is on outside %.3f-%.3f or off outside %.3f-%.3f\r\n",
                       (unsigned long)tests, OPEN_WIRE_HEALTHY_ON_RATIO - OPEN_WIRE_STRAY_RATIO,
                       OPEN_WIRE_HEALTHY_ON_RATIO + OPEN_WIRE_STRAY_RATIO,
                       OPEN_WIRE_HEALTHY_OFF_RATIO - OPEN_WIRE_STRAY_RATIO,
                       OPEN_WIRE_HEALTHY_OFF_RATIO + OPEN_WIRE_STRAY_RATIO);
        cell = 0;
        numStrayed = 0;
        return pdTRUE;
    }

    // The next cell that strayed, one per call
    for (; cell < NUM_VOLTAGE_CELLS; cell++) {
        if (batt_get_open_wire_log(cell, &onLowest, &onHighest, &offLowest, &offHighest, &strays) && strays > 0) {
            break;
        }
    }
    if (cell < NUM_VOLTAGE_CELLS) {
        const int board = cell / CELLS_PER_BOARD;
        COMMAND_OUTPUT("Cell %d (#%d) board %d chip %d ch %d: on %.3f to %.3f, off %.3f to %.3f, strayed in %lu\r\n",
                       cell, cell + 1, board, (cell % CELLS_PER_BOARD) / CELLS_PER_CHIP, cell % CELLS_PER_CHIP + 1,
                       onLowest, onHighest, offLowest, offHighest, (unsigned long)strays);
        numStrayed++;
        cell++;
        return pdTRUE;
    }

    // Every cell that never strayed together
    float allOnLowest = INFINITY, allOnHighest = -INFINITY, allOffLowest = INFINITY, allOffHighest = -INFINITY;
    for (int i = 0; i < NUM_VOLTAGE_CELLS; i++) {
        if (batt_get_open_wire_log(i, &onLowest, &onHighest, &offLowest, &offHighest, &strays) && strays == 0) {
            allOnLowest = fminf(allOnLowest, onLowest);
            allOnHighest = fmaxf(allOnHighest, onHighest);
            allOffLowest = fminf(allOffLowest, offLowest);
            allOffHighest = fmaxf(allOffHighest, offHighest);
        }
    }
    if (allOnLowest > allOnHighest) {
        COMMAND_OUTPUT("%d of %d cells strayed\r\n", numStrayed, NUM_VOLTAGE_CELLS);
    } else {
        COMMAND_OUTPUT("%d of %d cells strayed. The rest: on %.3f to %.3f, off %.3f to %.3f\r\n", numStrayed,
                       NUM_VOLTAGE_CELLS, allOnLowest, allOnHighest, allOffLowest, allOffHighest);
    }
    cell = -1;
    return pdFALSE;
#else
    COMMAND_OUTPUT("owLog needs the ADBMS6830 and OPEN_WIRE_LOG_ENABLED\r\n");
    return pdFALSE;
#endif
}

static const CLI_Command_Definition_t owLogCommandDefinition =
{
    "owLog",
    "owLog:\r\n Cells whose open wire ratios strayed from a healthy channel's in the battery task's tests, since boot or owLogReset\r\n",
    owLogCommand,
    0 /* Number of parameters */
};

BaseType_t owLogResetCommand(char *writeBuffer, size_t writeBufferLength,
                             const char *commandString)
{
#if LTC_CHIP == ADBMS_CHIP_6830B && OPEN_WIRE_LOG_ENABLED
    batt_reset_open_wire_log();
    COMMAND_OUTPUT("Open wire log cleared\r\n");
#else
    COMMAND_OUTPUT("owLogReset needs the ADBMS6830 and OPEN_WIRE_LOG_ENABLED\r\n");
#endif
    return pdFALSE;
}

static const CLI_Command_Definition_t owLogResetCommandDefinition =
{
    "owLogReset",
    "owLogReset:\r\n Clear the owLog log\r\n",
    owLogResetCommand,
    0 /* Number of parameters */
};

// Each AMS chip's die temperature, as the battery task last read it. One line per chip
BaseType_t chipTempsCommand(char *writeBuffer, size_t writeBufferLength,
                            const char *commandString)
{
#if LTC_CHIP == ADBMS_CHIP_6830B
    static int dev = 0;
    float latest, highest;

    if (batt_get_die_temp(dev, &latest, &highest)) {
        COMMAND_OUTPUT("Board %d chip %d: die %.1f C now, %.1f C max since boot\r\n",
                       dev / NUM_LTC_CHIPS_PER_BOARD, dev % NUM_LTC_CHIPS_PER_BOARD, latest, highest);
    } else {
        COMMAND_OUTPUT("Board %d chip %d: not read yet\r\n", dev / NUM_LTC_CHIPS_PER_BOARD, dev % NUM_LTC_CHIPS_PER_BOARD);
    }

    dev++;
    if (dev >= NUM_DEVICES) {
        dev = 0;
        return pdFALSE;
    }
    return pdTRUE;
#else
    COMMAND_OUTPUT("chipTemps only supports the ADBMS6830\r\n");
    return pdFALSE;
#endif
}

static const CLI_Command_Definition_t chipTempsCommandDefinition =
{
    "chipTemps",
    "chipTemps:\r\n Each AMS chip's die temperature, now and highest since boot\r\n",
    chipTempsCommand,
    0 /* Number of parameters */
};

// The IVT current sensor's last frame of each result: value, result state, message counter, frame count and age.
// One line per result. A result that never arrived, or stopped updating, shows the IVT or the CAN filter isn't
// sending it; a non-zero state is the IVT itself flagging that result. State bits are from the IVT-S datasheet
// (v1.03, section 8.2). Bits 2 and 3 are only reported if the IVT is configured to (Config Result flag bit 5),
// except after CRC (and, for bit 2, Vref) errors
BaseType_t ivtStatusCommand(char *writeBuffer, size_t writeBufferLength,
                            const char *commandString)
{
    static const char *const NAMES[IVT_RESULT_COUNT] = { "I (IBus before flip)", "U1 (VBus)", "U2 (VBatt)", "U3", "T" };
    static const char *const UNITS[IVT_RESULT_COUNT] = { "A", "V", "V", "V", "" };
    static int line = 0;

    if (line == IVT_RESULT_COUNT) {
        COMMAND_OUTPUT("state bits: 1 overcurrent, 2 this result out of range/error, 4 any meas error, 8 system error\r\n");
        line = 0;
        return pdFALSE;
    }

    IvtResultRecord_t record;
    ivtGetResult((IvtResult_t)line, &record);
    if (record.frames == 0) {
        COMMAND_OUTPUT("%s: never received\r\n", NAMES[line]);
    } else {
        COMMAND_OUTPUT("%s: %.3f %s, state 0x%X, count %u, %lu frames, %lu ms ago\r\n", NAMES[line], record.value,
                       UNITS[line], record.state, record.msgCount, record.frames,
                       (uint32_t)((xTaskGetTickCount() - record.lastTick) * portTICK_PERIOD_MS));
    }

    // The legend line after the last result
    line++;
    return pdTRUE;
}

static const CLI_Command_Definition_t ivtStatusCommandDefinition =
{
    "ivtStatus",
    "ivtStatus:\r\n IVT current sensor: each result's last value, state bits, counter and age\r\n",
    ivtStatusCommand,
    0 /* Number of parameters */
};

/**
 * @brief Manual PWM discharge for one global cell, same sequence as @ref handleCharge
 *        balance path (batteries.c): per-cell state, WRPWM, then discharge timer + WRCFGA/B.
 *        No RTOS delay/watchdog. Discharge timer set to @ref DT_30_SEC so the chip stops on its own
 *        if @ref stopDischargeCells is never sent.
 */
BaseType_t dischargeCellsCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    (void)writeBuffer;
    (void)writeBufferLength;

    BaseType_t paramLen;
    const char *cellIdxString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    int req_cell;
    if (cellIdxString == NULL || sscanf(cellIdxString, "%d", &req_cell) != 1) {
        COMMAND_OUTPUT("dischargeCells <globalCell 0..%d>: manual PWM on one cell; stop with stopDischargeCells\r\n",
            NUM_VOLTAGE_CELLS - 1);
        return pdFALSE;
    }

    if (req_cell < 0 || req_cell >= NUM_VOLTAGE_CELLS) {
        COMMAND_OUTPUT("global cell must be 0..%d\r\n", NUM_VOLTAGE_CELLS - 1);
        return pdFALSE;
    }

#if IS_BOARD_F7
    /* Like the battery task balance loop: one cell on, every other cell off. Clear the whole
     * pack first, otherwise cells enabled by earlier invocations keep discharging. */
    if (batt_unset_balancing_all_cells() != HAL_OK) {
        ERROR_PRINT("batt_unset_balancing_all_cells failed\n");
        return pdFALSE;
    }

    if (batt_balance_cell(req_cell) != HAL_OK) {
        ERROR_PRINT("batt_balance_cell %d failed\r\n", req_cell);
        return pdFALSE;
    }

    if (batt_set_disharge_timer(DT_30_SEC) != HAL_OK) {
        ERROR_PRINT("batt_set_disharge_timer failed\n");
        return pdFALSE;
    }
    if (batt_spi_wakeup(true) != HAL_OK) {
        ERROR_PRINT("Failed to wake up boards\n");
        return pdFALSE;
    }
    if (batt_write_balancing_config() != HAL_OK) {
        return pdFALSE;
    }
    DEBUG_PRINT("PWM discharge on global cell %d (DT_30_SEC, use getDischargeDcc / stopDischargeCells)\r\n", req_cell);
#else
    DEBUG_PRINT("dischargeCells: IS_BOARD_F7 only\r\n");
#endif
    return pdFALSE;
}

static const CLI_Command_Definition_t dischargeCellsCommandDefinition =
{
    "dischargeCells",
    "dischargeCells <globalCell>:\r\n One cell PWM discharge (WRPWM + WRCFG, DT_30_SEC); use stopDischargeCells to end\r\n",
    dischargeCellsCommand,
    1 /* Number of parameters */
};

BaseType_t stopDischargeCellsCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    (void)commandString;
    (void)writeBuffer;
    (void)writeBufferLength;

#if IS_BOARD_F7
    if (batt_unset_balancing_all_cells() != HAL_OK) {
        ERROR_PRINT("batt_unset_balancing_all_cells failed\n");
        return pdFALSE;
    }
    if (batt_set_disharge_timer(DT_OFF) != HAL_OK) {
        ERROR_PRINT("batt_set_disharge_timer failed\n");
        return pdFALSE;
    }
    if (batt_spi_wakeup(true) != HAL_OK) {
        ERROR_PRINT("Failed to wake up boards\n");
        return pdFALSE;
    }
    if (batt_write_balancing_config() != HAL_OK) {
        return pdFALSE;
    }
    COMMAND_OUTPUT("Stopped PWM discharge on all cells; WRCFG sent\r\n");
#else
    COMMAND_OUTPUT("stopDischargeCells: IS_BOARD_F7 only\r\n");
#endif
    return pdFALSE;
}

static const CLI_Command_Definition_t stopDischargeCellsCommandDefinition =
{
    "stopDischargeCells",
    "stopDischargeCells:\r\n Clear all PWM discharge bits (WRPWM + WRCFG, DT_OFF)\r\n",
    stopDischargeCellsCommand,
    0 /* Number of parameters */
};

BaseType_t getDischargeDccCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static int get_dcc_cli_idx = -1;
    static uint8_t get_pwm_duty[NUM_VOLTAGE_CELLS];

    (void)commandString;
    (void)writeBufferLength;

    if (get_dcc_cli_idx == -1) {
#if LTC_CHIP == ADBMS_CHIP_6830B
        uint8_t all_pwma[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
        uint8_t all_pwmb[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];

        if (batt_spi_wakeup(true) != HAL_OK) {
            ERROR_PRINT("Failed to wake up boards\n");
            return pdFALSE;
        }
        if (batt_read_pwm(all_pwma, all_pwmb) != HAL_OK) {
            COMMAND_OUTPUT("Error reading AMS RDPWM\r\n");
            return pdFALSE;
        }
        for (int g = 0; g < NUM_VOLTAGE_CELLS; g++) {
            get_pwm_duty[g] = (uint8_t)batt_pwm_duty_from_pwm_readback(g, all_pwma, all_pwmb);
        }
        COMMAND_OUTPUT("PWM duty 0..15 per cell (RDPWMA/RDPWMB readback):\r\n");
#else
        COMMAND_OUTPUT("getDischargeDcc uses RDPWM readback (ADBMS6830 only)\r\n");
        return pdFALSE;
#endif
        get_dcc_cli_idx = 0;
        return pdTRUE;
    }

    int board = get_dcc_cli_idx / CELLS_PER_BOARD;
    int cell = get_dcc_cli_idx % CELLS_PER_BOARD;
    COMMAND_OUTPUT("Board %d, Cell %d: PWM %u\r\n", board, cell, (unsigned)get_pwm_duty[get_dcc_cli_idx]);
    get_dcc_cli_idx++;
    if (get_dcc_cli_idx >= NUM_VOLTAGE_CELLS) {
        get_dcc_cli_idx = -1;
        return pdFALSE;
    }
    return pdTRUE;
}

static const CLI_Command_Definition_t getDischargeDccCommandDefinition =
{
    "getDischargeDcc",
    "getDischargeDcc:\r\n Per-cell PWM duty (0-15) from RDPWMA/B (6830); paged output\r\n",
    getDischargeDccCommand,
    0 /* Number of parameters */
};

BaseType_t getThermalShutdownCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static int thermal_cli_idx = -1;
    static uint8_t thermal_sd[NUM_DEVICES];

    (void)commandString;
    (void)writeBufferLength;

    if (thermal_cli_idx == -1) {
        uint8_t statc[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE];

        if (batt_spi_wakeup(true) != HAL_OK) {
            ERROR_PRINT("Failed to wake up boards\n");
            return pdFALSE;
        }
        if (batt_read_rdstatc(statc) != HAL_OK) {
            COMMAND_OUTPUT("Error reading RDSTATC\r\n");
            return pdFALSE;
        }
        for (int b = 0; b < NUM_BOARDS; b++) {
            for (int c = 0; c < NUM_LTC_CHIPS_PER_BOARD; c++) {
                int i = b * NUM_LTC_CHIPS_PER_BOARD + c;
                thermal_sd[i] = (uint8_t)rdstatc_thermal_shutdown(statc[b][c]);
            }
        }
        COMMAND_OUTPUT("RDSTATC thermal SD (byte5 bit2, 1=active):\n");
        thermal_cli_idx = 0;
        return pdTRUE;
    }

    int board = thermal_cli_idx / NUM_LTC_CHIPS_PER_BOARD;
    int chip = thermal_cli_idx % NUM_LTC_CHIPS_PER_BOARD;
    COMMAND_OUTPUT("Board %d Chip %d: %u\n", board, chip, (unsigned)thermal_sd[thermal_cli_idx]);
    thermal_cli_idx++;
    if (thermal_cli_idx >= NUM_DEVICES) {
        thermal_cli_idx = -1;
        return pdFALSE;
    }
    return pdTRUE;
}

static const CLI_Command_Definition_t getThermalShutdownCommandDefinition =
{
    "getThermalShutdown",
    "getThermalShutdown:\r\n RDSTATC thermal shutdown per device (paged)\r\n",
    getThermalShutdownCommand,
    0 /* Number of parameters */
};

BaseType_t readAmsConfigCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static uint8_t configA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};
    static uint8_t configB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};

    if (batt_spi_wakeup(true) != HAL_OK) {
        ERROR_PRINT("Failed to wake up boards\n");
        return pdFALSE;
    }
    
    // Read config from AMS boards
    HAL_StatusTypeDef status = batt_read_config(configA, configB);
    
    if (status != HAL_OK) {
        ERROR_PRINT("Warning: Error reading AMS config tables. Printing whatever data was retrieved.\n");
    }

    DEBUG_PRINT("AMS Configuration Tables:\n");
    DEBUG_PRINT("========================\n\n");

    for (int board = 0; board < NUM_BOARDS; board++) {
        for(int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
            DEBUG_PRINT("Board %d:\n", board);
            DEBUG_PRINT("Chip %d:\n", chip);
            DEBUG_PRINT("  Config A: ");
            for (int i = 0; i < BATT_CONFIG_SIZE; i++) {
                DEBUG_PRINT("%02X ", configA[board][chip][i]);
            }
            DEBUG_PRINT("\n");
            DEBUG_PRINT("  Config B: ");
            for (int i = 0; i < BATT_CONFIG_SIZE; i++) {
                DEBUG_PRINT("%02X ", configB[board][chip][i]);
            }
            DEBUG_PRINT("\n\n");
        }
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t readAmsConfigCommandDefinition =
{
    "readAmsConfig",
    "readAmsConfig:\r\n Read and display AMS config tables A and B\r\n",
    readAmsConfigCommand,
    0 /* Number of parameters */
};

BaseType_t verifyAmsConfigCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static uint8_t configA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};
    static uint8_t configB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};

    if (batt_spi_wakeup(true) != HAL_OK) {
        ERROR_PRINT("Failed to wake up boards\n");
        return pdFALSE;
    }
    batt_init_chip_configs();
    batt_init_chip_configs_pwm();
    
    if (batt_write_config() != HAL_OK) {
        ERROR_PRINT("Warning: Error writing AMS config tables.\n");
    }

    long_delay_us(2480);

    if (batt_spi_wakeup(true) != HAL_OK) {
        ERROR_PRINT("Failed to wake up boards\n");
        return pdFALSE;
    }
    
    // Read config from AMS boards
    HAL_StatusTypeDef status = batt_read_config(configA, configB);
    
    if (status != HAL_OK) {
        DEBUG_PRINT("Warning: Error reading AMS config tables. Printing whatever data was retrieved.\n");
    }

    DEBUG_PRINT("AMS (verify) Configuration Tables:\n");
    DEBUG_PRINT("========================\n\n");

    for (int board = 0; board < NUM_BOARDS; board++) {
        for(int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {

            DEBUG_PRINT("Board %d:\n", board);
            DEBUG_PRINT("Chip %d:\n", chip);
            DEBUG_PRINT("  Config A: ");
            for (int i = 0; i < BATT_CONFIG_SIZE; i++) {
                DEBUG_PRINT("%02X ", configA[board][chip][i]);
            }
            DEBUG_PRINT("\n");
            DEBUG_PRINT("  Config B: ");
            for (int i = 0; i < BATT_CONFIG_SIZE; i++) {
                DEBUG_PRINT("%02X ", configB[board][chip][i]);
            }
            DEBUG_PRINT("\n\n");
        }
    }

    return pdFALSE;
}

static const CLI_Command_Definition_t verifyAmsConfigCommandDefinition =
{
    "verifyAmsConfig",
    "verifyAmsConfig:\r\n Verify AMS config tables A and B\r\n",
    verifyAmsConfigCommand,
    0 /* Number of parameters */
};

BaseType_t calcDataPecCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    uint8_t data[6];
    uint8_t pec[2];
    
    // Parse the 6 parameters
    for (int i = 0; i < 6; i++) {
        const char * param = FreeRTOS_CLIGetParameter(commandString, i + 1, &paramLen);
        if (param == NULL) {
            COMMAND_OUTPUT("Error: Must provide exactly 6 hex bytes\n");
            return pdFALSE;
        }
        unsigned int val;
        // Parse hex directly (e.g. 01 00 00 FF 03 00 or 0x01 ... )
        if (sscanf(param, "%x", &val) != 1) {
            COMMAND_OUTPUT("Error: Failed to parse byte %d\n", i);
            return pdFALSE;
        }
        data[i] = (uint8_t)val;
    }

    // Run the Data PEC generator
    batt_gen_pec_data(data, 6, pec, 0);

    COMMAND_OUTPUT("Data: %02X %02X %02X %02X %02X %02X\n", 
            data[0], data[1], data[2], data[3], data[4], data[5]);
    COMMAND_OUTPUT("Calculated Data PEC (10-bit): %02X %02X\n", pec[0], pec[1]);

    return pdFALSE;
}

static const CLI_Command_Definition_t calcDataPecCommandDefinition =
{
    "calcDataPec",
    "calcDataPec <b0> <b1> <b2> <b3> <b4> <b5>:\r\n Calculates 10-bit Data PEC for 6 hex bytes\r\n",
    calcDataPecCommand,
    6 /* Number of parameters */
};

/* ===========================================================================
 * BMU bring-up test pipeline ("bmuSelfTest")
 *
 * Runs every automated check from the BMU Test Plan (Notion, Calibration
 * Pipeline task) in order, prints one PASS/FAIL line per test, and stops early
 * if a critical test fails. Run on a bench at low voltage.
 *
 * To add a test: write a function with the BmuTestFn signature below and add
 * one line to bmuTests[]. COMMAND_OUTPUT can only be used once per CLI call,
 * so the command prints one test per call and returns pdTRUE until done.
 *
 * Not automated (needs a person or extra hardware feedback): power rails,
 * connector continuity, contactors/PCDC, fans, lights, LIN, lamp check,
 * IL sweep. Those stay as manual steps in the test plan.
 * ========================================================================= */

/* Pass limits. TODO: confirm with lead for the new revision. */
#define SELFTEST_MIN_FREE_HEAP_BYTES   1000U
#define SELFTEST_CELL_MIN_V            LIMIT_LOWVOLTAGE    /* 2.5 V */
#define SELFTEST_CELL_MAX_V            LIMIT_HIGHVOLTAGE   /* 4.2 V */
#define SELFTEST_TEMP_MIN_C            (5.0F)
#define SELFTEST_TEMP_MAX_C            (45.0F)
#define SELFTEST_HV_MAX_V              (600.0F)
#define SELFTEST_ISOSPI_ITERATIONS     200
#define SELFTEST_MSG_LEN               80

typedef bool (*BmuTestFn)(char *msg, size_t len);   /* true = pass */

typedef struct {
    const char *name;
    BmuTestFn   run;
    bool        critical;   /* stop the pipeline if this one fails */
} BmuSelfTest_t;

/* Test plan A3: firmware running with enough free memory */
static bool selfTestHeap(char *msg, size_t len)
{
    size_t minFree = xPortGetMinimumEverFreeHeapSize();
    snprintf(msg, len, "min free heap %u B", (unsigned)minFree);
    return minFree >= SELFTEST_MIN_FREE_HEAP_BYTES;
}

/* Test plan E1: state machine finished boot and is idle with HV off */
static bool selfTestBootState(char *msg, size_t len)
{
    uint8_t s = fsmGetState(&fsmHandle);
    if (s >= STATE_ANY) {
        snprintf(msg, len, "bad state index %u", s);
        return false;
    }
    snprintf(msg, len, "state %s", BMU_states_string[s]);
    return s == STATE_HV_Disable;
}

/* Test plan C3: every interlock loop / latch sense reads closed */
static bool selfTestInterlockLoop(char *msg, size_t len)
{
    struct { const char *name; bool ok; } il[] = {
        { "BOTS",     getBOTS_Status() },
        { "EBOX IL",  getEbox_Il_Status() },
        { "BSPD",     getBSPD_Status() },
        { "HVD",      getHVD_Status() },
        { "AMS",      getAMS_Status() },
        { "IMD",      getIMD_Status() },
        { "CBRB",     getCBRB_Status() },
        { "TSMS",     getTSMS_Status() },
        { "HW check", getHwCheck_Status() },
    };
    for (size_t i = 0; i < sizeof(il) / sizeof(il[0]); i++) {
        if (!il[i].ok) {
            snprintf(msg, len, "%s open/fault", il[i].name);
            return false;
        }
    }
    snprintf(msg, len, "all closed");
    return true;
}

/* Test plan B1: write AMS config over isoSPI and read it back */
static bool selfTestAmsConfig(char *msg, size_t len)
{
    static uint8_t cfgA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
    static uint8_t cfgB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];

    if (batt_spi_wakeup(true) != HAL_OK) { snprintf(msg, len, "isoSPI wakeup failed"); return false; }
    batt_init_chip_configs();
    batt_init_chip_configs_pwm();
    if (batt_write_config() != HAL_OK) { snprintf(msg, len, "config write failed"); return false; }
    long_delay_us(2480);
    if (batt_spi_wakeup(true) != HAL_OK) { snprintf(msg, len, "isoSPI wakeup failed"); return false; }
    if (batt_read_config(cfgA, cfgB) != HAL_OK) { snprintf(msg, len, "config read failed (PEC?)"); return false; }

#if LTC_CHIP == ADBMS_CHIP_6830B
    /* batt_init_chip_configs() writes 0x1F to config A byte 3 (GPIO pulldowns off) */
    for (int b = 0; b < NUM_BOARDS; b++) {
        for (int c = 0; c < NUM_LTC_CHIPS_PER_BOARD; c++) {
            if ((cfgA[b][c][3] & 0x1F) != 0x1F) {
                snprintf(msg, len, "board %d chip %d cfgA[3]=0x%02X", b, c, cfgA[b][c][3]);
                return false;
            }
        }
    }
#endif
    snprintf(msg, len, "%d chips read back OK", NUM_DEVICES);
    return true;
}

/* Reads all cell voltages (with the dummy warm-up read, same as getCellVoltages) */
static HAL_StatusTypeDef selfTestReadCells(float *v)
{
    if (batt_spi_wakeup(true) != HAL_OK) return HAL_ERROR;
    batt_write_config();
    batt_read_cell_voltages(v);
    vTaskDelay(pdMS_TO_TICKS(5));
    return batt_read_cell_voltages(v);
}

/* Test plan B2: every cell voltage readable and in range */
static bool selfTestCellVoltages(char *msg, size_t len)
{
    static float v[NUM_VOLTAGE_CELLS];
    if (selfTestReadCells(v) != HAL_OK) { snprintf(msg, len, "cell voltage read failed"); return false; }
    for (int i = 0; i < NUM_VOLTAGE_CELLS; i++) {
        if (v[i] < SELFTEST_CELL_MIN_V || v[i] > SELFTEST_CELL_MAX_V) {
            snprintf(msg, len, "cell %d = %.3f V", i, v[i]);
            return false;
        }
    }
    snprintf(msg, len, "%d cells in range", NUM_VOLTAGE_CELLS);
    return true;
}

/* Test plan B3: every thermistor readable and near room temperature */
static bool selfTestCellTemps(char *msg, size_t len)
{
    static float t[NUM_TEMP_CELLS];
    if (batt_spi_wakeup(true) != HAL_OK) { snprintf(msg, len, "isoSPI wakeup failed"); return false; }
    batt_read_cell_temps(t);                  /* first pass settles mux/ADC */
    vTaskDelay(pdMS_TO_TICKS(50));
    if (batt_read_cell_temps(t) != HAL_OK) { snprintf(msg, len, "temp read failed"); return false; }
    for (int i = 0; i < NUM_TEMP_CELLS; i++) {
        if (t[i] < SELFTEST_TEMP_MIN_C || t[i] > SELFTEST_TEMP_MAX_C) {
            snprintf(msg, len, "channel %d = %.1f C", i, t[i]);
            return false;
        }
    }
    snprintf(msg, len, "%d channels in range", NUM_TEMP_CELLS);
    return true;
}

/* Test plan B4: no monitor chip in thermal shutdown */
static bool selfTestThermalShutdown(char *msg, size_t len)
{
    static uint8_t statc[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE];
    if (batt_spi_wakeup(true) != HAL_OK) { snprintf(msg, len, "isoSPI wakeup failed"); return false; }
    if (batt_read_rdstatc(statc) != HAL_OK) { snprintf(msg, len, "RDSTATC read failed"); return false; }
    for (int b = 0; b < NUM_BOARDS; b++) {
        for (int c = 0; c < NUM_LTC_CHIPS_PER_BOARD; c++) {
            if (rdstatc_thermal_shutdown(statc[b][c])) {
                snprintf(msg, len, "board %d chip %d in thermal SD", b, c);
                return false;
            }
        }
    }
    snprintf(msg, len, "none in shutdown");
    return true;
}

#if IS_BOARD_F7 && (LTC_CHIP == ADBMS_CHIP_6830B)
/* Clears all balancing. Always called at the end of the balancing test. */
static HAL_StatusTypeDef selfTestStopBalancing(void)
{
    if (batt_unset_balancing_all_cells() != HAL_OK) return HAL_ERROR;
    if (batt_set_disharge_timer(DT_OFF) != HAL_OK) return HAL_ERROR;
    if (batt_spi_wakeup(true) != HAL_OK) return HAL_ERROR;
    return batt_write_balancing_config();
}

/* Reads back PWM duty for every cell. */
static HAL_StatusTypeDef selfTestReadDuty(uint8_t *duty)
{
    static uint8_t pwma[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
    static uint8_t pwmb[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
    if (batt_spi_wakeup(true) != HAL_OK) return HAL_ERROR;
    if (batt_read_pwm(pwma, pwmb) != HAL_OK) return HAL_ERROR;
    for (int g = 0; g < NUM_VOLTAGE_CELLS; g++) {
        duty[g] = (uint8_t)batt_pwm_duty_from_pwm_readback(g, pwma, pwmb);
    }
    return HAL_OK;
}
#endif

/* Test plan B5: balance cell 0 only, check readback, then turn everything off */
static bool selfTestBalancing(char *msg, size_t len)
{
#if IS_BOARD_F7 && (LTC_CHIP == ADBMS_CHIP_6830B)
    static uint8_t duty[NUM_VOLTAGE_CELLS];
    bool pass = true;

    if (batt_unset_balancing_all_cells() != HAL_OK ||
        batt_balance_cell(0) != HAL_OK ||
        batt_set_disharge_timer(DT_30_SEC) != HAL_OK ||
        batt_spi_wakeup(true) != HAL_OK ||
        batt_write_balancing_config() != HAL_OK) {
        snprintf(msg, len, "could not enable balancing on cell 0");
        pass = false;
    } else if (selfTestReadDuty(duty) != HAL_OK) {
        snprintf(msg, len, "PWM readback failed (on)");
        pass = false;
    } else if (duty[0] == 0) {
        snprintf(msg, len, "cell 0 duty is 0 after enable");
        pass = false;
    } else {
        for (int g = 1; g < NUM_VOLTAGE_CELLS; g++) {
            if (duty[g] != 0) {
                snprintf(msg, len, "cell %d on but only cell 0 requested", g);
                pass = false;
                break;
            }
        }
    }

    /* Always switch balancing off, even if the test failed */
    if (selfTestStopBalancing() != HAL_OK) {
        snprintf(msg, len, "FAILED TO STOP BALANCING, run stopDischargeCells");
        return false;
    }
    if (pass) {
        if (selfTestReadDuty(duty) != HAL_OK) {
            snprintf(msg, len, "PWM readback failed (off)");
            return false;
        }
        for (int g = 0; g < NUM_VOLTAGE_CELLS; g++) {
            if (duty[g] != 0) {
                snprintf(msg, len, "cell %d still on after stop", g);
                return false;
            }
        }
        snprintf(msg, len, "cell 0 on/off OK");
    }
    return pass;
#else
    snprintf(msg, len, "skipped (ADBMS6830 on F7 only)");
    return true;
#endif
}

/* Test plan F2: isoSPI noise check after new filter/TVS - many reads, zero errors */
static bool selfTestIsoSpiStress(char *msg, size_t len)
{
    static float v[NUM_VOLTAGE_CELLS];
    int errors = 0;
    for (int i = 0; i < SELFTEST_ISOSPI_ITERATIONS; i++) {
        if (batt_spi_wakeup(true) != HAL_OK || batt_read_cell_voltages(v) != HAL_OK) {
            errors++;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    snprintf(msg, len, "%d/%d reads failed", errors, SELFTEST_ISOSPI_ITERATIONS);
    return errors == 0;
}

/* Test plan C1: HV shunt values readable and plausible */
static bool selfTestHvMeasure(char *msg, size_t len)
{
    float IBus = 0, VBus = 0, VBatt = 0;
    if (getIBus(&IBus) != HAL_OK || getVBus(&VBus) != HAL_OK || getVBatt(&VBatt) != HAL_OK) {
        snprintf(msg, len, "could not read shunt values");
        return false;
    }
    /* x != x catches NaN */
    if (VBus != VBus || VBatt != VBatt || IBus != IBus ||
        VBus < -1.0F || VBus > SELFTEST_HV_MAX_V ||
        VBatt < -1.0F || VBatt > SELFTEST_HV_MAX_V) {
        snprintf(msg, len, "implausible VBus %.1f VBatt %.1f", VBus, VBatt);
        return false;
    }
    snprintf(msg, len, "VBus %.1f V, VBatt %.1f V, I %.2f A", VBus, VBatt, IBus);
    return true;
}

/* Test plan C4: IMD answers over CAN with a valid threshold */
static bool selfTestImd(char *msg, size_t len)
{
    uint16_t kohm = 0;
    if (imdRequestIsolationThresholdError() != HAL_OK) {
        snprintf(msg, len, "IMD request send failed");
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(IMD_CLI_RESPONSE_WAIT_MS));
    if (!imdGetIsolationThresholdError(&kohm)) {
        snprintf(msg, len, "no IMD response on CAN");
        return false;
    }
    if (kohm < IMD_ISOLATION_THRESHOLD_ERROR_MIN_KOHM || kohm > IMD_ISOLATION_THRESHOLD_ERROR_MAX_KOHM) {
        snprintf(msg, len, "threshold %u kOhm out of range", kohm);
        return false;
    }
    snprintf(msg, len, "threshold %u kOhm", kohm);
    return true;
}

/* The pipeline, in test plan order. Add new tests here. */
static const BmuSelfTest_t bmuTests[] = {
    { "Firmware alive (A3)",     selfTestHeap,            true  },
    { "AMS config isoSPI (B1)",  selfTestAmsConfig,       true  },
    { "Cell voltages (B2)",      selfTestCellVoltages,    true  },
    { "Cell temps (B3)",         selfTestCellTemps,       false },
    { "Thermal shutdown (B4)",   selfTestThermalShutdown, false },
    { "Balancing (B5)",          selfTestBalancing,       false },
    { "isoSPI stress (F2)",      selfTestIsoSpiStress,    false },
    { "HV shunt (C1)",           selfTestHvMeasure,       false },
    { "Interlock loop (C3)",     selfTestInterlockLoop,   false },
    { "IMD over CAN (C4)",       selfTestImd,             false },
    { "Boot state (E1)",         selfTestBootState,       false },
};
#define NUM_BMU_TESTS ((int)(sizeof(bmuTests) / sizeof(bmuTests[0])))

BaseType_t bmuSelfTestCommand(char *writeBuffer, size_t writeBufferLength,
                              const char *commandString)
{
    static int idx = 0;
    static int passed = 0;
    static bool stopped = false;
    char msg[SELFTEST_MSG_LEN] = "";

    (void)commandString;

    /* Last call: print the summary and reset for next time */
    if (idx >= NUM_BMU_TESTS || stopped) {
        COMMAND_OUTPUT("%s: %d/%d passed%s\n",
                       stopped ? "STOPPED" : "DONE", passed, NUM_BMU_TESTS,
                       stopped ? " (critical test failed)" : "");
        idx = 0;
        passed = 0;
        stopped = false;
        return pdFALSE;
    }

    bool ok = bmuTests[idx].run(msg, sizeof(msg));
    if (ok) {
        passed++;
    } else if (bmuTests[idx].critical) {
        stopped = true;
    }
    COMMAND_OUTPUT("[%s] %d/%d %s: %s\n", ok ? "PASS" : "FAIL",
                   idx + 1, NUM_BMU_TESTS, bmuTests[idx].name, msg);
    idx++;
    return pdTRUE;
}
static const CLI_Command_Definition_t bmuSelfTestCommandDefinition =
{
    "bmuSelfTest",
    "bmuSelfTest:\r\n Run the automated BMU bring-up test pipeline (bench, low voltage only)\r\n",
    bmuSelfTestCommand,
    0 /* Number of parameters */
};



HAL_StatusTypeDef stateMachineMockInit()
{
    cliSetVBatt(0);
    cliSetVBus(0);
    cliSetIBus(0);

    if (FreeRTOS_CLIRegisterCommand(&debugUartOverCanCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&printHVMeasurementsCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&vBattCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&vBusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&currentCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&hvFaultCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&hvToggleCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&mockFsmEventCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&printStateCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&printStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setChannelTempCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&mockThermistorReadCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setCellVoltageCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&printBattInfoCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&testLowPassFilterCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&brakePressureCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }    
    if (FreeRTOS_CLIRegisterCommand(&setPosContCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setNegContCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setPCDCCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getBrakePressureCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
#if IS_BOARD_F7
    if (FreeRTOS_CLIRegisterCommand(&setImdErrorThresholdCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getImdErrorThresholdCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
#endif
    if (FreeRTOS_CLIRegisterCommand(&stopChargeCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&startChargeCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&maxChargeCurrentCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&chargerStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&carCanStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&chargeCartHeartbeatMockCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&sendChargerCLICommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&chargerCanStartCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&startBalanceCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&stopBalanceCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&balanceNowCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&balanceCellCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&hitlPrechargeModeCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&bspdStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&tsmsStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&hvdStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&sendCellCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&stopSendCellCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&fakeEnterChargeModeCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&forceChargeModeCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setOverVoltageLimitCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setUnderVoltageLimitCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&cbrbStatusCommandDefinition) != pdPASS) {
		return HAL_ERROR;
	}
    if (FreeRTOS_CLIRegisterCommand(&socCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&balanceCellsCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setStateBusHVSendPeriodCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getStateBusHVSendPeriodCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getCellIRCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&setCellIRCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getCellVoltagesCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getCellTempsCommandDefinition) != pdPASS) {
        DEBUG_PRINT("getCellTempsCommandDefinition failed\n");
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getCellVoltagesADSVCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getOpenCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getOpenBoardCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&csDiffCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&csDiffResetCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&owLogCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&owLogResetCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&ivtStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&chipTempsCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&dischargeCellsCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&stopDischargeCellsCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getDischargeDccCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getThermalShutdownCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&readAmsConfigCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&verifyAmsConfigCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&calcDataPecCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&bmuSelfTestCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }

    return HAL_OK;
}
