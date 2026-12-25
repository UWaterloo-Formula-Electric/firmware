/*
 * PC test of the PDU load channel manager (pdu/Src/loadChannels.c). Not part of the firmware build.
 *
 * Build and run from the repo root:
 *     gcc -std=c11 -Wall -Wextra -Werror -Ipdu/Test/stubs -Ipdu/Inc pdu/Test/loadChannelsTest.c \
 *         pdu/Src/loadChannels.c -o /tmp/lcTest && /tmp/lcTest
 *
 * loadChannels.c is compiled unchanged against the small stand-in headers in pdu/Test/stubs (GPIO, CAN signals). The test plays the part of the tasks that call it and checks the pins and what goes out on CAN.
 *
 * sendCAN_PDU_ChannelStatus() below runs the VCU's own receive logic (CAN_Msg_PDU_ChannelStatus_Callback in
 * vcu/Src/canReceive.c on 2027_VCU) on every message the PDU sends, so the test sees what the VCU would conclude.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

#include "bsp.h"
#include "pdu_can.h"
#include "loadChannels.h"

/*********************************************************************************************************************/
/*--------------------------------------------------Stand-ins--------------------------------------------------------*/
/*********************************************************************************************************************/
GPIO_TypeDef testPortHc;
GPIO_TypeDef testPortMc;
GPIO_TypeDef testPortLc;

volatile int64_t StatusPowerCoolingPump1;
volatile int64_t StatusPowerCoolingPump2;
volatile int64_t StatusPowerRadiator1;
volatile int64_t StatusPowerRadiator2;
volatile int64_t StatusPowerAccFan1;
volatile int64_t StatusPowerAccFan2;
volatile int64_t StatusPowerAccFan3;
volatile int64_t StatusPowerVCU;
volatile int64_t StatusPowerBMU;
volatile int64_t StatusPowerInverter;
volatile int64_t StatusPowerMotec;
volatile int64_t StatusPowerBrakeLight;
volatile int64_t StatusPowerTransponder;
volatile int64_t StatusPowerLapBeacon;

static uint32_t nowMs;
static int pinWrites;

void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{
    pinWrites++;
    if (state == GPIO_PIN_SET)
    {
        port->ODR |= pin;
    }
    else
    {
        port->ODR &= ~(uint32_t)pin;
    }
}

/* The CAN bus, with the VCU on the other end */
static bool canDown;            // the CAN queue refuses the message
static int sendAttempts;
static int messagesSent;
static int64_t lastSentInverter;
static int64_t lastSentBrake;

static bool vcuMotorControllersStatus;      // motorControllersStatus in vcu/Src/canReceive.c
static int vcuNotifiedOn;                   // NTFY_MCs_ON given to the VCU's drive-by-wire task
static int vcuNotifiedOff;                  // NTFY_MCs_OFF

HAL_StatusTypeDef sendCAN_PDU_ChannelStatus(void)
{
    sendAttempts++;
    if (canDown)
    {
        return HAL_ERROR;
    }
    messagesSent++;
    lastSentInverter = StatusPowerInverter;
    lastSentBrake = StatusPowerBrakeLight;

    // vcu/Src/canReceive.c on 2027_VCU, CAN_Msg_PDU_ChannelStatus_Callback()
    bool inverterOn = (StatusPowerInverter == StatusPowerVCU_CHANNEL_ON);
    if (!vcuMotorControllersStatus && inverterOn)
    {
        vcuNotifiedOn++;
        vcuMotorControllersStatus = true;
    }
    else if (vcuMotorControllersStatus && !inverterOn)
    {
        vcuNotifiedOff++;
        vcuMotorControllersStatus = false;
    }
    return HAL_OK;
}

/*********************************************************************************************************************/
/*---------------------------------------------------Test tools------------------------------------------------------*/
/*********************************************************************************************************************/
static int failures;
static int checks;
static const char *scenario = "";

