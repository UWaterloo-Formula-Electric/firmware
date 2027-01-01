#include "drive_by_wire_mock.h"
#include "drive_by_wire.h"
#include "debug.h"
#include "string.h"
#include "state_machine.h"
#include "FreeRTOS_CLI.h"
#include "task.h"
#include "cmsis_os.h"
#include "vcu_F7_can.h"
#include "brakeAndThrottle.h"
#include "calibration.h"
#include "canReceive.h"
#include "endurance_mode.h"
#include "bsp.h"
#include "motorController.h"
#include "traction_control.h"

extern osThreadId driveByWireHandle;
extern uint32_t brakeThrottleSteeringADCVals[NUM_ADC_CHANNELS];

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

BaseType_t pduMCsOnOffMock(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (STR_EQ(param, "on", paramLen)) {
        xTaskNotify( driveByWireHandle,
                            (1<<NTFY_MCs_ON),
                            eSetBits );
    } else if (STR_EQ(param, "off", paramLen)) {
        xTaskNotify( driveByWireHandle,
                            (1<<NTFY_MCs_OFF),
                            eSetBits );
    } else {
        COMMAND_OUTPUT("Unknown parameter\n");
        return pdFALSE;
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t mcOnOffCommandDefinition =
{
    "mc",
    "mc <on|off>:\r\n Send notify that MCs are on|off (normal sent by PDU)\r\n",
    pduMCsOnOffMock,
    1 /* Number of parameters */
};

BaseType_t getThrottle(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    float throttle = 0;
    ThrottleFailure_t failure;
    ThrottleStatus_t rc = getNewThrottle(&throttle, &failure);
    COMMAND_OUTPUT("Throttle %f, status (%s), failure reason %d\n", throttle, rc==THROTTLE_OK?"OK":"FAIL", failure);

    return pdFALSE;
}
static const CLI_Command_Definition_t getThrottleCommandDefinition =
{
    "getThrottle",
    "getThrottle:\r\n Get throttle and throttle state\r\n",
    getThrottle,
    0 /* Number of parameters */
};

BaseType_t getSteering(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    float steeringAngle = getSteeringAngle();
    COMMAND_OUTPUT("Steering Angle: %f degrees\n", steeringAngle);

    return pdFALSE;
}
static const CLI_Command_Definition_t getSteeringCommandDefinition =
{
    "getSteering",
    "getSteering:\r\n Get steering angle in degrees\r\n",
    getSteering,
    0 /* Number of parameters */
};

BaseType_t getBrake(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    float brake = getBrakePositionPercent();
    float brakePressure = getBrakePressurePercent();
    float brakePosition = getBrakePotentiometerPercent();
    COMMAND_OUTPUT("Brake %f (pressure: %f, position: %f)\n",
                   brake,
                   brakePressure,
                   brakePosition);

    return pdFALSE;
}
static const CLI_Command_Definition_t getBrakeCommandDefinition =
{
    "getBrake",
    "getBrake:\r\n Get brake position\r\n",
    getBrake,
    0 /* Number of parameters */
};

BaseType_t getFakeThrottleAB(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    uint32_t thA = ADC_12_BIT_2_12_BIT(brakeThrottleSteeringADCVals[THROTTLE_A_INDEX]);
    uint32_t thB = ADC_12_BIT_2_12_BIT(brakeThrottleSteeringADCVals[THROTTLE_B_INDEX]);

    COMMAND_OUTPUT("Throttle A %f (ADC: %lu), B %f (ADC: %lu)\n",
                   calculate_throttle_percent1(thA),
                   thA,
                   calculate_throttle_percent2(thB),
                   thB);

    return pdFALSE;
}

static const CLI_Command_Definition_t getThrottleABCommandDefinition =
{
    "getThrottleAB",
    "getThrottleAB:\r\n Get throttle pots A and B\r\n",
    getFakeThrottleAB,
    0 /* Number of parameters */
};

BaseType_t getADCInputs(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{

    uint32_t thA = getThrottleAFiltered();
    uint32_t thB = getThrottleBFiltered();

    DEBUG_PRINT("Throttle A %f (ADC: %lu), B %f (ADC: %lu)\n",
                calculate_throttle_percent1(thA),
                thA,
                calculate_throttle_percent2(thB),
                thB);
    DEBUG_PRINT("Brake Pos: %lu, brake pres: %lu, steering pos: %lu\n",
                brakeThrottleSteeringADCVals[BRAKE_POS_INDEX],
                brakeThrottleSteeringADCVals[BRAKE_PRES_INDEX],
                brakeThrottleSteeringADCVals[STEERING_INDEX]);

    return pdFALSE;
}
static const CLI_Command_Definition_t getADCInputsCommandDefinition =
{
    "adcInputs",
    "adcInputs:\r\n Get adc input values\r\n",
    getADCInputs,
    0 /* Number of parameters */
};

BaseType_t fakeButton(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static const struct {
        const char *name;
        VCU_Events_t event;
    } buttons[] = {
        { "hv", EV_BTN_HV_Toggle },
        { "em", EV_BTN_EM_Toggle },
        { "tc", EV_BTN_TC_Toggle },
        { "endurance", EV_BTN_Endurance_Mode_Toggle },
        { "regen", EV_BTN_Regen_Toggle },
        { "cooling", EV_BTN_Cooling_Toggle },
    };

    BaseType_t paramLen;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    for (size_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++) {
        if (strlen(buttons[i].name) == (size_t)paramLen && STR_EQ(param, buttons[i].name, paramLen)) {
            fsmSendEvent(&VCUFsmHandle, buttons[i].event, portMAX_DELAY);
            COMMAND_OUTPUT("Sent %s button press\n", buttons[i].name);
            return pdFALSE;
        }
    }

    COMMAND_OUTPUT("Usage: btn <hv|em|tc|endurance|regen|cooling>\n");
    return pdFALSE;
}
static const CLI_Command_Definition_t fakeButtonCommandDefinition =
{
    "btn",
    "btn <hv|em|tc|endurance|regen|cooling>:\r\n Fake a dash button press\r\n",
    fakeButton,
    1 /* Number of parameters */
};

// Prints one line per call, returning pdTRUE while there are more
BaseType_t vcuStatus(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    static uint8_t line = 0;

    if (line == 0) {
        uint32_t state = fsmGetState(&VCUFsmHandle);
        COMMAND_OUTPUT("State: %s | regen %s, TC %s, endurance %s | calibration %s\n",
                       state < STATE_ANY ? VCU_States_String[state] : "unknown",
                       isRegenEnabled() ? "ON" : "off",
                       is_TC_enabled() ? "ON" : "off",
                       is_endurance_mode_enabled() ? "ON" : "off",
                       isCalibrationValid() ? "OK" : "INVALID");
    } else if (line == 1) {
        uint32_t ageMs;
        if (getInverterMsgAgeMs(&ageMs)) {
            COMMAND_OUTPUT("Inverter: %s (last msg %lu ms ago), lockout %s\n",
                           isInverterResponding() ? "responding" : "NOT RESPONDING", ageMs,
                           isLockoutDisabled() ? "released" : "on");
        } else {
            COMMAND_OUTPUT("Inverter: no message since boot\n");
        }
    } else {
        const char *holdReason = getTorqueHoldReason();
        if (fsmGetState(&VCUFsmHandle) != STATE_EM_Enable) {
            COMMAND_OUTPUT("Torque: off, not in EM\n");
        } else if (holdReason != NULL) {
            COMMAND_OUTPUT("Torque: held at 0 (%s)\n", holdReason);
        } else {
            COMMAND_OUTPUT("Torque: allowed\n");
        }
        line = 0;
        return pdFALSE;
    }

    line++;
    return pdTRUE;
}
static const CLI_Command_Definition_t vcuStatusCommandDefinition =
{
    "vcuStatus",
    "vcuStatus:\r\n Show state, modes, calibration, inverter link and torque hold\r\n",
    vcuStatus,
    0 /* Number of parameters */
};

BaseType_t fakeEM_Toggle(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    fsmSendEventISR(&VCUFsmHandle, EV_EM_Toggle);
    return pdFALSE;
}
static const CLI_Command_Definition_t emToggleCommandDefinition =
{
    "emToggle",
    "emToggle:\r\n Send em toggle event\r\n",
    fakeEM_Toggle,
    0 /* Number of parameters */
};

BaseType_t fakeHVStateChange(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    bool newHVState;
    BaseType_t paramLen;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (STR_EQ(param, "enable", paramLen)) {
        newHVState = true;
    } else if (STR_EQ(param, "disable", paramLen)) {
        newHVState = false;
    } else {
        COMMAND_OUTPUT("Unknown parameter\n");
        return pdFALSE;
    }

    // The FSM goes fatal if it is told HV is on twice
    if (newHVState == (HV_Power_State == HV_Power_State_On)) {
        COMMAND_OUTPUT("HV state is already %s\n", newHVState ? "enabled" : "disabled");
        return pdFALSE;
    }

    // Same as CAN_Msg_BMU_HV_Power_State_Callback: set the state, then tell the FSM
    HV_Power_State = newHVState ? HV_Power_State_On : HV_Power_State_Off;
    fsmSendEvent(&VCUFsmHandle, newHVState ? EV_CAN_Receive_HV : EV_Hv_Disable, portMAX_DELAY);
    COMMAND_OUTPUT("HV state set to %s\n", newHVState ? "enabled" : "disabled");

    return pdFALSE;
}
static const CLI_Command_Definition_t hvStateCommandDefinition =
{
    "hvState",
    "hvState <enable|disable>:\r\n Fake the BMU saying HV is on|off\r\n",
    fakeHVStateChange,
    1 /* Number of parameters */
};
BaseType_t printState(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    uint8_t index = fsmGetState(&VCUFsmHandle);
    if (index >= 0 && index < STATE_ANY){
        COMMAND_OUTPUT("State: %s\n", VCU_States_String[index]);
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
    0/* Number of parameters */
};

BaseType_t torqueDemandMaxCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * torqueMaxString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    uint64_t maxTorqueDemand;
    sscanf(torqueMaxString, "%llu", &maxTorqueDemand);

    if(maxTorqueDemand > MAX_MOTOR_TORQUE_NM){
        COMMAND_OUTPUT("Max torque input out of range, must be between 0 and 231Nm");
    }else{
        setTorqueLimit(maxTorqueDemand);    
        COMMAND_OUTPUT("Setting max torque demand to %llu (Nm)\n", maxTorqueDemand); 
    }
    return pdFALSE;
}
static const CLI_Command_Definition_t torqueDemandMaxCommandDefinition =
{
    "maxTorque",
    "maxTorque <maxTorque>:\r\n  Set max torque demand (Nm)\r\n",
    torqueDemandMaxCommand,
    1 /* Number of parameters */
};

BaseType_t speedLimitCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * speedMaxString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    uint64_t speedLimitMax;
    sscanf(speedMaxString, "%llu", &speedLimitMax);

    setForwardSpeedLimit(speedLimitMax);

    COMMAND_OUTPUT("Setting max speed to %llu (rpm)\n", speedLimitMax);

    return pdFALSE;
}
static const CLI_Command_Definition_t speedLimitCommandDefinition =
{
    "speedLimit",
    "speedLimit <maxSpeed>:\r\n  Set max speed (rpm)\r\n",
    speedLimitCommand,
    1 /* Number of parameters */
};

BaseType_t mcInitCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    HAL_StatusTypeDef rc = mcInit();
    if (rc != HAL_OK) {
        ERROR_PRINT("Failed to start motor controllers\n");
        return rc;
    }

    COMMAND_OUTPUT("MCs Inited\n");

    return pdFALSE;
}
static const CLI_Command_Definition_t mcInitCommandDefinition =
{
    "mcInit",
    "mcInit :\r\n  Start motor controllers\r\n",
    mcInitCommand,
    0 /* Number of parameters */
};

BaseType_t invParamReadCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char *addressString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    int address;
    if (addressString == NULL || sscanf(addressString, "%i", &address) != 1) {
        COMMAND_OUTPUT("Invalid inverter parameter address\r\n");
        return pdFALSE;
    }

    if (address < 0 || address > 0xFFFF) {
        COMMAND_OUTPUT("Invalid inverter parameter address\r\n");
        return pdFALSE;
    }

    if (mcReadParamCommand((uint16_t)address, 0) != HAL_OK) {
        COMMAND_OUTPUT("Failed to send inverter parameter read\r\n");
        return pdFALSE;
    }

    COMMAND_OUTPUT("Sent inverter parameter read: addr=%u (0x%04X)\r\n",
                   (unsigned int)address,
                   (unsigned int)address);
    return pdFALSE;
}

