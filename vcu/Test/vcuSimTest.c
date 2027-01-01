/*
 * PC test of the whole VCU firmware against a simulated PDU, BMU and inverter. Not part of the firmware build.
 *
 * Needs gcc, and a "make vcu" first for the generated CAN code. From the repo root:
 *     sh vcu/Test/run.sh           Every scenario, then the random drives
 *     sh vcu/Test/run.sh 3         Only scenario 3, with the VCU's debug output
 *     sh vcu/Test/run.sh random 7  Only the random drive with seed 7, with the VCU's debug output
 *
 * All of vcu/Src and the shared code run unchanged, every task with its real priority, on a simulated board
 * (simRtos.c). The scenarios press the dash buttons, move the pedals and make the other boards act up, then check what the
 * inverter is told and when
 */
#include "simStubs.h"

#include "brakeAndThrottle.h"
#include "bsp.h"
#include "drive_by_wire.h"

/*********************************************************************************************************************/
/*---------------------------------------------------The car---------------------------------------------------------*/
/*********************************************************************************************************************/

// CAN IDs and signals as in common/Data/2024CAR.dbc
#define ID_BMU_DTC              0x0000FF01U
#define ID_VCU_DTC              0x0000FF02U
#define ID_PDU_DTC              0x0000FF03U
#define ID_VCU_BUTTONS          0x04011007U
#define ID_INVERTER_REQUEST     0x04040302U
#define ID_BMU_HEARTBEAT        0x0404FF01U
#define ID_VCU_HEARTBEAT        0x0404FF02U
#define ID_PDU_HEARTBEAT        0x0404FF03U
#define ID_PDU_CHANNEL_STATUS   0x04060203U
#define ID_VCU_EM_STATE         0x04060702U
#define ID_BMU_HV_STATE         0x0425FF01U
#define ID_BMU_STATUS           0x08041001U
#define ID_BMU_PRECHARGE        0x08D4FF01U
#define ID_INV_MOTOR            0x0CFFA501U
#define ID_INV_CURRENT          0x0CFFA601U
#define ID_INV_VOLTAGE          0x0CFFA701U
#define ID_INV_STATES           0x0CFFAA01U
#define ID_INV_COMMAND          0x0CFFC001U

// Codes from common/Data/DTC.csv
#define DTC_CONTACTORS_OPENING  7
#define DTC_EM_REFUSED          16
#define DTC_PDU_ERROR           22
#define DTC_BMU_ERROR           24
#define DTC_BRAKE_SENSOR        27
#define DTC_THROTTLE            30
#define DTC_WATCHDOG_RESET      35
#define DTC_BMU_SILENT          37
#define DTC_PDU_SILENT          38
#define DTC_SENSOR_SUPPLY       110
#define DTC_OUTPUT_FAULT        111

#define INVERTER_BOOT_MS        800
#define INVERTER_TIMEOUT_MS     999     // Commands lost for this long, our EEPROM setting (333 x 3 ms)
#define PRECHARGE_MS            2500
#define DISCHARGE_MS            1500
#define PDU_REPLY_MS            5
#define PDU_FATAL_WAIT_MS       1000    // The PDU ignores requests this long after a fatal DTC, then turns the inverter off
#define CONTACTOR_WAIT_MS       50      // The BMU gives the current this long to stop, then opens the contactors anyway
#define VCU_REACTION_MS         10

typedef enum { BMU_HV_OFF = 2, BMU_HV_ON = 3, BMU_PRECHARGE = 4, BMU_DISCHARGE = 5, BMU_FATAL = 7 } BmuState_t;

static uint32_t now;    // ms

static struct {
    // Set by the scenarios
    bool nobodyThere;           // Only the VCU is on the bus
    bool pduStuck;              // Doesn't act on inverter requests
    bool bmuStuck;              // Doesn't act on fatal DTCs
    bool bmuDeaf;               // Doesn't act on the HV button
    bool inverterStuck;         // Never releases its lockout
    int motorRpm;

    // PDU
    bool inverterPowered;
    int requestedPower;         // -1 none, 0 off, 1 on
    uint32_t requestTick;
    uint32_t pduFatalTick;      // 0 if none

    // Inverter
    uint32_t inverterOnTick;
    bool lockout;
    bool enabled;
    float torque;               // Nm
    uint32_t lastCommandTick;

    // BMU
    BmuState_t bmu;
    uint32_t bmuTick;           // Since when it is in this state
    bool contactorsClosed;
    bool contactorsOpening;
    bool currentMeasured;       // Its current sensor sends every 10 ms
    bool dischargedMsg;         // HV_Power_State Off still to be sent once discharged

    // What happened
    uint32_t lastTorqueTick;    // The last ms with torque
    uint32_t emOnTick;          // When the VCU last said that EM is on
    float worstOpening;         // Highest torque with which the contactors were opened. They can arc and weld
    int enableCommands;
    int inverterStarts;
    int hvToggles;
    int buttonMessages;
    int vcuHeartbeats;
    int buzzerMs;
    bool emOn;                  // VCU_EM_State
    int dtcCount[256];
    int dtcData[256];
    int fatals;
    int lastFatal;              // Its code
} car = { .requestedPower = -1, .lockout = true, .bmu = BMU_HV_OFF };

static void sendDtc(uint32_t id, int code, int severity)
{
    simSendToVcu(id, 6, (uint64_t)code | (uint64_t)severity << 8);
}

static void bmuGoTo(BmuState_t state)
{
    car.bmu = state;
    car.bmuTick = now;
}

static void bmuOpenContactors(BmuState_t nextState)
{
    sendDtc(ID_BMU_DTC, DTC_CONTACTORS_OPENING, 4);
    car.contactorsOpening = true;
    car.dischargedMsg = true;
    bmuGoTo(nextState);
}

