/**
 *******************************************************************************
 * @file    brakeAndThrottle.c
 * @author	Richard
 * @date    Dec 2024
 * @brief   Obtain readings for brake pressure, brake position, steering and 
 *          throttle position
 *
 ******************************************************************************
 */

#include "brakeAndThrottle.h"
#include "debug.h"
#include "FreeRTOS.h"
#include "queue.h"
#include "watchdog.h"
#include "motorController.h"
#include "vcu_F7_can.h"
#include "vcu_F7_dtc.h"
#include "drive_by_wire.h"
#include "state_machine.h"
#include "canReceive.h"
#include "wheelConstants.h"
#include "mathUtils.h"
#include "calibration.h"

/*********************************************************************************************************************/
/*-------------------------------------------------Global variables--------------------------------------------------*/
/*********************************************************************************************************************/


bool appsBrakePedalPlausibilityCheckFail(float throttle);

extern xQueueHandle CAN_Priority2_Queue;

uint32_t brakeThrottleSteeringADCVals[NUM_ADC_CHANNELS] = {0};
static float throttlePercentReading = 0.0f;

// When the last full ADC scan landed in brakeThrottleSteeringADCVals, see isAdcDataFresh
static volatile TickType_t lastAdcScanTick = 0;

/*
 * Pedal readings with median filter. Only InvCommandTask adds samples
 */
typedef struct {
    float samples[NUM_MEDIAN_FILTER_SAMPLES];
    size_t index;
    volatile float value;
} MedianFilter_t;

static MedianFilter_t throttleAFilter = {0};
static MedianFilter_t throttleBFilter = {0};
static MedianFilter_t brakePosFilter = {0};
static MedianFilter_t brakePresFilter = {0};

// A fault that only counts once it has been there for a while
typedef struct {
    bool present;
    TickType_t startTick;
} FaultTimer_t;

static FaultTimer_t potsDisagree = {0};
static FaultTimer_t potSupplyFault = {0};
static FaultTimer_t brakeSensorFault = {0};
static FaultTimer_t commandSendFault = {0};

// Disable commands still to send in consecutive loops
static uint32_t disableBurstLeft = INVERTER_DISABLE_BURST;

// An FSM event that must be sent at most once. Only retried if it never made it into the FSM queue
typedef struct {
    bool sent;
    bool tried;
    TickType_t lastTryTick;
} OneShotFsmEvent_t;

// Set on the first pedal sensor or torque request failure in EM Enable, cleared when the VCU leaves EM Enable.
// While set, the inverter is kept disabled and HV off is requested once
static bool invCommandFaultLatched = false;

// Set when the inverter stops responding or locks itself out in EM Enable. It is kept disabled until it is back and the
// driver has let off the throttle, so torque can't jump back in. Not a fault: the PDU power cycles the inverter to clear
// its faults
static bool inverterQuiet = false;

// HV off request for invCommandFaultLatched. It goes out as the HV toggle (same as the dash button), so it must reach
// the BMU once, and only while HV is on: a toggle arriving after the BMU has discharged would start a precharge
static OneShotFsmEvent_t hvOffRequest = {0};

// Brake fault event for checkBrakeImplausibility. EM_Fault goes fatal on the first one, so repeats only fill queues
static bool brakeFaultLatched = false;
static uint32_t brakeFaultEvent = 0;
static OneShotFsmEvent_t brakeFaultRequest = {0};

_Static_assert(THROTT_A_MIN_VALID >= THROTT_RAIL_MARGIN && THROTT_A_MAX_VALID <= ADC_MAX_COUNT - THROTT_RAIL_MARGIN,
               "Throttle A valid range must stay clear of the ADC rails, or an open/shorted pot would read as valid");
_Static_assert(THROTT_B_MIN_VALID >= THROTT_RAIL_MARGIN && THROTT_B_MAX_VALID <= ADC_MAX_COUNT - THROTT_RAIL_MARGIN,
               "Throttle B valid range must stay clear of the ADC rails, or an open/shorted pot would read as valid");
_Static_assert(THROTT_A_ZERO_SIDE_DEADZONE >= THROTT_ZERO_SIDE_SOLO_DEADZONE
               && THROTT_B_ZERO_SIDE_DEADZONE >= THROTT_ZERO_SIDE_SOLO_DEADZONE,
               "The zero side deadzone includes the solo band, so it can't be smaller");

/*********************************************************************************************************************/
/*-----------------------------------------------------Helpers-------------------------------------------------------*/
/*********************************************************************************************************************/