#define CHECK(cond) do { \
        checks++; \
        if (!(cond)) { \
            failures++; \
            printf("  FAIL [%s] line %d: %s (t=%lu ms, driven=0x%06lX, sent=%d)\n", scenario, __LINE__, #cond, \
                   (unsigned long)nowMs, (unsigned long)loadChannelsDrivenMask(), messagesSent); \
        } \
    } while (0)

#define BIT(channel)    (1UL << (channel))

static void begin(const char *name, uint32_t startMs)
{
    scenario = name;
    printf("%s\n", name);

    nowMs = startMs;
    testPortHc.ODR = 0xFFFFFFFFUL;      // garbage, loadChannelsInit() has to clear it
    testPortMc.ODR = 0xFFFFFFFFUL;
    testPortLc.ODR = 0xFFFFFFFFUL;
    canDown = false;
    loadChannelsInit();

    // A fresh VCU as well
    sendAttempts = 0;
    messagesSent = 0;
    vcuMotorControllersStatus = false;
    vcuNotifiedOn = 0;
    vcuNotifiedOff = 0;
}

// The periodic caller: lvMeasure.c calls loadChannelsService() every 20 ms
static void runService(uint32_t ms)
{
    for (uint32_t t = 0U; t < ms; t += 20U)
    {
        nowMs += 20U;
        loadChannelsService();
    }
}

// Start-up hold released and the first status message out, the way every scenario after boot starts
static void releaseHold(void)
{
    loadChannelsSetCutoff(false);
    runService(40U);
}

static int countDriven(void)
{
    uint32_t mask = loadChannelsDrivenMask();
    int count = 0;
    for (int i = 0; i < NUM_PDU_CHANNELS; i++)
    {
        if ((mask & BIT(i)) != 0U)
        {
            count++;
        }
    }
    return count;
}