// A fatal DTC reached the PDU and BMU
static void fatalOnBus(void)
{
    if (car.pduFatalTick == 0) car.pduFatalTick = now;
    if (car.bmu != BMU_FATAL && !car.bmuStuck) {
        if (car.contactorsClosed) bmuOpenContactors(BMU_FATAL);
        else bmuGoTo(BMU_FATAL);
        simSendToVcu(ID_BMU_HV_STATE, 1, 0);    // It doesn't wait for the discharge then
        car.dischargedMsg = false;
    }
}

static void pduError(void)
{
    sendDtc(ID_PDU_DTC, DTC_PDU_ERROR, 1);
    fatalOnBus();
}

static void bmuTick(void)
{
    const uint32_t inState = now - car.bmuTick;

    if (now % 10 == 0) car.currentMeasured = car.enabled && car.torque != 0;
    if (car.contactorsOpening && (!car.currentMeasured || inState >= CONTACTOR_WAIT_MS)) {
        // Not the VCU's fault if they open right away, because the last current reading is from just before the torque
        const bool vcuKnew = inState >= VCU_REACTION_MS;
        if (vcuKnew && car.enabled && fabsf(car.torque) > car.worstOpening) car.worstOpening = fabsf(car.torque);
        car.contactorsOpening = false;
        car.contactorsClosed = false;
    }
    if (car.bmu == BMU_PRECHARGE) {
        if (inState % (PRECHARGE_MS / 5) == 0 && inState < PRECHARGE_MS) {
            simSendToVcu(ID_BMU_PRECHARGE, 8, inState / (PRECHARGE_MS / 5));
        }
        if (inState >= PRECHARGE_MS) {
            car.contactorsClosed = true;
            simSendToVcu(ID_BMU_PRECHARGE, 8, 5);
            simSendToVcu(ID_BMU_HV_STATE, 1, 1);
            bmuGoTo(BMU_HV_ON);
        }
    } else if (car.bmu == BMU_DISCHARGE && inState >= DISCHARGE_MS) {
        if (car.dischargedMsg) simSendToVcu(ID_BMU_HV_STATE, 1, 0);
        bmuGoTo(BMU_HV_OFF);
    }
    if (now % 1000 == 0) simSendToVcu(ID_BMU_HEARTBEAT, 1, 0);
    if (now % 100 == 50) simSendToVcu(ID_BMU_STATUS, 8, (uint64_t)car.bmu << 52);
}

// It only knows a toggle
static void bmuHvButton(void)
{
    car.hvToggles++;
    if (car.bmu == BMU_HV_OFF) bmuGoTo(BMU_PRECHARGE);
    else if (car.bmu == BMU_PRECHARGE) bmuOpenContactors(BMU_HV_OFF);   // Without a message that HV is off, it never was on
    else if (car.bmu == BMU_HV_ON) bmuOpenContactors(BMU_DISCHARGE);
}

static void setInverterPower(bool on)
{
    if (on == car.inverterPowered) return;  // The PDU only answers when something changes
    car.inverterPowered = on;
    car.inverterOnTick = now;
    car.inverterStarts += on;
    car.lockout = true;
    car.enabled = false;
    car.torque = 0;
    simSendToVcu(ID_PDU_CHANNEL_STATUS, 7, (uint64_t)(on ? 2 : 1) << 40);
}

// The PDU does this to clear an inverter fault, and doesn't tell anyone
static void powerCycleInverter(void)
{
    car.inverterOnTick = now;
    car.lockout = true;
    car.enabled = false;
    car.torque = 0;
}

static void pduTick(void)
{
    if (car.pduFatalTick != 0) {
        car.requestedPower = -1;
        if (now - car.pduFatalTick >= PDU_FATAL_WAIT_MS) setInverterPower(false);
    } else if (car.requestedPower >= 0 && now - car.requestTick >= PDU_REPLY_MS) {
        if (!car.pduStuck) setInverterPower(car.requestedPower == 1);
        car.requestedPower = -1;
    }
    if (now % 1000 == 10) simSendToVcu(ID_PDU_HEARTBEAT, 1, 0);
}

static bool inverterRunning(void)
{
    return car.inverterPowered && now - car.inverterOnTick >= INVERTER_BOOT_MS;
}

static void inverterTick(void)
{
    if (!inverterRunning()) {
        car.lastCommandTick = now;
        return;
    }
    if (now - car.lastCommandTick > INVERTER_TIMEOUT_MS) {
        car.enabled = false;
        car.lockout = true;
        car.torque = 0;
    }
    if (car.enabled && fabsf(car.torque) > 0.5f) car.lastTorqueTick = now;

    if (now % 20 == 0) {
        simSendToVcu(ID_INV_STATES, 8, (car.enabled ? 6U : 4U) | (uint64_t)car.enabled << 48 | (uint64_t)car.lockout << 55);
        simSendToVcu(ID_INV_MOTOR, 8, (uint64_t)(uint16_t)car.motorRpm << 16);
        simSendToVcu(ID_INV_VOLTAGE, 8, car.contactorsClosed ? 4000 : 0);
        simSendToVcu(ID_INV_CURRENT, 8, 0);
    }
}

// The inverter does what the last command said until the next one, or until its time-out
static void inverterCommand(uint64_t data)
{
    const bool enable = (data >> 40) & 1;

    car.enableCommands += enable;
    if (!inverterRunning()) return;
    car.lastCommandTick = now;
    if (!enable) {
        car.enabled = false;
        car.torque = 0;
        if (!car.inverterStuck) car.lockout = false;
    } else if (!car.lockout) {
        car.enabled = true;
        car.torque = (int16_t)(data & 0xFFFF) * 0.1f;
    }
}

static void checkAlways(void);

void simNodesTick(void)
{
    now++;
    if (HAL_GPIO_ReadPin(&(GPIO_TypeDef){ BUZZER_EN_GPIO_Port->ODR, 0 }, BUZZER_EN_Pin) == GPIO_PIN_SET) car.buzzerMs++;
    if (!car.nobodyThere) {
        bmuTick();
        pduTick();
        inverterTick();
    }
    checkAlways();
}