/*
 * Sends an FSM event at most once. The queue send never waits (a full FSM queue used to hold this task past its
 * watchdog), but a failed send prints, and a print waits if the print queue is full.
 * Call every loop while the fault holds: if the queue was full the event never went in, so it is retried, but no
 * more often than FSM_EVENT_RETRY_MS. resetFsmEventOnce re-arms it
 */
static void sendFsmEventOnce(OneShotFsmEvent_t *req, uint32_t event)
{
    if (req->sent) {
        return;
    }

    TickType_t now = xTaskGetTickCount();
    if (req->tried && (now - req->lastTryTick) < pdMS_TO_TICKS(FSM_EVENT_RETRY_MS)) {
        return;
    }

    req->tried = true;
    req->lastTryTick = now;
    if (fsmSendEventUrgent(&VCUFsmHandle, event, FSM_EVENT_SEND_TIMEOUT_MS) == HAL_OK) {
        req->sent = true;
    }
}

static void resetFsmEventOnce(OneShotFsmEvent_t *req)
{
    req->sent = false;
    req->tried = false;
    req->lastTryTick = 0;
}

// Called from the DMA interrupt each time all NUM_ADC_CHANNELS readings have been written
void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc == &ADC_HANDLE) {
        lastAdcScanTick = xTaskGetTickCountFromISR();
    }
}

/*
 * If the ADC or its DMA stops (e.g. an overrun), the last pedal readings stay in memory and still look valid.
 * @ret False if no ADC scan has finished in the last ADC_STALE_TIMEOUT_MS
 */
bool isAdcDataFresh(void)
{
    // Read before the current tick: a scan landing in between would otherwise make the age wrap to a huge number
    TickType_t lastScan = lastAdcScanTick;
    return (xTaskGetTickCount() - lastScan) <= pdMS_TO_TICKS(ADC_STALE_TIMEOUT_MS);
}

HAL_StatusTypeDef startADCConversions()
{
    // If these differ, the circular DMA wraps mid-scan and readings land in the wrong slots
    if (ADC_HANDLE.Init.NbrOfConversion != NUM_ADC_CHANNELS)
    {
        ERROR_PRINT("ADC converts %lu channels but ADC_Indices_t has %d\n",
                    (uint32_t)ADC_HANDLE.Init.NbrOfConversion, NUM_ADC_CHANNELS);
        Error_Handler();
        return HAL_ERROR;
    }
    // Give the first scan time to arrive before the readings count as stale
    lastAdcScanTick = xTaskGetTickCount();
    if (HAL_ADC_Start_DMA(&ADC_HANDLE, brakeThrottleSteeringADCVals, NUM_ADC_CHANNELS) != HAL_OK)
    {
        ERROR_PRINT("Failed to start ADC DMA conversions\n");
        Error_Handler();
        return HAL_ERROR;
    }
    if (HAL_TIM_Base_Start(&ADC_TIM_HANDLE) != HAL_OK) {
      ERROR_PRINT("Failed to start brake and throttle adc timer\n");
      Error_Handler();
      return HAL_ERROR;
    }

    return HAL_OK;
}

static void updateFilter(MedianFilter_t *filter, uint32_t raw)
{
    filter->samples[filter->index] = (float)raw;
    filter->index = (filter->index + 1) % NUM_MEDIAN_FILTER_SAMPLES;
    filter->value = get_median(filter->samples, NUM_MEDIAN_FILTER_SAMPLES);
}

static void samplePedals(void)
{
    updateFilter(&throttleAFilter, ADC_12_BIT_2_12_BIT(brakeThrottleSteeringADCVals[THROTTLE_A_INDEX]));
    updateFilter(&throttleBFilter, ADC_12_BIT_2_12_BIT(brakeThrottleSteeringADCVals[THROTTLE_B_INDEX]));
    updateFilter(&brakePosFilter, brakeThrottleSteeringADCVals[BRAKE_POS_INDEX]);
    updateFilter(&brakePresFilter, brakeThrottleSteeringADCVals[BRAKE_PRES_INDEX]);

    ThrottleAReading = throttleAFilter.value;
    ThrottleBReading = throttleBFilter.value;
    BrakeReading = brakeThrottleSteeringADCVals[BRAKE_POS_INDEX];
    if (uxQueueSpacesAvailable(CAN_Priority2_Queue) > 0) {
        sendCAN_VCU_ADCReadings();
    }
}

static float getBrakePosFiltered()
{
    return brakePosFilter.value;
}

static float getBrakePresFiltered()
{
    return brakePresFilter.value;
}

static bool faultPersists(FaultTimer_t *timer, bool fault, uint32_t persistMs)
{
    const TickType_t now = xTaskGetTickCount();

    if (!fault) {
        timer->present = false;
        return false;
    }
    if (!timer->present) {
        timer->present = true;
        timer->startTick = now;
    }
    return now - timer->startTick >= pdMS_TO_TICKS(persistMs);
}

