/**
 *******************************************************************************
 * @file    boardMonitor.c
 * @date    Dec 2026
 * @brief   Watches 2027 VCU's sensor supplies and fused outputs, sends a DTC when one fails
 *
 ******************************************************************************
 */
#include "boardMonitor.h"
#include "brakeAndThrottle.h"
#include "bsp.h"
#include "debug.h"
#include "vcu_F7_can.h"
#include "vcu_F7_dtc.h"

#define ARRAY_LENGTH(array) (sizeof(array) / sizeof((array)[0]))

static const struct {
    ADC_Indices_t snsMonIndex;
    const char *name;
} sensorSupplies[] = {
    { SNS_MON_1_INDEX, "Throttle A" },
    { SNS_MON_2_INDEX, "Throttle B" },
    { SNS_MON_3_INDEX, "Brake position" },
    { SNS_MON_4_INDEX, "Brake pressure" },
    { SNS_MON_5_INDEX, "Steering" },
};

static const struct {
    GPIO_TypeDef *port;
    uint16_t pin;
    const char *name;
} outputs[] = {
    { ST_AMS_LAMP_GPIO_Port, ST_AMS_LAMP_Pin, "AMS lamp 12V" },
    { ST_IMD_LAMP_GPIO_Port, ST_IMD_LAMP_Pin, "IMD lamp 12V" },
    { ST_BUZ1_GPIO_Port, ST_BUZ1_Pin, "Buzzer 1 12V" },
    { ST_BUZ2_GPIO_Port, ST_BUZ2_Pin, "Buzzer 2 12V" },
    { ST_WS_F_GPIO_Port, ST_WS_F_Pin, "Front wheel speed 12V" },
    { ST_WS_R_GPIO_Port, ST_WS_R_Pin, "Rear wheel speed 12V" },
    { DASH_FAULT_N_GPIO_Port, DASH_FAULT_N_Pin, "Dash 5V" },    // Stays off until a power cycle
    { PG_5V_GPIO_Port, PG_5V_Pin, "Board 5V" },
};

static bool isOutputOk(size_t i)
{
    return HAL_GPIO_ReadPin(outputs[i].port, outputs[i].pin) == GPIO_PIN_SET;
}

static uint32_t getBadSensorSupplies(void)
{
    uint32_t bad = 0;
    for (size_t i = 0; i < ARRAY_LENGTH(sensorSupplies); i++) {
        if (!isSensorSupplyOk(sensorSupplies[i].snsMonIndex)) {
            bad |= 1UL << i;
        }
    }
    return bad;
}

static uint32_t getBadOutputs(void)
{
    uint32_t bad = 0;
    for (size_t i = 0; i < ARRAY_LENGTH(outputs); i++) {
        if (!isOutputOk(i)) {
            bad |= 1UL << i;
        }
    }
    return bad;
}

void checkBoard(void)
{
    static uint32_t sentBadSupplies = 0;
    static uint32_t sentBadOutputs = 0;

    const uint32_t badSupplies = isAdcDataFresh() ? getBadSensorSupplies() : sentBadSupplies;
    const uint32_t badOutputs = getBadOutputs();

    if (badSupplies != sentBadSupplies) {
        ERROR_PRINT("Sensor 5V supplies out of range: 0x%02lX, see boardStatus\n", badSupplies);
        if (sendDTC_WARNING_VCU_Sensor_Supply(badSupplies) == HAL_OK) {
            sentBadSupplies = badSupplies;
        }
    }

    if (badOutputs != sentBadOutputs) {
        ERROR_PRINT("Fused outputs or 5V bad: 0x%02lX, see boardStatus\n", badOutputs);
        if (sendDTC_WARNING_VCU_Output_Fault(badOutputs) == HAL_OK) {
            sentBadOutputs = badOutputs;
        }
    }

    HAL_GPIO_WritePin(WARN_LED_PORT, WARN_LED_PIN, (badSupplies || badOutputs) ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void printBoardStatus(void)
{
    CONSOLE_PRINT("12V input: %.1f V\n", getGlvVoltage());
    for (size_t i = 0; i < ARRAY_LENGTH(sensorSupplies); i++) {
        CONSOLE_PRINT("%s 5V supply: %.2f V (%s)\n", sensorSupplies[i].name,
                      getSensorSupplyVoltage(sensorSupplies[i].snsMonIndex),
                      isSensorSupplyOk(sensorSupplies[i].snsMonIndex) ? "OK" : "BAD");
    }
    for (size_t i = 0; i < ARRAY_LENGTH(outputs); i++) {
        CONSOLE_PRINT("%s: %s\n", outputs[i].name, isOutputOk(i) ? "OK" : "BAD");
    }
}