void simNodesReceive(const SimFrame_t *frame)
{
    switch (frame->id) {
        case ID_INV_COMMAND:
            inverterCommand(frame->data);
            break;
        case ID_INVERTER_REQUEST:
            car.requestedPower = frame->data & 1;
            car.requestTick = now;
            break;
        case ID_VCU_BUTTONS:
            car.buttonMessages++;
            if ((frame->data & 2) && !car.bmuDeaf) bmuHvButton();
            break;
        case ID_VCU_EM_STATE:
            car.emOn = frame->data & 1;
            if (car.emOn) car.emOnTick = now;
            break;
        case ID_VCU_HEARTBEAT:
            car.vcuHeartbeats++;
            break;
        case ID_VCU_DTC: {
            const int code = frame->data & 0xFF;
            car.dtcCount[code]++;
            car.dtcData[code] = (int)(frame->data >> 16);
            if (((frame->data >> 8) & 0xFF) == 1) {
                car.fatals++;
                car.lastFatal = code;
                fatalOnBus();
            }
            break;
        }
        default:
            break;
    }
}

/*********************************************************************************************************************/
/*--------------------------------------------------The driver-------------------------------------------------------*/
/*********************************************************************************************************************/

static int checks, failures;

#define CHECK(condition) check((condition), #condition, __LINE__)
static void check(bool ok, const char *what, int line)
{
    checks++;
    if (!ok) {
        failures++;
        printf("    FAILED at %lu ms, line %d: %s\n", (unsigned long)now, line, what);
    }
}

#define OUTPUT(name)            ((name##_GPIO_Port->ODR & name##_Pin) != 0)
#define SET_INPUT(name, high)   (name##_GPIO_Port->IDR = (uint16_t)((high) ? name##_GPIO_Port->IDR | name##_Pin \
                                                                           : name##_GPIO_Port->IDR & ~name##_Pin))
#define HOLD(button)            SET_INPUT(BTN_##button##_SNS, false)
#define RELEASE(button)         SET_INPUT(BTN_##button##_SNS, true)
#define PRESS(button)           do { HOLD(button); simRun(100); RELEASE(button); simRun(60); } while (0)

static uint32_t state(void)
{
    return fsmGetState(&VCUFsmHandle);
}

// In percent. The raw values were measured on the car, see THROTT_A_LOW etc. in brakeAndThrottle.h
static void setPedals(float throttle, float brake)
{
    simAdc[THROTTLE_A_INDEX] = (uint32_t)(2120 - 17.40f * throttle);
    simAdc[THROTTLE_B_INDEX] = (uint32_t)(2030 + 17.35f * throttle);
    simAdc[BRAKE_POS_INDEX] = (uint32_t)(204 - 0.29f * brake);
    simAdc[BRAKE_PRES_INDEX] = (uint32_t)(425 + 12.95f * brake);
}

static void drive(float throttle, float brake, uint32_t ms)
{
    setPedals(throttle, brake);
    simRun(ms);
}

// Types a debug command
static void command(const char *text)
{
    extern uint8_t uartDMA_rxBuffer;
    extern void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart);
    for (const char *c = text; ; c++) {
        uartDMA_rxBuffer = (*c != '\0') ? (uint8_t)*c : '\n';
        HAL_UART_RxCpltCallback(&DEBUG_UART_HANDLE);
        if (*c == '\0') break;
    }
    simRun(100);
}

static void sensorsOk(void)
{
    setPedals(0, 0);
    simAdc[STEERING_INDEX] = 900;
    for (int i = SNS_MON_1_INDEX; i <= SNS_MON_5_INDEX; i++) simAdc[i] = SNS_MON_NOMINAL;
    simAdc[GLV_VOLTAGE_INDEX] = 2459;
}

static void powerUp(void)
{
    sensorsOk();
    simStart();
    simRun(1000);
    command("calSet 380 2120 2030 3765");
}

static void hvOn(void)
{
    PRESS(HV);
    simRun(PRECHARGE_MS + 600);
    CHECK(car.bmu == BMU_HV_ON);
    CHECK(state() == STATE_HV_Enable);
}

static void emOn(void)
{
    drive(0, 40, 1000);
    PRESS(EM);
    simRun(INVERTER_BOOT_MS + 300);
    CHECK(state() == STATE_EM_Enable);
    CHECK(car.emOn);
    drive(0, 0, 200);
    CHECK(car.torque == 0);
}

static void driveFlatOut(void)
{
    powerUp();
    hvOn();
    emOn();
    drive(100, 0, 500);
    CHECK(car.torque > 195);
}

// Whether the car was stopped as it should: no torque later than limitMs after startTick, or as the contactors opened
#define CHECK_STOPPED(startTick, limitMs) checkStopped(startTick, limitMs, __LINE__)
static void checkStopped(uint32_t startTick, uint32_t limitMs, int line)
{
    simRun(2500);
    const uint32_t torqueMs = (car.lastTorqueTick > startTick) ? car.lastTorqueTick - startTick : 0;
    printf("    torque went on for %lu ms", (unsigned long)torqueMs);
    if (car.worstOpening > 0) printf(", and the contactors opened under %.0f Nm", car.worstOpening);
    printf("\n");
    check(torqueMs <= limitMs, "the torque stopped in time", line);
    check(car.worstOpening == 0, "the contactors opened without torque", line);
    check(!car.enabled, "the inverter is disabled", line);
    check(state() != STATE_EM_Enable, "the VCU left EM", line);
    check(simDeathReason == NULL, "the VCU still runs", line);
}

#define BUTTON_LIMIT_MS     65      // The buttons are debounced for 50 ms
#define MESSAGE_LIMIT_MS    10
#define SENSOR_LIMIT_MS     100     // T.4.2.5, T.4.3.3