/*
 * Board regulates 5 V for each sensor on its own and reads it back
 */
bool isSensorSupplyOk(ADC_Indices_t snsMonIndex)
{
    const uint32_t raw = brakeThrottleSteeringADCVals[snsMonIndex];
    return raw >= SNS_MON_NOMINAL - SNS_MON_TOLERANCE && raw <= SNS_MON_NOMINAL + SNS_MON_TOLERANCE;
}

float getSensorSupplyVoltage(ADC_Indices_t snsMonIndex)
{
    return brakeThrottleSteeringADCVals[snsMonIndex] / ADC_MAX_VALUE * VCU_ADC_VREF_V * SNS_MON_DIVIDER_SCALE;
}

// GLV as it reaches this board
float getGlvVoltage(void)
{
    return brakeThrottleSteeringADCVals[GLV_VOLTAGE_INDEX] / ADC_MAX_VALUE * VCU_ADC_VREF_V * GLV_DIVIDER_SCALE;
}

static bool isBrakePositionRawInRange(float brakePos)
{
    return brakePos >= BRAKE_POS_LOW && brakePos <= BRAKE_POS_HIGH;
}

static float getBrakePotentiometerPercentFromRaw(float brakePos)
{
    return map_range_float(brakePos, BRAKE_POS_LOW, BRAKE_POS_HIGH, PERCENT_MIN, PERCENT_MAX);
}

float getBrakePotentiometerPercent()
{
    return PERCENT_MAX - getBrakePotentiometerPercentFromRaw(getBrakePosFiltered());
}

static bool brakePositionAndPressureAgree(float posPercent, float presPercent)
{
    float diff = posPercent - presPercent;
    if (diff < 0) {
        diff = -diff;
    }
    return diff <= BRAKE_POSITION_PRESSURE_TOLERANCE_PERCENT;
}

float getBrakePositionPercent()
{
    __unused float posPercent = getBrakePotentiometerPercent();
    __unused float presPercent = getBrakePressurePercent();

#if BRAKE_PERCENT_USE_PRESSURE
    return presPercent;
#elif BRAKE_PERCENT_USE_POSITION
    return posPercent;
#elif BRAKE_PERCENT_USE_COMBINED
    if (brakePositionAndPressureAgree(posPercent, presPercent)) {
        return (posPercent + presPercent) / BRAKE_SENSOR_COUNT;
    }

    return max(posPercent, presPercent);
#endif
}

bool is_throttle1_in_range(uint32_t throttle) {
  return throttle >= calibration.throttleALow - THROTT_A_FULL_SIDE_DEADZONE
    && throttle <= calibration.throttleAHigh + THROTT_A_ZERO_SIDE_DEADZONE;
}

bool is_throttle2_in_range(uint32_t throttle) {
  return throttle >= calibration.throttleBLow - THROTT_B_ZERO_SIDE_DEADZONE
    && throttle <= calibration.throttleBHigh + THROTT_B_FULL_SIDE_DEADZONE;
}

float calculate_throttle_percent1(uint16_t tps_value)
{
    // Throttle A is inverted
    return PERCENT_MAX - map_range_float((float)tps_value, calibration.throttleALow, calibration.throttleAHigh,
      PERCENT_MIN, PERCENT_MAX);
}

float calculate_throttle_percent2(uint16_t tps_value)
{
    return map_range_float((float)tps_value, calibration.throttleBLow, calibration.throttleBHigh,
      PERCENT_MIN, PERCENT_MAX);
}

/*
 * Both pots within their valid range. More than THROTT_ZERO_SIDE_SOLO_DEADZONE past its 0% end, a pot is only valid
 * while the other pot reads ~0% too: a pull-back moves both past zero, a fault (ground shift, droop, slipped pot)
 * moves them apart
 * @ret THROTTLE_FAIL_NONE if both are valid
 */
static ThrottleFailure_t checkThrottleRange(float thA, float thB)
{
    if (!is_throttle1_in_range(thA)) {
        return THROTTLE_FAIL_POT_A_RANGE;
    }
    if (!is_throttle2_in_range(thB)) {
        return THROTTLE_FAIL_POT_B_RANGE;
    }

    // A is inverted, so past its 0% end is above throttleAHigh
    if (thA > calibration.throttleAHigh + THROTT_ZERO_SIDE_SOLO_DEADZONE
        && calculate_throttle_percent2(thB) > THROTT_PULLBACK_OTHER_POT_MAX_PERCENT) {
        return THROTTLE_FAIL_POTS_DISAGREE;
    }

    if (thB < calibration.throttleBLow - THROTT_ZERO_SIDE_SOLO_DEADZONE
        && calculate_throttle_percent1(thA) > THROTT_PULLBACK_OTHER_POT_MAX_PERCENT) {
        return THROTTLE_FAIL_POTS_DISAGREE;
    }

    return THROTTLE_FAIL_NONE;
}