int main(void)
{
    /*---------------------------------------------------------------------------------------------------------*/
    begin("1. After init every pin is low and the start-up hold keeps requested loads off", 0U);
    CHECK(loadChannelsDrivenMask() == 0U && loadChannelsGetCutoff());
    CHECK((testPortHc.ODR & 0x7FU) == 0U && (testPortMc.ODR & 0xFFU) == 0U && (testPortLc.ODR & 0xFFU) == 0U);
    loadChannelSet(VCU_Channel, true);
    loadChannelSet(BMU_Channel, true);
    loadChannelSet(Brake_Light_Channel, true);
    runService(1000U);
    CHECK(loadChannelsDrivenMask() == 0U);
    CHECK(loadChannelIsRequested(VCU_Channel) && !loadChannelIsDriven(VCU_Channel));
    CHECK(!loadChannelIsAllowed(VCU_Channel));
    CHECK(StatusPowerVCU == StatusPowerVCU_CHANNEL_OFF && StatusPowerBrakeLight == StatusPowerVCU_CHANNEL_OFF);
    CHECK(messagesSent == 1);       // the first status after boot, nothing since

    /*---------------------------------------------------------------------------------------------------------*/
    begin("2. Hold released with seven loads asked for: they come on one per service call", 100U);
    loadChannelSet(VCU_Channel, true);
    loadChannelSet(BMU_Channel, true);
    loadChannelSet(Transponder_Channel, true);
    loadChannelSet(Motec_Channel, true);
    loadChannelSet(DCDC_Fans_Channel, true);
    loadChannelSet(Lap_Beacon_Channel, true);
    loadChannelSet(Radio_Channel, true);
    CHECK(countDriven() == 0);
    loadChannelsSetCutoff(false);
    CHECK(countDriven() == 0);                                  // nothing comes on outside the service
    CHECK(loadChannelIsAllowed(VCU_Channel) && loadChannelIsAllowed(BMU_Channel));
    for (int expected = 1; expected <= 7; expected++)
    {
        nowMs += 20U;
        loadChannelsService();
        CHECK(countDriven() == expected);
    }
    runService(200U);
    CHECK(countDriven() == 7);
    CHECK(loadChannelsDrivenMask() == (BIT(VCU_Channel) | BIT(BMU_Channel) | BIT(Transponder_Channel) |
                                       BIT(Motec_Channel) | BIT(DCDC_Fans_Channel) | BIT(Lap_Beacon_Channel) |
                                       BIT(Radio_Channel)));
    CHECK(StatusPowerVCU == StatusPowerVCU_CHANNEL_ON && StatusPowerBMU == StatusPowerVCU_CHANNEL_ON);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("3. On waits for the service, off is immediate", 5000U);
    releaseHold();
    loadChannelSet(Pump_1_Channel, true);
    loadChannelSet(Pump_2_Channel, true);
    CHECK(countDriven() == 0 && loadChannelIsAllowed(Pump_1_Channel));
    runService(20U);
    CHECK(loadChannelIsDriven(Pump_1_Channel) && !loadChannelIsDriven(Pump_2_Channel));
    runService(20U);
    CHECK(loadChannelIsDriven(Pump_2_Channel));
    loadChannelSet(Pump_1_Channel, false);
    loadChannelSet(Pump_2_Channel, false);
    CHECK(countDriven() == 0);

    begin("3b. The brake light never waits", 0U);
    releaseHold();
    loadChannelSet(Pump_1_Channel, true);
    loadChannelSet(Brake_Light_Channel, true);
    CHECK(!loadChannelIsDriven(Pump_1_Channel) && loadChannelIsDriven(Brake_Light_Channel));
    loadChannelSet(Brake_Light_Channel, false);
    CHECK(!loadChannelIsDriven(Brake_Light_Channel));

    /*---------------------------------------------------------------------------------------------------------*/
    begin("4. Tripped load: held off and reported as tripped, commanding it off re-arms it", 0U);
    releaseHold();
    loadChannelSet(Radiator_Channel_1, true);
    runService(40U);
    CHECK(loadChannelIsDriven(Radiator_Channel_1) && StatusPowerRadiator1 == StatusPowerVCU_CHANNEL_ON);
    loadChannelSetInhibit(Radiator_Channel_1, LOAD_INHIBIT_TRIPPED, true);
    CHECK(!loadChannelIsDriven(Radiator_Channel_1) && loadChannelIsRequested(Radiator_Channel_1));
    CHECK(!loadChannelIsAllowed(Radiator_Channel_1));
    runService(40U);
    CHECK(StatusPowerRadiator1 == StatusPowerVCU_CHANNEL_OFF_FUSE_BLOWN);
    loadChannelSet(Radiator_Channel_1, true);                   // asking again does not override the protection
    runService(100U);
    CHECK(!loadChannelIsDriven(Radiator_Channel_1));
    loadChannelSetInhibit(Radiator_Channel_1, LOAD_INHIBIT_TRIPPED, false);     // the protection's own retry
    runService(40U);
    CHECK(loadChannelIsDriven(Radiator_Channel_1) && StatusPowerRadiator1 == StatusPowerVCU_CHANNEL_ON);
    loadChannelSetInhibit(Radiator_Channel_1, LOAD_INHIBIT_TRIPPED | LOAD_INHIBIT_OVERCURRENT, true);
    loadChannelSet(Radiator_Channel_1, false);                  // off clears both lockouts
    CHECK(loadChannelGetInhibits(Radiator_Channel_1) == 0U);
    runService(40U);
    CHECK(StatusPowerRadiator1 == StatusPowerVCU_CHANNEL_OFF);
    loadChannelSet(Radiator_Channel_1, true);
    runService(40U);
    CHECK(loadChannelIsDriven(Radiator_Channel_1));

    begin("4b. Off does not clear the 'not allowed' lock or a power cycle in progress", 0U);
    releaseHold();
    loadChannelSetInhibit(ACC_Fans_Channel_1, LOAD_INHIBIT_NOT_ALLOWED, true);
    loadChannelSet(ACC_Fans_Channel_1, true);
    loadChannelSet(ACC_Fans_Channel_1, false);
    loadChannelSet(ACC_Fans_Channel_1, true);
    runService(100U);
    CHECK(!loadChannelIsDriven(ACC_Fans_Channel_1));
    CHECK(loadChannelGetInhibits(ACC_Fans_Channel_1) == LOAD_INHIBIT_NOT_ALLOWED);
    CHECK(StatusPowerAccFan1 == StatusPowerVCU_CHANNEL_OFF);    // not a trip

    /*---------------------------------------------------------------------------------------------------------*/
    begin("5. Load shedding: fans and spares first, radiators next, pumps last, boards never", 0U);
    releaseHold();
    for (int i = 0; i < NUM_PDU_CHANNELS; i++)
    {
        loadChannelSet((PDU_Channels_t)i, true);
    }
    runService(1000U);
    CHECK(countDriven() == NUM_PDU_CHANNELS);
    loadChannelsSetShedLevel(1U);
    {
        uint32_t stage1 = BIT(ACC_Fans_Channel_1) | BIT(ACC_Fans_Channel_2) | BIT(ACC_Fans_Channel_3) |
                          BIT(Spare_MC6_Channel) | BIT(Spare_MC7_Channel) | BIT(Spare_MC8_Channel) |
                          BIT(Spare_LC5_Channel) | BIT(Spare_LC6_Channel) | BIT(Spare_LC7_Channel) |
                          BIT(Spare_LC8_Channel);
        uint32_t stage2 = BIT(Radiator_Channel_1) | BIT(Radiator_Channel_2);
        uint32_t stage3 = BIT(Pump_1_Channel) | BIT(Pump_2_Channel);
        uint32_t all = BIT(NUM_PDU_CHANNELS) - 1UL;
        uint32_t never = BIT(VCU_Channel) | BIT(BMU_Channel) | BIT(INV_Channel) | BIT(Motec_Channel) |
                         BIT(Brake_Light_Channel) | BIT(Transponder_Channel) | BIT(Lap_Beacon_Channel) |
                         BIT(Radio_Channel) | BIT(DCDC_Fans_Channel);

        CHECK((stage1 | stage2 | stage3 | never) == all);       // every load is in exactly one group
        CHECK(loadChannelsDrivenMask() == (all & ~stage1));     // off at once, no spacing for switching off
        CHECK(!loadChannelIsAllowed(ACC_Fans_Channel_1) && loadChannelIsAllowed(Pump_1_Channel));
        loadChannelsSetShedLevel(2U);
        CHECK(loadChannelsDrivenMask() == (all & ~(stage1 | stage2)));
        loadChannelsSetShedLevel(3U);
        CHECK(loadChannelsDrivenMask() == never);
        loadChannelsSetShedLevel(200U);                         // clamped
        CHECK(loadChannelsGetShedLevel() == LOAD_SHED_MAX_LEVEL && loadChannelsDrivenMask() == never);
        runService(40U);
        CHECK(StatusPowerCoolingPump1 == StatusPowerVCU_CHANNEL_OFF && StatusPowerVCU == StatusPowerVCU_CHANNEL_ON);

        loadChannelsSetShedLevel(2U);                           // pumps come back, one per service
        runService(20U);
        CHECK(loadChannelsDrivenMask() == (never | BIT(Pump_1_Channel)));
        runService(20U);
        CHECK(loadChannelsDrivenMask() == (never | stage3));
        loadChannelsSetShedLevel(0U);
        runService(400U);
        CHECK(loadChannelsDrivenMask() == all);
    }

    /*---------------------------------------------------------------------------------------------------------*/
    begin("6. Battery cut-off: everything off at once, boards and brake light too, all back when released", 0U);
    releaseHold();
    loadChannelSet(VCU_Channel, true);
    loadChannelSet(BMU_Channel, true);
    loadChannelSet(Pump_1_Channel, true);
    loadChannelSet(Brake_Light_Channel, true);
    runService(200U);
    CHECK(countDriven() == 4);
    loadChannelsSetCutoff(true);
    CHECK(countDriven() == 0);
    loadChannelSet(Brake_Light_Channel, false);
    loadChannelSet(Brake_Light_Channel, true);                  // not even the brake light gets through
    CHECK(countDriven() == 0);
    runService(40U);
    CHECK(StatusPowerVCU == StatusPowerVCU_CHANNEL_OFF);
    loadChannelsSetCutoff(false);
    runService(200U);
    CHECK(countDriven() == 4);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("7. Status goes out on every change with the inverter on, and the VCU only reacts to the inverter", 0U);
    releaseHold();
    loadChannelSet(VCU_Channel, true);
    loadChannelSet(BMU_Channel, true);
    runService(100U);
    {
        int before = messagesSent;

        loadChannelSet(INV_Channel, true);
        runService(20U);
        CHECK(loadChannelIsDriven(INV_Channel));
        CHECK(messagesSent == before + 1 && lastSentInverter == StatusPowerVCU_CHANNEL_ON);
        CHECK(vcuMotorControllersStatus && vcuNotifiedOn == 1 && vcuNotifiedOff == 0);

        // A lap's worth of everything else changing
        for (int lap = 0; lap < 50; lap++)
        {
            loadChannelSet(Brake_Light_Channel, (lap % 2) == 0);
            loadChannelSet(Pump_1_Channel, (lap % 3) == 0);
            loadChannelSet(Radiator_Channel_1, (lap % 5) == 0);
            loadChannelsSetShedLevel((uint8_t)(lap % 4));
            loadChannelSetInhibit(Pump_2_Channel, LOAD_INHIBIT_TRIPPED, (lap % 7) == 0);
            runService(100U);
        }
        CHECK(messagesSent >= before + 50);
        CHECK(vcuMotorControllersStatus && vcuNotifiedOn == 1 && vcuNotifiedOff == 0);

        loadChannelsSetShedLevel(0U);
        runService(100U);
        before = messagesSent;
        runService(10000U);
        CHECK(messagesSent == before);                          // on change only, never periodic

        loadChannelSet(INV_Channel, false);
        CHECK(!loadChannelIsDriven(INV_Channel));
        runService(20U);
        CHECK(messagesSent == before + 1 && lastSentInverter == StatusPowerVCU_CHANNEL_OFF);
        CHECK(!vcuMotorControllersStatus && vcuNotifiedOn == 1 && vcuNotifiedOff == 1);
    }

    begin("7b. With the inverter off every change is sent as well", 0U);
    releaseHold();
    {
        int before = messagesSent;

        loadChannelSet(Brake_Light_Channel, true);
        runService(20U);
        CHECK(messagesSent == before + 1 && lastSentBrake == StatusPowerVCU_CHANNEL_ON);
        loadChannelSet(Brake_Light_Channel, false);
        runService(20U);
        CHECK(messagesSent == before + 2 && lastSentBrake == StatusPowerVCU_CHANNEL_OFF);
        runService(5000U);
        CHECK(messagesSent == before + 2);                      // on change only, never periodic
        CHECK(!vcuMotorControllersStatus && vcuNotifiedOn == 0 && vcuNotifiedOff == 0);
    }

    /*---------------------------------------------------------------------------------------------------------*/
    begin("8. Inverter fault reset (50 ms power cycle): pin really goes low, nothing is sent, still reported on", 0U);
    releaseHold();
    loadChannelSet(INV_Channel, true);
    runService(100U);
    {
        int before = messagesSent;

        loadChannelSetInhibit(INV_Channel, LOAD_INHIBIT_CYCLING, true);
        CHECK(!loadChannelIsDriven(INV_Channel) && loadChannelIsAllowed(INV_Channel));
        runService(60U);
        CHECK(!loadChannelIsDriven(INV_Channel) && StatusPowerInverter == StatusPowerVCU_CHANNEL_ON);
        loadChannelSetInhibit(INV_Channel, LOAD_INHIBIT_CYCLING, false);
        runService(40U);
        CHECK(loadChannelIsDriven(INV_Channel));
        CHECK(messagesSent == before && vcuMotorControllersStatus && vcuNotifiedOff == 0);
    }

    begin("8b. Inverter switch trips while driving: one 'off' message, one 'on' when the retry brings it back", 0U);
    releaseHold();
    loadChannelSet(INV_Channel, true);
    runService(100U);
    {
        int before = messagesSent;

        loadChannelSetInhibit(INV_Channel, LOAD_INHIBIT_TRIPPED, true);
        runService(1000U);
        CHECK(messagesSent == before + 1 && lastSentInverter == StatusPowerVCU_CHANNEL_OFF_FUSE_BLOWN);
        CHECK(!vcuMotorControllersStatus && vcuNotifiedOff == 1);
        loadChannelSetInhibit(INV_Channel, LOAD_INHIBIT_TRIPPED, false);
        runService(1000U);
        CHECK(messagesSent == before + 2 && lastSentInverter == StatusPowerVCU_CHANNEL_ON);
        CHECK(vcuMotorControllersStatus && vcuNotifiedOn == 2);
    }

    begin("8c. Battery cut-off with the inverter on: one 'off' message", 0U);
    releaseHold();
    loadChannelSet(INV_Channel, true);
    runService(100U);
    {
        int before = messagesSent;

        loadChannelsSetCutoff(true);
        runService(1000U);
        CHECK(messagesSent == before + 1 && lastSentInverter == StatusPowerVCU_CHANNEL_OFF);
        CHECK(!vcuMotorControllersStatus && vcuNotifiedOff == 1);
    }

    /*---------------------------------------------------------------------------------------------------------*/
    begin("9. CAN refuses the 'inverter on' message: retried every 120 ms, sent once when the bus is back", 0U);
    releaseHold();
    {
        int before = messagesSent;

        canDown = true;
        loadChannelSet(INV_Channel, true);
        sendAttempts = 0;
        runService(1000U);
        CHECK(messagesSent == before && !vcuMotorControllersStatus);
        CHECK(!loadChannelsInverterOnSent());                   // controlStateMachine.c turns the inverter off on this
        CHECK(sendAttempts >= 5 && sendAttempts <= 10);
        canDown = false;
        runService(200U);
        CHECK(messagesSent == before + 1 && vcuMotorControllersStatus && vcuNotifiedOn == 1);
        CHECK(loadChannelsInverterOnSent());
        runService(5000U);
        CHECK(messagesSent == before + 1);
    }

    begin("9b. 'Inverter on' never got out and the inverter is off again: the VCU is not told anything wrong", 0U);
    releaseHold();
    canDown = true;
    loadChannelSet(INV_Channel, true);
    runService(100U);
    loadChannelSet(INV_Channel, false);
    canDown = false;
    runService(1000U);
    CHECK(!vcuMotorControllersStatus && vcuNotifiedOn == 0 && vcuNotifiedOff == 0);
    CHECK(!loadChannelsInverterOnSent());

    begin("9c. 'Inverter off' refused: it is retried until it is out, however long that takes", 0U);
    releaseHold();
    loadChannelSet(INV_Channel, true);
    runService(100U);
    canDown = true;
    loadChannelSet(INV_Channel, false);
    runService(30000U);
    CHECK(vcuMotorControllersStatus);                           // still waiting to be told
    CHECK(!loadChannelsInverterOnSent());                       // cleared by turning it off, not by the message
    canDown = false;
    runService(200U);
    CHECK(!vcuMotorControllersStatus && vcuNotifiedOn == 1 && vcuNotifiedOff == 1);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("10. Channel numbers that do not exist are ignored", 0U);
    releaseHold();
    pinWrites = 0;
    loadChannelSet(NUM_PDU_CHANNELS, true);
    loadChannelSet((PDU_Channels_t)-1, true);
    loadChannelSet((PDU_Channels_t)1000, true);
    loadChannelSetInhibit(NUM_PDU_CHANNELS, LOAD_INHIBIT_TRIPPED, true);
    CHECK(pinWrites == 0 && loadChannelsDrivenMask() == 0U);
    CHECK(!loadChannelIsRequested(NUM_PDU_CHANNELS) && !loadChannelIsDriven(NUM_PDU_CHANNELS));
    CHECK(!loadChannelIsAllowed(NUM_PDU_CHANNELS));
    CHECK(loadChannelGetInhibits(NUM_PDU_CHANNELS) == 0U);

    printf("\n%d checks, %d failed\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}