/*********************************************************************************************************************/
/*---------------------------------------------------Scenarios-------------------------------------------------------*/
/*********************************************************************************************************************/

static void normalDrive(void)
{
    powerUp();
    CHECK(state() == STATE_HV_Disable);
    CHECK(!OUTPUT(BTN_HV_EN) && !OUTPUT(BTN_EM_EN));
    hvOn();
    CHECK(OUTPUT(BTN_HV_EN) && !OUTPUT(BTN_EM_EN));
    CHECK(car.enableCommands == 0);

    for (int i = 0; i < 2; i++) {
        car.buzzerMs = 0;
        emOn();
        simRun(3000);
        CHECK(OUTPUT(BTN_HV_EN) && OUTPUT(BTN_EM_EN));
        CHECK(car.buzzerMs >= 1000 && car.buzzerMs <= 3000);    // EV.10.7.2
        drive(4, 0, 300);
        CHECK(car.torque == 0);
        drive(50, 0, 300);
        CHECK(fabsf(car.torque - 200 * (50 - 5) / 95.0f) < 2);
        drive(100, 0, 300);
        CHECK(fabsf(car.torque - 200) < 1);
        drive(0, 60, 300);
        CHECK(car.torque == 0);

        PRESS(EM);
        simRun(1000);
        CHECK(state() == STATE_HV_Enable);
        CHECK(!car.inverterPowered && !car.emOn);
        CHECK(OUTPUT(BTN_HV_EN) && !OUTPUT(BTN_EM_EN));
    }

    PRESS(HV);
    simRun(DISCHARGE_MS + 600);
    CHECK(state() == STATE_HV_Disable);
    CHECK(car.bmu == BMU_HV_OFF && !car.contactorsClosed);
    CHECK(!OUTPUT(BTN_HV_EN) && !OUTPUT(BTN_EM_EN));
    CHECK(car.hvToggles == 2);
    CHECK(car.fatals == 0);
}

static void emButtonFlatOut(void)
{
    driveFlatOut();
    const uint32_t start = now;
    PRESS(EM);
    CHECK_STOPPED(start, BUTTON_LIMIT_MS);
    CHECK(state() == STATE_HV_Enable && car.contactorsClosed);
}

static void emButtonPduStuck(void)
{
    driveFlatOut();
    car.pduStuck = true;
    const uint32_t start = now;
    PRESS(EM);
    CHECK_STOPPED(start, BUTTON_LIMIT_MS);
}

static void hvButtonFlatOut(void)
{
    driveFlatOut();
    const uint32_t start = now;
    PRESS(HV);
    CHECK_STOPPED(start, BUTTON_LIMIT_MS);
    CHECK(state() == STATE_HV_Disable && car.bmu == BMU_HV_OFF);
}

static void bmuOpensContactors(void)
{
    driveFlatOut();
    const uint32_t start = now;
    bmuOpenContactors(BMU_DISCHARGE);
    CHECK_STOPPED(start, MESSAGE_LIMIT_MS);
    CHECK(state() == STATE_HV_Disable);
}

static void bmuOpensContactorsPduStuck(void)
{
    driveFlatOut();
    car.pduStuck = true;
    const uint32_t start = now;
    bmuOpenContactors(BMU_DISCHARGE);
    CHECK_STOPPED(start, MESSAGE_LIMIT_MS);
}

static void pduFatalFlatOut(void)
{
    driveFlatOut();
    const uint32_t start = now;
    pduError();
    CHECK_STOPPED(start, MESSAGE_LIMIT_MS);
    CHECK(state() == STATE_Failure_Fatal);
    CHECK(!car.contactorsClosed && !car.inverterPowered);
}

static void hvButtonAfterFatal(void)
{
    powerUp();
    hvOn();
    car.bmuStuck = true;
    pduError();
    simRun(500);
    CHECK(state() == STATE_Failure_Fatal);

    // HV is still on, so the button has to turn it off. But not back on
    PRESS(HV);
    simRun(DISCHARGE_MS + 500);
    CHECK(!car.contactorsClosed);
    PRESS(HV);
    simRun(PRECHARGE_MS + 500);
    CHECK(!car.contactorsClosed);
    CHECK(car.hvToggles == 2);
    CHECK(state() == STATE_Failure_Fatal);
}

// For both ends an open wire can go to: a pot reads 0 without its pull-up (R318) and about 4000 with it
static void potUnplugged(void)
{
    driveFlatOut();
    for (int i = 0; i < 4; i++) {
        const int toggles = car.hvToggles;
        const uint32_t start = now;
        simAdc[(i & 1) ? THROTTLE_B_INDEX : THROTTLE_A_INDEX] = (i & 2) ? 4000 : 0;
        CHECK_STOPPED(start, SENSOR_LIMIT_MS);
        CHECK(state() == STATE_HV_Disable && car.bmu == BMU_HV_OFF);
        CHECK(car.hvToggles == toggles + 1);
        CHECK(car.dtcCount[DTC_THROTTLE] == i + 1);
        setPedals(0, 0);
        hvOn();
        emOn();
        drive(100, 0, 500);
        CHECK(car.torque > 195);
    }
    CHECK(car.fatals == 0);
}

static void potsDisagree(void)
{
    driveFlatOut();
    drive(50, 0, 300);
    simAdc[THROTTLE_B_INDEX] += 347;    // 20 %
    simRun(30);
    drive(50, 0, 1000);
    CHECK(car.torque > 90);             // Short enough to ride through
    CHECK(state() == STATE_EM_Enable);

    const uint32_t start = now;
    simAdc[THROTTLE_B_INDEX] += 347;
    CHECK_STOPPED(start, SENSOR_LIMIT_MS);
    CHECK(car.dtcData[DTC_THROTTLE] == THROTTLE_FAIL_POTS_DISAGREE);
}