bool is_tps_within_tolerance(float throttle1_percent, float throttle2_percent)
{
    if (throttle1_percent == throttle2_percent
        || ((throttle1_percent > throttle2_percent) && ((throttle1_percent - throttle2_percent) < TPS_TOLERANCE_PERCENT))
        || ((throttle2_percent > throttle1_percent) && ((throttle2_percent - throttle1_percent) < TPS_TOLERANCE_PERCENT)))
    {
        return true;
    } else {
        return false;
    }
}


float getThrottleAFiltered(){
    return throttleAFilter.value;
}

float getThrottleBFiltered()
{
    return throttleBFilter.value;
}

// Read both throttle pots as percents
// @ret THROTTLE_FAIL_NONE, or why the readings can't be used (the ADC has stopped or a pot is out of range)
static ThrottleFailure_t getThrottlePercents(float *throttle1_percent, float *throttle2_percent)
{
    float thA = getThrottleAFiltered();
    float thB = getThrottleBFiltered();

    if (!isAdcDataFresh()) {
        ERROR_PRINT("Throttle readings are stale, no ADC scan in %d ms\n", ADC_STALE_TIMEOUT_MS);
        return THROTTLE_FAIL_ADC_STALE;
    }

    // Read both TPS sensors
    ThrottleFailure_t failure = checkThrottleRange(thA, thB);
    if (failure == THROTTLE_FAIL_NONE)
    {
        (*throttle1_percent) = calculate_throttle_percent1(thA);
        (*throttle2_percent) = calculate_throttle_percent2(thB);
    } else {
      ERROR_PRINT("Throttle pot out of range: (A: %lu, B: %lu)\n", (uint32_t)thA, (uint32_t)thB);
    }

    return failure;
}

static bool arePotSuppliesOk(void)
{
    return isSensorSupplyOk(SNS_MON_1_INDEX) && isSensorSupplyOk(SNS_MON_2_INDEX);
}

// Get the throttle position as a percent
// @ret THROTTLE_FAIL_NONE, or why it can't be used (throttleOut is then 0)
ThrottleFailure_t getThrottlePositionPercent(float *throttleOut)
{
    float throttle1_percent, throttle2_percent;
    (*throttleOut) = 0;

    ThrottleFailure_t failure = getThrottlePercents(&throttle1_percent, &throttle2_percent);
    if (failure != THROTTLE_FAIL_NONE) {
        return failure;
    }

    if (!arePotSuppliesOk()) {
        ERROR_PRINT("Throttle pot 5V supply out of range: (A: %lu, B: %lu)\n",
                    brakeThrottleSteeringADCVals[SNS_MON_1_INDEX], brakeThrottleSteeringADCVals[SNS_MON_2_INDEX]);
        return THROTTLE_FAIL_POT_SUPPLY;
    }

    // Check if two throttle pots agree
    if(!is_tps_within_tolerance(throttle1_percent, throttle2_percent))
    {
        ERROR_PRINT("implausible pedal! difference: %f %%\r\n", throttle1_percent - throttle2_percent);
        return THROTTLE_FAIL_POTS_DISAGREE;
    }

    (*throttleOut) = (throttle1_percent + throttle2_percent) / TPS_SENSOR_COUNT;
    return THROTTLE_FAIL_NONE;
}

/*
 * Checks brake position range, then cross-checks brake position % against brake pressure %.
 * If the pedal says brakes are engaged but pressure isn't building,
 * the hydraulic system is likely failed — sends EV_Brake_Pressure_Fault.
 * The first fault is latched until the VCU leaves EM Enable, so it prints and sends its event once (EM_Fault goes
 * fatal on that event, repeats would only fill the FSM and print queues).
 * Returns true if implausibility detected.
 */