static const CLI_Command_Definition_t invParamReadCommandDefinition =
{
    "invParamRead",
    "invParamRead <addr>:\r\n  Read CM200DZ parameter addr. addr may be decimal or hex.\r\n",
    invParamReadCommand,
    1 /* Number of parameters */
};

BaseType_t invParamWriteCommand(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char *addressString = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);
    const char *dataString = FreeRTOS_CLIGetParameter(commandString, 2, &paramLen);

    int address;
    int data;
    if (addressString == NULL || sscanf(addressString, "%i", &address) != 1) {
        COMMAND_OUTPUT("Invalid inverter parameter address\r\n");
        return pdFALSE;
    }
    if (dataString == NULL || sscanf(dataString, "%i", &data) != 1) {
        COMMAND_OUTPUT("Invalid inverter parameter data\r\n");
        return pdFALSE;
    }

    if (address < 0 || address > 0xFFFF) {
        COMMAND_OUTPUT("Invalid inverter parameter address\r\n");
        return pdFALSE;
    }

    if (data < 0 || data > 0xFFFF) {
        COMMAND_OUTPUT("Invalid inverter parameter data\r\n");
        return pdFALSE;
    }

    if (mcWriteParamCommand((uint16_t)address, (uint16_t)data) != HAL_OK) {
        COMMAND_OUTPUT("Failed to send inverter parameter write\r\n");
        return pdFALSE;
    }

    COMMAND_OUTPUT("Sent inverter parameter write: addr=%u (0x%04X), data=%u (0x%04X)\r\n",
                   (unsigned int)address,
                   (unsigned int)address,
                   (unsigned int)data,
                   (unsigned int)data);
    return pdFALSE;
}