static void potSupplyLost(void)
{
    driveFlatOut();
    const uint32_t start = now;
    simAdc[SNS_MON_1_INDEX] = 1300;     // 3.7 V
    CHECK_STOPPED(start, SENSOR_LIMIT_MS);
}

static void brakeSensorUnplugged(void)
{
    // Without a pull-up, shorted to 5 V, and with a pull-up while the BMU's input is on the same wire (4.67 V)
    static const uint32_t readings[] = { 0, 4095, 3826 };

    driveFlatOut();
    for (int i = 0; i < 3; i++) {
        const uint32_t start = now;
        simAdc[BRAKE_PRES_INDEX] = readings[i];
        CHECK_STOPPED(start, SENSOR_LIMIT_MS);
        CHECK(car.dtcCount[DTC_BRAKE_SENSOR] == i + 1);
        setPedals(0, 0);
        hvOn();
        emOn();
        drive(100, 0, 500);
    }
}

static void adcStops(void)
{
    driveFlatOut();
    const uint32_t start = now;
    simAdcStopped = true;
    CHECK_STOPPED(start, SENSOR_LIMIT_MS);
    CHECK(car.dtcData[DTC_THROTTLE] == THROTTLE_FAIL_ADC_STALE);
}

static void brakeWithThrottle(void)
{
    driveFlatOut();
    drive(60, 60, 200);
    CHECK(car.torque == 0);     // EV.4.7.2
    drive(60, 0, 500);
    CHECK(car.torque == 0);     // Not until the throttle is let go
    drive(3, 0, 200);
    drive(60, 0, 200);
    CHECK(car.torque > 100);
    CHECK(state() == STATE_EM_Enable);
}

static void emRefused(int reason)
{
    const int count = car.dtcCount[DTC_EM_REFUSED] + car.dtcCount[DTC_EM_REFUSED + 1];
    simRun(1000);
    PRESS(EM);
    simRun(INVERTER_BOOT_MS + 500);
    CHECK(car.dtcCount[DTC_EM_REFUSED] + car.dtcCount[DTC_EM_REFUSED + 1] == count + 1);
    CHECK(car.dtcData[DTC_EM_REFUSED] == reason);
    CHECK(state() != STATE_EM_Enable && !car.emOn);
    CHECK(car.inverterStarts == 0);
}

static void emRefusals(void)
{
    sensorsOk();
    simStart();
    simRun(1000);
    drive(0, 40, 100);
    PRESS(EM);
    CHECK(car.inverterStarts == 0 && !car.emOn);    // No HV
    hvOn();
    emRefused(EM_FAIL_NOT_CALIBRATED);
    command("calSet 380 2120 2030 3765");
    setPedals(0, 0);
    emRefused(EM_FAIL_LOW_BRAKE_PRESSURE);
    setPedals(20, 40);
    emRefused(EM_FAIL_THROTTLE_NOT_ZERO);
    setPedals(0, 40);
    simAdc[THROTTLE_A_INDEX] = 0;
    emRefused(EM_FAIL_THROTTLE_NOT_ZERO);
    setPedals(0, 40);
    simAdc[BRAKE_PRES_INDEX] = 0;
    emRefused(EM_FAIL_BPS_STATE);
    CHECK(state() == STATE_HV_Enable);
    CHECK(car.enableCommands == 0);
    CHECK(car.fatals == 0);
    emOn();
}

// EV.10.6.2: the brake has to be held as the car gets ready to drive, which is up to seconds after the button
static void brakeReleasedWhileStarting(void)
{
    powerUp();
    hvOn();
    drive(0, 40, 100);
    PRESS(EM);
    CHECK(car.inverterPowered);
    drive(50, 0, 2000);
    CHECK(state() == STATE_HV_Enable && !car.emOn);
    CHECK(car.enableCommands == 0);
    CHECK(!car.inverterPowered);
    CHECK(car.dtcData[DTC_EM_REFUSED] == EM_FAIL_LOW_BRAKE_PRESSURE);
    CHECK(car.buzzerMs == 0);
    emOn();
}

static void hvOffWhileStarting(void)
{
    powerUp();
    hvOn();
    drive(0, 40, 100);
    PRESS(EM);
    CHECK(car.inverterPowered);
    bmuOpenContactors(BMU_DISCHARGE);
    simRun(200);
    CHECK(!car.inverterPowered);        // Right away, not once the inverter has started
    simRun(DISCHARGE_MS + 1000);
    CHECK(state() == STATE_HV_Disable && !car.emOn);
    CHECK(car.enableCommands == 0);
    CHECK(car.fatals == 0);
    hvOn();
    emOn();
}

static void hvButtonWhileStarting(void)
{
    powerUp();
    hvOn();
    car.inverterStuck = true;           // Else it is done before the driver can change their mind
    drive(0, 40, 100);
    PRESS(EM);
    simRun(2000);
    CHECK(car.inverterPowered);
    PRESS(HV);
    simRun(200);
    CHECK(!car.inverterPowered && !car.contactorsClosed);
    simRun(DISCHARGE_MS + 1000);
    CHECK(state() == STATE_HV_Disable && car.bmu == BMU_HV_OFF);
    CHECK(car.dtcData[DTC_EM_REFUSED] == 9);    // EM_FAIL_STOPPED_WHILE_STARTING, older code doesn't have it
    CHECK(car.enableCommands == 0);
    car.inverterStuck = false;
    hvOn();
    emOn();
}

// The torque stays off until the driver has turned EM on again, also if HV never went off
static void hvButtonMissed(void)
{
    driveFlatOut();
    car.bmuDeaf = true;
    const uint32_t start = now;
    PRESS(HV);
    simRun(1000);
    CHECK(car.torque == 0 && car.lastTorqueTick - start <= BUTTON_LIMIT_MS);
    car.bmuDeaf = false;
    PRESS(HV);
    CHECK_STOPPED(start, BUTTON_LIMIT_MS);
    CHECK(state() == STATE_HV_Disable);
}