__unused static bool checkBrakeImplausibility()
{
    if (brakeFaultLatched) {
        // Already reported. Only retries if the event never made it into the FSM queue
        sendFsmEventOnce(&brakeFaultRequest, brakeFaultEvent);
        return true;
    }

    float brakePos = getBrakePosFiltered();
    if (!isBrakePositionRawInRange(brakePos)) {
        brakeFaultLatched = true;
        brakeFaultEvent = EV_Brake_Position_Fault;
        // Send before printing, so a full print queue can't delay it
        sendFsmEventOnce(&brakeFaultRequest, brakeFaultEvent);
        ERROR_PRINT("Brake position out of range: %.1f [%.1f, %.1f]\n",
                    brakePos, (float)BRAKE_POS_LOW, (float)BRAKE_POS_HIGH);
        return true;
    }

    // Pot is inverted (pressing lowers it), same as getBrakePotentiometerPercent
    float posPercent = PERCENT_MAX - getBrakePotentiometerPercentFromRaw(brakePos);
    float presPercent = getBrakePressurePercent();
    if (brakePositionAndPressureAgree(posPercent, presPercent)) {
        return false;
    }

    brakeFaultLatched = true;
    brakeFaultEvent = EV_Brake_Pressure_Fault;
    sendFsmEventOnce(&brakeFaultRequest, brakeFaultEvent);
    ERROR_PRINT("Brake implausibility: pos=%.1f%% pres=%.1f%%, tolerance=%.1f%%\n",
                posPercent, presPercent, BRAKE_POSITION_PRESSURE_TOLERANCE_PERCENT);
    return true;
}

/*
 * This functions gets the current throttle value, performs the throttle and
 * brake plausibility checks, and returns the throttle value in throttle out
 * @return: true if throttle ok, false if not
 * failureOut is why, when this returns THROTTLE_FAULT
 *
 */
ThrottleStatus_t getNewThrottle(float *throttleOut, ThrottleFailure_t *failureOut)
{
    float throttle1_percent, throttle2_percent;
    float throttle = 0;
    (*throttleOut) = 0;

    (*failureOut) = getThrottlePercents(&throttle1_percent, &throttle2_percent);
    if ((*failureOut) != THROTTLE_FAIL_NONE) {
        return THROTTLE_FAULT;
    }

    if (faultPersists(&potSupplyFault, !arePotSuppliesOk(), SENSOR_FAULT_PERSIST_MS)) {
        ERROR_PRINT("Throttle pot 5V supply out of range for %d ms: (A: %lu, B: %lu)\n", SENSOR_FAULT_PERSIST_MS,
                    brakeThrottleSteeringADCVals[SNS_MON_1_INDEX], brakeThrottleSteeringADCVals[SNS_MON_2_INDEX]);
        (*failureOut) = THROTTLE_FAIL_POT_SUPPLY;
        return THROTTLE_FAULT;
    }

    const bool potsAgree = is_tps_within_tolerance(throttle1_percent, throttle2_percent);
    if (faultPersists(&potsDisagree, !potsAgree, TPS_IMPLAUSIBILITY_PERSIST_MS)) {
        ERROR_PRINT("implausible pedal for %d ms! difference: %f %%\r\n",
                    TPS_IMPLAUSIBILITY_PERSIST_MS, throttle1_percent - throttle2_percent);
        (*failureOut) = THROTTLE_FAIL_POTS_DISAGREE;
        return THROTTLE_FAULT;
    }

    if (potsAgree) {
        throttle = (throttle1_percent + throttle2_percent) / TPS_SENSOR_COUNT;
    } else {
        // T.4.2.5 only requires cutting power once the pots disagree for over 100 ms,
        // so ride through brief mismatches on fast pedal moves using the lower pot
        throttle = min(throttle1_percent, throttle2_percent);
    }

    if (appsBrakePedalPlausibilityCheckFail(throttle)) {
        (*throttleOut) = 0;
        return THROTTLE_DISABLED;
    }

    // If we get here, all checks have passed, so can safely output throttle
    (*throttleOut) = throttle;

    return THROTTLE_OK;
}

/* Public Functions */
bool isBrakePressed()
{
    if (getBrakePositionPercent() > MIN_BRAKE_PRESSED_VAL_PERCENT) {
        return true;
    } else {
        return false;
    }
}

bool appsBrakePedalPlausibilityCheckFail(float throttle)
{
    // Flag set if throttle and brake pressed at same time
    static bool throttleAndBrakePressedError = false;
    if (throttleAndBrakePressedError) {
        // Both throttle and brake were pressed, check if still the case
        if (throttle < TPS_WHILE_BRAKE_PRESSED_RESET_PERCENT) {
            throttleAndBrakePressedError = false;
            BrakeWhileThrottle = 0;
            sendDTC_WARNING_BrakeWhileThrottleError_Enabled();
        } else {
            return true;
        }
    } else if (getBrakePressurePercent() >= APPS_BRAKE_PLAUSIBILITY_THRESHOLD && throttle > TPS_MAX_WHILE_BRAKE_PRESSED_PERCENT) {
        throttleAndBrakePressedError = true;
        // Logged in VCU_Data so the latch can be lined up with pedals and inverter torque
        BrakeWhileThrottle = 1;
        sendDTC_WARNING_BrakeWhileThrottleError_Disabled();
        DEBUG_PRINT("Throttle disabled, brakePressed\n");
        return true;
    }

    return false;
}