static const CLI_Command_Definition_t invParamWriteCommandDefinition =
{
    "invParamWrite",
    "invParamWrite <addr> <data>:\r\n  Write CM200DZ parameter addr. Values may be decimal or hex.\r\n",
    invParamWriteCommand,
    2 /* Number of parameters */
};

/* COMMAND_OUTPUT overwrites the buffer, so these print once per call */
BaseType_t calShow(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    COMMAND_OUTPUT("Throttle A %lu-%lu, B %lu-%lu (%s)\n",
                   calibration.throttleALow, calibration.throttleAHigh,
                   calibration.throttleBLow, calibration.throttleBHigh,
                   !THROTTLE_CALIBRATION_USE_EEPROM ? "static" : isCalibrationValid() ? "EEPROM" : "NOT CALIBRATED");

    return pdFALSE;
}
static const CLI_Command_Definition_t calShowCommandDefinition =
{
    "calShow",
    "calShow:\r\n Show the throttle limits in use (raw ADC)\r\n",
    calShow,
    0 /* Number of parameters */
};

BaseType_t calThrottle(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    BaseType_t paramLen;
    const char * param = FreeRTOS_CLIGetParameter(commandString, 1, &paramLen);

    if (STR_EQ(param, "released", paramLen)) {
        const char *error = calibrationCaptureReleased();
        if (error != NULL) {
            COMMAND_OUTPUT("Failed: %s\n", error);
        } else {
            COMMAND_OUTPUT("Released captured, now hold the pedal down and run calThrottle pressed\n");
        }
    } else if (STR_EQ(param, "pressed", paramLen)) {
        const char *error = calibrationCapturePressed();
        if (error != NULL) {
            COMMAND_OUTPUT("Failed: %s\n", error);
        } else {
            COMMAND_OUTPUT("Throttle calibration saved, check it with calShow\n");
        }
    } else {
        COMMAND_OUTPUT("Usage: calThrottle <released|pressed>\n");
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t calThrottleCommandDefinition =
{
    "calThrottle",
    "calThrottle <released|pressed>:\r\n Calibrate the throttle, released first, EM off\r\n",
    calThrottle,
    1 /* Number of parameters */
};

BaseType_t calSet(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    Calibration_t newCalibration;
    uint32_t *limits[] = { &newCalibration.throttleALow, &newCalibration.throttleAHigh,
                           &newCalibration.throttleBLow, &newCalibration.throttleBHigh };

    for (int i = 0; i < 4; i++) {
        BaseType_t paramLen;
        const char * param = FreeRTOS_CLIGetParameter(commandString, i + 1, &paramLen);
        if (sscanf(param, "%lu", limits[i]) != 1) {
            COMMAND_OUTPUT("Failed: limits must be raw ADC numbers\n");
            return pdFALSE;
        }
    }

    const char *error = calibrationSave(&newCalibration);
    if (error != NULL) {
        COMMAND_OUTPUT("Failed: %s\n", error);
    } else {
        COMMAND_OUTPUT("Throttle calibration saved, check it with calShow\n");
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t calSetCommandDefinition =
{
    "calSet",
    "calSet <A low> <A high> <B low> <B high>:\r\n Save throttle limits (raw ADC), EM off\r\n",
    calSet,
    4 /* Number of parameters */
};

BaseType_t calErase(char *writeBuffer, size_t writeBufferLength,
                       const char *commandString)
{
    const char *error = calibrationErase();
    if (error != NULL) {
        COMMAND_OUTPUT("Failed: %s\n", error);
    } else {
        COMMAND_OUTPUT("Throttle calibration erased, EM is blocked until calThrottle or calSet is run\n");
    }

    return pdFALSE;
}
static const CLI_Command_Definition_t calEraseCommandDefinition =
{
    "calErase",
    "calErase:\r\n Erase the saved throttle calibration, EM off\r\n",
    calErase,
    0 /* Number of parameters */
};

HAL_StatusTypeDef stateMachineMockInit()
{
    if (FreeRTOS_CLIRegisterCommand(&calShowCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&calThrottleCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&calSetCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&calEraseCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&fakeButtonCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&vcuStatusCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&emToggleCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&hvStateCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&printStateCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&mcOnOffCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&debugUartOverCanCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getThrottleABCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getThrottleCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }    
    if (FreeRTOS_CLIRegisterCommand(&getADCInputsCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&torqueDemandMaxCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&speedLimitCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&mcInitCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&invParamReadCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&invParamWriteCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getBrakeCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }
    if (FreeRTOS_CLIRegisterCommand(&getSteeringCommandDefinition) != pdPASS) {
        return HAL_ERROR;
    }


    return HAL_OK;
}