static void inverterStaysLocked(void)
{
    powerUp();
    hvOn();
    car.inverterStuck = true;
    drive(0, 40, 100);
    PRESS(EM);
    simRun(12000);
    CHECK(state() == STATE_HV_Enable && !car.emOn);
    CHECK(!car.inverterPowered);
    CHECK(car.dtcData[DTC_EM_REFUSED] == EM_FAIL_INVERTER_LOCKOUT);
    CHECK(car.fatals == 0);
    car.inverterStuck = false;
    emOn();
}

static void inverterRestartsWhileDriving(void)
{
    driveFlatOut();
    powerCycleInverter();
    simRun(4000);
    CHECK(car.torque == 0);             // The driver is still flat out, it must not jump back in
    CHECK(car.lastTorqueTick < now - 3000);
    drive(0, 0, 300);
    drive(100, 0, 300);
    CHECK(car.torque > 195);
    CHECK(state() == STATE_EM_Enable);
    CHECK(car.fatals == 0);
}

static void setCarDriving(void)
{
    sensorsOk();
    setPedals(100, 0);
    car.bmu = BMU_HV_ON;
    car.contactorsClosed = true;
    car.inverterPowered = true;
    car.inverterOnTick = now - 60000;
    car.lockout = false;
    car.enabled = true;
    car.torque = 200;
    car.currentMeasured = true;
}

// Only the VCU lost power for a moment
static void vcuRestartsWhileDriving(void)
{
    setCarDriving();
    simStart();
    simRun(1500);
    printf("    torque went on for %lu ms\n", (unsigned long)car.lastTorqueTick);
    CHECK(car.lastTorqueTick <= 50);
    CHECK(car.enableCommands == 0);
    CHECK(!car.inverterPowered);
    CHECK(state() == STATE_HV_Enable);  // From the BMU's state, it only sends HV_Power_State once
    command("calSet 380 2120 2030 3765");
    emOn();
    CHECK(car.fatals == 0);
}

static void watchdogResetWhileDriving(void)
{
    setCarDriving();
    simRcc.CSR = RCC_CSR_IWDGRSTF | RCC_CSR_PINRSTF;
    simStart();
    simRun(3000);
    printf("    torque went on for %lu ms\n", (unsigned long)car.lastTorqueTick);
    CHECK(simDeathReason == NULL);
    CHECK(car.lastTorqueTick <= 50);
    CHECK(car.worstOpening == 0);
    CHECK(car.dtcCount[DTC_WATCHDOG_RESET] == 1);
    CHECK(!car.contactorsClosed && !car.inverterPowered);
    CHECK(state() == STATE_Failure_Fatal);
    const int heartbeats = car.vcuHeartbeats;
    simRun(20000);
    CHECK(simDeathReason == NULL);
    CHECK(car.vcuHeartbeats >= heartbeats + 19);
    CHECK(car.enableCommands == 0);
}

static void buttonHeldAtPowerUp(void)
{
    HOLD(HV);
    powerUp();
    simRun(2000);
    CHECK(car.hvToggles == 0);
    RELEASE(HV);
    simRun(100);
    hvOn();
    CHECK(car.hvToggles == 1);
}

static void driveModes(void)
{
    driveFlatOut();
    drive(0, 0, 200);
    HOLD(TC);
    HOLD(REGEN);
    simRun(100);
    RELEASE(TC);
    RELEASE(REGEN);
    PRESS(ENDUR);
    CHECK(OUTPUT(BTN_TC_EN) && OUTPUT(BTN_REGEN_EN) && OUTPUT(BTN_ENDUR_EN));

    // EV.3.3.3: no regen when slow
    car.motorRpm = 3000;
    drive(0, 60, 300);
    CHECK(car.torque < -10 && car.torque >= -15);
    car.motorRpm = 100;
    simRun(200);
    CHECK(car.torque == 0);

    // The power limit
    car.motorRpm = 6000;
    drive(100, 0, 300);
    CHECK(fabsf(car.torque - 62000 / (6000 * 2 * 3.14159f / 60)) < 1);
    car.motorRpm = -50;                 // Rolling back on a hill
    simRun(300);
    CHECK(car.torque > 195);
    car.motorRpm = 0;

    // Every EM starts without the modes
    PRESS(EM);
    simRun(1000);
    CHECK(!OUTPUT(BTN_TC_EN) && !OUTPUT(BTN_REGEN_EN) && !OUTPUT(BTN_ENDUR_EN));
    PRESS(TC);
    CHECK(!OUTPUT(BTN_TC_EN));
    emOn();
    car.motorRpm = 3000;
    drive(0, 60, 300);
    CHECK(car.torque == 0);
    CHECK(car.fatals == 0);
}

static void stoppedPrecharge(void)
{
    powerUp();
    PRESS(HV);
    simRun(1000);
    PRESS(HV);
    simRun(DISCHARGE_MS + 1000);
    CHECK(car.bmu == BMU_HV_OFF && state() == STATE_HV_Disable);
    for (int i = 0; i < 20; i++) {
        simRun(100);
        CHECK(!OUTPUT(BTN_HV_EN));      // Blinks during a precharge
    }
    hvOn();
}

// If the BMU restarts it can send its state again
static void hvMessagesRepeated(void)
{
    powerUp();
    simSendToVcu(ID_BMU_HV_STATE, 1, 0);
    simRun(100);
    CHECK(state() == STATE_HV_Disable);
    hvOn();
    simSendToVcu(ID_BMU_HV_STATE, 1, 1);
    simRun(100);
    CHECK(state() == STATE_HV_Enable);
    emOn();
    simSendToVcu(ID_BMU_HV_STATE, 1, 1);
    drive(50, 0, 300);
    CHECK(state() == STATE_EM_Enable && car.torque > 90);
    CHECK(car.fatals == 0);
}