bool throttleIsZero()
{
    float throttle;

    if (getThrottlePositionPercent(&throttle) != THROTTLE_FAIL_NONE) {
      return false;
    } else if (throttle < MAX_ZERO_THROTTLE_VAL_PERCENT) {
      return true;
    } else {
      return false;
    }
}

static float getBrakePressureSensorVoltage()
{
    float raw = getBrakePresFiltered();
    return raw / ADC_MAX_VALUE * BRAKE_PRESSURE_ADC_REF_V * BRAKE_PRESSURE_VOLTAGE_DIVIDER_SCALE;
}

static bool isBrakePressureVoltageValid(float v)
{
    return v >= BRAKE_PRESSURE_SENSOR_OPEN_CIRCUIT_V && v <= BRAKE_PRESSURE_SENSOR_SHORT_CIRCUIT_V;
}

static bool isBrakePressureSensorOk(void)
{
    return isSensorSupplyOk(SNS_MON_4_INDEX) && isBrakePressureVoltageValid(getBrakePressureSensorVoltage());
}

bool checkBPSState()
{
    if (!isAdcDataFresh()) {
        ERROR_PRINT("BPS Fault: readings are stale, no ADC scan in %d ms\n", ADC_STALE_TIMEOUT_MS);
        return false;
    }

    if (!isSensorSupplyOk(SNS_MON_4_INDEX)) {
        ERROR_PRINT("BPS Fault: 5V supply out of range (%.2fV)\n", getSensorSupplyVoltage(SNS_MON_4_INDEX));
        return false;
    }

    float v = getBrakePressureSensorVoltage();
    if (!isBrakePressureVoltageValid(v)) {
        ERROR_PRINT("BPS Fault: Sensor voltage out of bounds (%.2fV)\n", v);
        return false;
    }
    return true;
}

static float getBrakePressurePSI()
{
    float v = getBrakePressureSensorVoltage();
    return map_range_float(v,
                           BRAKE_PRESSURE_SENSOR_MIN_V,
                           BRAKE_PRESSURE_SENSOR_MAX_V,
                           BRAKE_PRESSURE_SENSOR_MIN_PSI,
                           BRAKE_PRESSURE_SENSOR_MAX_PSI);
}

int getBrakePressure() {
    return (int)getBrakePressurePSI();
}

float getBrakePressurePercent() {
    return map_range_float(getBrakePresFiltered(), BRAKE_PRES_LOW, BRAKE_PRES_HIGH, PERCENT_MIN, PERCENT_MAX);
}

// Full left turn angle: -100 degrees
// Full right turn angle: 100 degrees
int getSteeringAngle() {
    int raw_output = brakeThrottleSteeringADCVals[STEERING_INDEX];

    int unwrapped = raw_output;
    if (raw_output > STEERING_WRAP_THRESHOLD) {
        unwrapped = raw_output - STEERING_ADC_RANGE;
    }

    int angle = ((STEERING_UNWRAPPED_CENTER - unwrapped) * 100) / STEERING_HALF_TRAVEL;

    if (angle > 100){
        angle = 100;
    }
    if (angle < -100){
        angle = -100;
    }

    return angle;

}