static void aloneOnTheBench(void)
{
    car.nobodyThere = true;
    sensorsOk();
    simStart();
    simRun(14500);
    CHECK(state() == STATE_HV_Disable);
    CHECK(car.fatals == 0);
    simRun(1000);
    CHECK(state() == STATE_Failure_Fatal);  // Both other boards are missing
    CHECK(car.dtcCount[DTC_BMU_SILENT] + car.dtcCount[DTC_PDU_SILENT] > 0);
    simRun(10000);
    CHECK(simDeathReason == NULL);
}

// Not even anyone to acknowledge its messages, so they never go out
static void nothingOnTheBus(void)
{
    car.nobodyThere = true;
    simCanDead = true;
    sensorsOk();
    simStart();
    simRun(14500);
    CHECK(simDeathReason == NULL);
    CHECK(state() == STATE_HV_Disable);
    simRun(10000);
    CHECK(simDeathReason == NULL);
}

static void canLostWhileDriving(void)
{
    driveFlatOut();
    const uint32_t start = now;
    simCanDead = true;
    simRun(3000);
    simCanDead = false;
    CHECK_STOPPED(start, INVERTER_TIMEOUT_MS + 10);     // Up to the inverter then
    CHECK(simDeathReason == NULL);
}

static void boardMonitor(void)
{
    powerUp();
    simRun(1000);
    CHECK(car.dtcCount[DTC_SENSOR_SUPPLY] == 0 && car.dtcCount[DTC_OUTPUT_FAULT] == 0);
    CHECK(!OUTPUT(LED_Y));

    simAdc[SNS_MON_5_INDEX] = 0;
    SET_INPUT(ST_WS_F, false);
    simRun(3000);
    CHECK(car.dtcCount[DTC_SENSOR_SUPPLY] == 1 && car.dtcData[DTC_SENSOR_SUPPLY] == 16);
    CHECK(car.dtcCount[DTC_OUTPUT_FAULT] == 1 && car.dtcData[DTC_OUTPUT_FAULT] == 16);
    CHECK(OUTPUT(LED_Y));

    sensorsOk();
    SET_INPUT(ST_WS_F, true);
    simRun(3000);
    CHECK(car.dtcCount[DTC_SENSOR_SUPPLY] == 2 && car.dtcData[DTC_SENSOR_SUPPLY] == 0);
    CHECK(car.dtcCount[DTC_OUTPUT_FAULT] == 2 && car.dtcData[DTC_OUTPUT_FAULT] == 0);
    CHECK(!OUTPUT(LED_Y));
}

static void debugCommands(void)
{
    static const char *const commands[] = {
        "help", "heap cur", "taskList", "stats", "heartbeatInfo", "version", "resetCause", "isUartOverCanEnabled",
        "getThrottle", "getThrottleAB", "getSteering", "getBrake", "adcInputs", "boardStatus", "vcuStatus", "state",
        "calShow", "invParamRead 20", "invParamWrite 20 0", "btn cooling", "btn tc", "btn nonsense", "nonsense",
        "maxTorque 300", "calThrottle pressed", "emToggle",
    };
    powerUp();
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        command(commands[i]);
        simRun(500);
        CHECK(simDeathReason == NULL);
    }
    CHECK(state() == STATE_HV_Disable);

    // Calibrating with the pedal
    command("calErase");
    command("calThrottle released");
    simRun(1000);
    drive(100, 0, 1000);
    command("calThrottle pressed");
    simRun(1000);
    setPedals(0, 0);
    hvOn();
    emOn();
    command("maxTorque 50");
    drive(100, 0, 500);
    CHECK(fabsf(car.torque - 50) < 1);
    command("vcuStatus");
    command("emToggle");
    CHECK(state() == STATE_HV_Enable && !car.enabled);
    CHECK(car.fatals == 0);
}

/*********************************************************************************************************************/
/*-------------------------------------------------Random drives-----------------------------------------------------*/
/*********************************************************************************************************************/

// What must hold at any time, whatever happens
static bool watching;

static void checkAlways(void)
{
    static uint32_t enabledOutsideEm, torqueWithoutHv, throttleReleased;
    if (!watching) return;

    const bool torque = car.enabled && fabsf(car.torque) > 0.5f;
    enabledOutsideEm = (car.enabled && state() != STATE_EM_Enable) ? enabledOutsideEm + 1 : 0;
    torqueWithoutHv = (torque && !car.contactorsClosed) ? torqueWithoutHv + 1 : 0;
    throttleReleased = (simAdc[THROTTLE_A_INDEX] >= 2090 && simAdc[THROTTLE_B_INDEX] <= 2060) ? throttleReleased + 1 : 0;

    if (simCanDead) return;     // The inverter keeps going then, until its time-out
    if (enabledOutsideEm == 20) check(false, "the inverter is only enabled in EM", __LINE__);
    if (torqueWithoutHv == 20) check(false, "no torque with the contactors open", __LINE__);
    if (throttleReleased > 100 && torque && car.torque > 0) {
        check(false, "no torque without the throttle", __LINE__);
        watching = false;
    }
    if (car.worstOpening > 0) {
        check(false, "the contactors open without torque", __LINE__);
        watching = false;
    }
}

static int randomUpTo(int max) { return rand() % (max + 1); }
static bool chance(int percent) { return rand() % 100 < percent; }

static void randomDrive(unsigned int seed)
{
    int emCount = 0;
    bool pduFailed = false;
    srand(seed);
    simRandomOrder = true;
    powerUp();
    watching = true;

    while (now < 60000 && simDeathReason == NULL) {
        const uint32_t start = now;
        switch (randomUpTo(19)) {
            case 0: case 1: case 2:         // A driver who wants to go
                if (!car.contactorsClosed) { drive(0, 0, 100); PRESS(HV); simRun(PRECHARGE_MS + (uint32_t)randomUpTo(500)); }
                break;
            case 3: case 4: case 5: case 6:
                if (state() != STATE_EM_Enable) { drive(0, 40, 200); PRESS(EM); simRun(INVERTER_BOOT_MS + (uint32_t)randomUpTo(500)); }
                break;
            case 7: PRESS(HV); break;
            case 8: PRESS(EM); break;
            case 9: PRESS(TC); PRESS(ENDUR); break;
            case 10: PRESS(REGEN); break;
            case 11: PRESS(COOLING); break;
            case 12: car.motorRpm = randomUpTo(6000) - 100; break;
            case 13:                        // A short sensor glitch
                simAdc[randomUpTo(10)] = chance(50) ? 0 : 4095;
                simRun((uint32_t)randomUpTo(30));
                sensorsOk();
                break;
            case 14: powerCycleInverter(); break;
            case 15: if (car.contactorsClosed && car.bmu == BMU_HV_ON) bmuOpenContactors(BMU_DISCHARGE); break;
            case 16: car.pduStuck = chance(20); break;
            case 17:
                if (chance(20)) {
                    simCanDead = true;
                    simRun((uint32_t)randomUpTo(chance(50) ? 30 : 2000));
                    simCanDead = false;
                }
                break;
            case 18: if (chance(5)) { pduError(); pduFailed = true; } break;
            case 19: car.motorRpm = 0; break;
        }
        emCount += state() == STATE_EM_Enable;
        drive(chance(50) ? 100 : (float)randomUpTo(100), chance(70) ? 0 : (float)randomUpTo(100), (uint32_t)randomUpTo(400));
        if (car.emOnTick > start) CHECK(simAdc[BRAKE_PRES_INDEX] > 0);
        if (state() == STATE_Failure_Fatal && !chance(80)) break;
    }
    simRun(3000);
    CHECK(simDeathReason == NULL);
    CHECK(car.fatals == 0 || pduFailed);
    printf("    %lu s, in EM %d times, %d fatal DTCs", (unsigned long)(now / 1000), emCount, car.fatals);
    printf(car.fatals > 0 ? ", the last one %d\n" : "\n", car.lastFatal);
}

/*********************************************************************************************************************/

static const struct {
    const char *name;
    void (*run)(void);
} scenarios[] = {
    { "Start, drive and stop, twice", normalDrive },
    { "EM button at full throttle", emButtonFlatOut },
    { "EM button at full throttle, the PDU doesn't turn the inverter off", emButtonPduStuck },
    { "HV button at full throttle", hvButtonFlatOut },
    { "The BMU opens the contactors at full throttle", bmuOpensContactors },
    { "The same, and the PDU doesn't turn the inverter off", bmuOpensContactorsPduStuck },
    { "Fatal DTC from the PDU at full throttle", pduFatalFlatOut },
    { "HV button after a fatal fault", hvButtonAfterFatal },
    { "Throttle pot unplugged while driving", potUnplugged },
    { "Throttle pots disagree while driving", potsDisagree },
    { "Throttle pot supply lost while driving", potSupplyLost },
    { "Brake pressure sensor unplugged while driving", brakeSensorUnplugged },
    { "ADC stops while driving", adcStops },
    { "Brake and throttle at the same time", brakeWithThrottle },
    { "Everything that EM is refused for", emRefusals },
    { "Brake released while the inverter starts", brakeReleasedWhileStarting },
    { "HV off while the inverter starts", hvOffWhileStarting },
    { "HV button while the inverter starts", hvButtonWhileStarting },
    { "HV button at full throttle, the BMU misses it", hvButtonMissed },
    { "Inverter stays locked out", inverterStaysLocked },
    { "Inverter restarts while driving", inverterRestartsWhileDriving },
    { "VCU loses power for a moment while driving", vcuRestartsWhileDriving },
    { "Watchdog resets the VCU while driving", watchdogResetWhileDriving },
    { "HV button held at power up", buttonHeldAtPowerUp },
    { "TC, regen, endurance and the power limit", driveModes },
    { "Precharge stopped with the HV button", stoppedPrecharge },
    { "HV state sent again", hvMessagesRepeated },
    { "Only the VCU on the bus", aloneOnTheBench },
    { "Nothing else on the bus", nothingOnTheBus },
    { "CAN lost while driving, and back", canLostWhileDriving },
    { "Sensor supplies and fused outputs", boardMonitor },
    { "Debug commands and calibration", debugCommands },
};
#define NUM_SCENARIOS ((int)(sizeof(scenarios) / sizeof(scenarios[0])))
#define NUM_RANDOM_DRIVES 40

// The firmware can only start once per process, so every scenario gets its own
static int runAll(const char *program)
{
    char line[600];
    int failed = 0;
    for (int i = 1; i <= NUM_SCENARIOS + NUM_RANDOM_DRIVES; i++) {
        const bool random = i > NUM_SCENARIOS;
        snprintf(line, sizeof(line), "\"%s\" %s%d quiet", program, random ? "random " : "", random ? i - NUM_SCENARIOS : i);
        fflush(stdout);
        failed += system(line) != 0;
    }
    printf("%d scenarios and %d random drives, %d failed\n", NUM_SCENARIOS, NUM_RANDOM_DRIVES, failed);
    return failed != 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) return runAll(argv[0]);

    const bool random = strcmp(argv[1], "random") == 0;
    const int number = atoi(argv[random && argc > 2 ? 2 : 1]);
    simVerbose = strcmp(argv[argc - 1], "quiet") != 0;
    if (random) {
        printf("Random drive %d\n", number);
        randomDrive((unsigned int)number);
    } else if (number >= 1 && number <= NUM_SCENARIOS) {
        printf("%d. %s\n", number, scenarios[number - 1].name);
        scenarios[number - 1].run();
    } else {
        printf("Scenarios are 1 to %d\n", NUM_SCENARIOS);
        return 1;
    }
    printf("    %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