HAL_StatusTypeDef brakeAndThrottleStart()
{
    // Not fatal if it fails: the car still boots so it can be calibrated, but EM_Enable refuses until it is
    calibrationLoad();

    if (startADCConversions() != HAL_OK)
    {
        ERROR_PRINT("Failed to start brake and throttle ADC conversions\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

HAL_StatusTypeDef pollThrottle(float *throttlePercentReading) {
    ThrottleFailure_t failure;
    ThrottleStatus_t rc = getNewThrottle(throttlePercentReading, &failure);

    if (rc == THROTTLE_FAULT) {
        sendDTC_WARNING_Throttle_Failure(failure);
        return HAL_ERROR;
    }

    return HAL_OK;
}

bool regenEnabled = false;
void toggleRegen(){
    regenEnabled = !regenEnabled;
}

bool isRegenEnabled() {
    return regenEnabled;
}

void disableRegen() {
    regenEnabled = false;
    REGEN_LED_OFF;
}

/*
 * Updates the pedal % for logging (MoTeC) only, no torque is commanded from it.
 * Same checks as getThrottlePositionPercent but silent, since printing every loop with a bad pedal
 * can block past the watchdog period
 */
static void updateThrottleReadingsForLogging(void)
{
    float thA = getThrottleAFiltered();
    float thB = getThrottleBFiltered();

    float throttleA = calculate_throttle_percent1(thA);
    float throttleB = calculate_throttle_percent2(thB);
    if (isAdcDataFresh()
        && checkThrottleRange(thA, thB) == THROTTLE_FAIL_NONE
        && is_tps_within_tolerance(throttleA, throttleB)) {
        throttlePercentReading = (throttleA + throttleB) / TPS_SENSOR_COUNT;
    } else {
        throttlePercentReading = 0;
    }
}

/*
 * Asks the BMU to turn HV off after a fault, at most once per EM Enable. Only while the BMU still reports HV on:
 * the request goes out as the HV toggle, and a toggle reaching a BMU that has already discharged would start a
 * precharge (sendHvOffAfterFault checks again when it forwards it). Call every loop while latched, it only retries if
 * the event never made it into the FSM queue
 */
static void requestHvOffOnce(void)
{
    if (!getHvEnableState()) {
        return;
    }
    sendFsmEventOnce(&hvOffRequest, EV_Inv_Fault_HV_Off);
}

/*
 * Latches a pedal sensor or torque request failure for the rest of this EM Enable: the inverter is kept disabled and HV
 * off is requested once. This task prints once for the fault, since printing every loop can block it past its watchdog
 */
static void latchInvCommandFault(const char *reason)
{
    invCommandFaultLatched = true;
    // Before this function's print, the fault's own print and DTC have already gone out
    requestHvOffOnce();
    ERROR_PRINT("ERROR: %s, holding 0 torque%s\n", reason,
                getHvEnableState() ? " and requesting HV off" : ", HV already off");
}

// @ret True while the inverter must be kept disabled because it stopped responding or is locked out, see inverterQuiet
static bool updateInverterQuiet(void)
{
    if (!isInverterResponding() || !isLockoutDisabled()) {
        if (!inverterQuiet) {
            inverterQuiet = true;
            sendDTC_WARNING_VCU_Inverter_Timeout();
            ERROR_PRINT("Inverter silent or locked out, holding 0 torque until it is back and throttle released\n");
        }
    } else if (inverterQuiet && throttlePercentReading < MAX_ZERO_THROTTLE_VAL_PERCENT) {
        inverterQuiet = false;
        DEBUG_PRINT("Inverter is back and throttle released, torque allowed\n");
    }

    return inverterQuiet;
}

// @ret Why torque is being held at 0 in EM Enable, or NULL if it isn't
const char *getTorqueHoldReason(void)
{
    if (!isTorqueAllowed()) {
        return "blocked, EM is being turned off";
    }
    if (invCommandFaultLatched) {
        return "pedal sensor or torque request fault";
    }
    if (inverterQuiet) {
        return "inverter silent or locked out, release throttle";
    }
    return NULL;
}

// Called while the VCU is out of EM Enable, so the next EM Enable starts with no faults latched
static void clearEmEnableFaults(void)
{
    // Restart the fault timers so a stale start time can't fault on next enable
    potsDisagree.present = false;
    potSupplyFault.present = false;
    brakeSensorFault.present = false;
    commandSendFault.present = false;

    inverterQuiet = false;

    invCommandFaultLatched = false;
    resetFsmEventOnce(&hvOffRequest);

    brakeFaultLatched = false;
    resetFsmEventOnce(&brakeFaultRequest);
}

/*********************************************************************************************************************/
/*----------------------------------------------------Tasks----------------------------------------------------------*/
/*********************************************************************************************************************/

void canPublishTask(void *pvParameters)
{
    // Delay to allow first ADC readings to come in
    vTaskDelay(pdMS_TO_TICKS(VCU_DATA_STARTUP_DELAY_MS));
    while (1) {
        // Update value to be sent over can
        // Pedal deadzone can put this slightly below 0, and ThrottlePercent is unsigned
        ThrottlePercent = clip(throttlePercentReading, PERCENT_MIN, PERCENT_MAX);
        FrontBrakePressure = getBrakePressure();
        SteeringAngle = getSteeringAngle();
        BrakePercent = getBrakePositionPercent();

        sendCAN_VCU_Data(); // Prints if it can't be sent
        vTaskDelay(pdMS_TO_TICKS(VCU_DATA_PUBLISH_TIME_MS));
    }
}


/*
 * Keeps the inverter disabled, called every loop while torque isn't wanted. Sends a disable command every
 * INVERTER_DISABLE_PERIOD_MS, and one per loop just after torque was commanded (see INVERTER_DISABLE_BURST). They go on
 * while the inverter is off as well: it only releases its lockout after a disable command, and has to have one before
 * the VCU trusts it with torque
 */
static void keepInverterDisabled(void)
{
    static TickType_t lastDisableTick = 0;
    const TickType_t now = xTaskGetTickCount();

    if (disableBurstLeft == 0 && now - lastDisableTick < pdMS_TO_TICKS(INVERTER_DISABLE_PERIOD_MS)) {
        return;
    }

    // If it couldn't be sent, the next loop tries again
    if (sendLockoutReleaseToMC() == HAL_OK) {
        lastDisableTick = now;
        if (disableBurstLeft > 0) {
            disableBurstLeft--;
        }
    }
}

/*
 * One loop of commanding torque from the pedals, in EM Enable with torque allowed. While something is wrong with the
 * pedals or the inverter it is kept disabled instead
 */
static void commandTorqueFromPedals(void)
{
    if (invCommandFaultLatched) {
        // Torque is held at 0 for the rest of this EM Enable, keep logging the pedal but don't act on it
        updateThrottleReadingsForLogging();
    } else if (pollThrottle(&throttlePercentReading) != HAL_OK) {
        latchInvCommandFault("Failed to poll throttle");
    } else if (faultPersists(&brakeSensorFault, !isBrakePressureSensorOk(), SENSOR_FAULT_PERSIST_MS)) {
        // T.4.3.3: same as a throttle implausibility. The brake and throttle check (EV.4.7.2) is blind without it
        sendDTC_CRITICAL_BPS_FAIL();
        latchInvCommandFault("Brake pressure sensor failed");
    }

#if BRAKE_PERCENT_USE_COMBINED == 1
    // Check brake pos vs pressure: large discrepancy means hydraulic failure
    checkBrakeImplausibility();
#endif

    if (invCommandFaultLatched) {
        // Only retries if the HV off request never made it into the FSM queue
        requestHvOffOnce();
        keepInverterDisabled();
        return;
    }

    if (updateInverterQuiet()) {
        keepInverterDisabled();
        return;
    }

    float requestTorque = 0;
    InvCommandMode_t commandMode = MOTORING;

    // poll brake
    float brakePercent = getBrakePositionPercent();
    float kph = INV_Motor_Speed * RPM_TO_KPH;

    // EV.3.3.3 < 5kmh = no regen
    if (kph > MIN_KPH_FOR_REGEN && isRegenEnabled() && brakePercent > MIN_BRAKE_PERCENT_FOR_REGEN_TORQUE) {
        requestTorque = mapBrakeToRegenTorque(brakePercent);
        commandMode = REGEN;
    } else {
        requestTorque = mapThrottleToTorque(throttlePercentReading);
        commandMode = MOTORING;
    }

    disableBurstLeft = INVERTER_DISABLE_BURST;
    const bool sent = (requestTorqueFromMC(requestTorque, commandMode) == HAL_OK);
    if (faultPersists(&commandSendFault, !sent, MC_COMMAND_FAIL_PERSIST_MS)) {
        latchInvCommandFault("Failed to request torque from MC");
    }
}

/**
 * @brief  Commands the inverter with motoring or regenerative torque
 *         Polls the throttle and brakes to determine the torque command.
 *         Sends the inverter disable commands whenever EM isn't enabled or torque is blocked
 */
void InvCommandTask(void) 
{
    TickType_t xLastWakeTime = xTaskGetTickCount();

    if (registerTaskToWatch(INV_COMMAND_TASK_ID, INV_COMMAND_WATCHDOG_PERIOD_MULTIPLIER * pdMS_TO_TICKS(INV_COMMAND_TASK_PERIOD_MS), false, NULL) != HAL_OK)
    {
        ERROR_PRINT("ERROR: Failed to init inverter command task, suspending throttle polling task\n");
        Error_Handler();
    }

    INV_Peak_Tractive_Power_kW = 0;
    INV_DC_Bus_Voltage = 0;
    INV_DC_Bus_Current = 0;
    while (1)
    {
        samplePedals();

        const bool emEnabled = (fsmGetState(&VCUFsmHandle) == STATE_EM_Enable);
        if (emEnabled && isTorqueAllowed())
        {
            commandTorqueFromPedals();
        }
        else
        {
            // EM disabled, or about to be: the state only changes once the inverter is off, but torque stops right away
            if (!emEnabled) {
                clearEmEnableFaults();
            }
            updateThrottleReadingsForLogging();
            keepInverterDisabled();
        }
        watchdogTaskCheckIn(INV_COMMAND_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(INV_COMMAND_TASK_PERIOD_MS));
    }
}
