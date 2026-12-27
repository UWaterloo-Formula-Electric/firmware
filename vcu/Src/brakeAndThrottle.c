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
#include "watchdog.h"
#include "motorController.h"
#include "vcu_F7_can.h"
#include "vcu_F7_dtc.h"
#include "drive_by_wire.h"
#include "state_machine.h"
#include "drive_by_wire.h"
#include "canReceive.h"
#include "wheelConstants.h"
#include "mathUtils.h"
#include "calibration.h"

#if IS_BOARD_NUCLEO_F7
#define MOCK_ADC_READINGS
#endif

/*********************************************************************************************************************/
/*-------------------------------------------------Global variables--------------------------------------------------*/
/*********************************************************************************************************************/


bool appsBrakePedalPlausibilityCheckFail(float throttle);

uint32_t brakeThrottleSteeringADCVals[NUM_ADC_CHANNELS] = {0};
static float throttlePercentReading = 0.0f;

#ifndef MOCK_ADC_READINGS
// When the last full ADC scan landed in brakeThrottleSteeringADCVals, see isAdcDataFresh
static volatile TickType_t lastAdcScanTick = 0;
#endif

// Throttle pots currently disagree, and when that started
static bool tpsImplausible = false;
static TickType_t tpsImplausibleStartTick = 0;

// An FSM event that must be sent at most once. Only retried if it never made it into the FSM queue
typedef struct {
    bool sent;
    bool tried;
    TickType_t lastTryTick;
} OneShotFsmEvent_t;

// Set on the first throttle or torque request failure in EM Enable, cleared when the VCU leaves EM Enable.
// While set, torque is held at 0 and HV off is requested once
static bool invCommandFaultLatched = false;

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

#ifndef MOCK_ADC_READINGS
// Called from the DMA interrupt each time all NUM_ADC_CHANNELS readings have been written
void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc == &ADC_HANDLE) {
        lastAdcScanTick = xTaskGetTickCountFromISR();
    }
}
#endif

/*
 * If the ADC or its DMA stops (e.g. an overrun), the last pedal readings stay in memory and still look valid.
 * @ret False if no ADC scan has finished in the last ADC_STALE_TIMEOUT_MS
 */
bool isAdcDataFresh(void)
{
#ifndef MOCK_ADC_READINGS
    // Read before the current tick: a scan landing in between would otherwise make the age wrap to a huge number
    TickType_t lastScan = lastAdcScanTick;
    return (xTaskGetTickCount() - lastScan) <= pdMS_TO_TICKS(ADC_STALE_TIMEOUT_MS);
#else
    return true;
#endif
}

HAL_StatusTypeDef startADCConversions()
{
#ifndef MOCK_ADC_READINGS
    /*DEBUG_PRINT("Starting adc readings for %d channels\n", NUM_ADC_CHANNELS);*/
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
#else
    for (int i=0; i < NUM_ADC_CHANNELS; i++) {
        if (i == BRAKE_PRES_INDEX) {
            brakeThrottleSteeringADCVals[i] = MOCK_BRAKE_PRESSURE_PERCENT * BRAKE_PRESSURE_DIVIDER / BRAKE_PRESSURE_MULTIPLIER;
        } else {
            brakeThrottleSteeringADCVals[i] = 0;
        }

        brakeThrottleSteeringADCVals[THROTTLE_A_INDEX] = calculate_throttle_adc_from_percent1(PERCENT_MIN_INT);
        brakeThrottleSteeringADCVals[THROTTLE_B_INDEX] = calculate_throttle_adc_from_percent2(PERCENT_MIN_INT);
    }
#endif

    return HAL_OK;
}

static float getBrakePosFiltered()
{
    static float brakePosReadings[NUM_MEDIAN_FILTER_SAMPLES] = {0};
    static size_t brakePosIndex = 0;
    brakePosReadings[brakePosIndex] = (float)brakeThrottleSteeringADCVals[BRAKE_POS_INDEX];
    brakePosIndex = (brakePosIndex + 1) % NUM_MEDIAN_FILTER_SAMPLES;
    return get_median(brakePosReadings, NUM_MEDIAN_FILTER_SAMPLES);
}

static float getBrakePresFiltered()
{
    static float brakePresReadings[NUM_MEDIAN_FILTER_SAMPLES] = {0};
    static size_t brakePresIndex = 0;
    brakePresReadings[brakePresIndex] = (float)brakeThrottleSteeringADCVals[BRAKE_PRES_INDEX];
    brakePresIndex = (brakePresIndex + 1) % NUM_MEDIAN_FILTER_SAMPLES;
    return get_median(brakePresReadings, NUM_MEDIAN_FILTER_SAMPLES);
}

static bool isBrakePositionRawInRange(float brakePos)
{
    return brakePos >= BRAKE_POS_LOW && brakePos <= BRAKE_POS_HIGH;
}

static float getBrakePotentiometerPercentFromRaw(float brakePos)
{
    // TODO: 2027 VCU: check SNS_MON_3_INDEX (brake position 5V supply), this reading can't be trusted if it is out of range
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
 */
static bool are_throttles_in_range(float thA, float thB)
{
    if (!is_throttle1_in_range(thA) || !is_throttle2_in_range(thB)) {
        return false;
    }

    // A is inverted, so past its 0% end is above throttleAHigh
    if (thA > calibration.throttleAHigh + THROTT_ZERO_SIDE_SOLO_DEADZONE
        && calculate_throttle_percent2(thB) > THROTT_PULLBACK_OTHER_POT_MAX_PERCENT) {
        return false;
    }

    if (thB < calibration.throttleBLow - THROTT_ZERO_SIDE_SOLO_DEADZONE
        && calculate_throttle_percent1(thA) > THROTT_PULLBACK_OTHER_POT_MAX_PERCENT) {
        return false;
    }

    return true;
}

// These are for testing
uint16_t calculate_throttle_adc_from_percent1(uint16_t percent)
{
  // Throttle A is inverted, 0% is throttleAHigh
  return map_range(percent, PERCENT_MIN_INT, PERCENT_MAX_INT, calibration.throttleAHigh, calibration.throttleALow);
}
uint16_t calculate_throttle_adc_from_percent2(uint16_t percent)
{
  return map_range(percent, PERCENT_MIN_INT, PERCENT_MAX_INT, calibration.throttleBLow, calibration.throttleBHigh);
}
uint16_t calculate_brake_pressure_adc_from_psi(float psi)
{
    float sensor_v = map_range_float(psi,
                                     BRAKE_PRESSURE_SENSOR_MIN_PSI,
                                     BRAKE_PRESSURE_SENSOR_MAX_PSI,
                                     BRAKE_PRESSURE_SENSOR_MIN_V,
                                     BRAKE_PRESSURE_SENSOR_MAX_V);
    float pin_v = sensor_v / BRAKE_PRESSURE_VOLTAGE_DIVIDER_SCALE;
    return (uint16_t)((pin_v / BRAKE_PRESSURE_ADC_REF_V) * ADC_MAX_VALUE);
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
    static float throttleAReadings[NUM_MEDIAN_FILTER_SAMPLES] = {0};
    static size_t throttleAIndex = 0;
    // Store the current reading in the array
    throttleAReadings[throttleAIndex] = ADC_12_BIT_2_12_BIT(brakeThrottleSteeringADCVals[THROTTLE_A_INDEX]);
    throttleAIndex = (throttleAIndex + 1) % NUM_MEDIAN_FILTER_SAMPLES;
    return get_median(throttleAReadings, NUM_MEDIAN_FILTER_SAMPLES);
}

float getThrottleBFiltered()
{
    static float throttleBReadings[NUM_MEDIAN_FILTER_SAMPLES] = {0};
    static size_t throttleBIndex = 0;
    // Store the current reading in the array
    throttleBReadings[throttleBIndex] = ADC_12_BIT_2_12_BIT(brakeThrottleSteeringADCVals[THROTTLE_B_INDEX]);
    throttleBIndex = (throttleBIndex + 1) % NUM_MEDIAN_FILTER_SAMPLES;
    return get_median(throttleBReadings, NUM_MEDIAN_FILTER_SAMPLES);
}

// Read both throttle pots as percents
// @ret False if the ADC has stopped or either pot is out of range, true otherwise
static bool getThrottlePercents(float *throttle1_percent, float *throttle2_percent)
{
    float thA = getThrottleAFiltered();
    float thB = getThrottleBFiltered();
    float brake = brakeThrottleSteeringADCVals[BRAKE_POS_INDEX];

    ThrottleAReading = thA;
    ThrottleBReading = thB;
    BrakeReading = brake;
    // DEBUG_PRINT("ThA: %u, ThB: %u, Brake: %u\n", (uint16_t)ThrottleAReading >> 3, (uint16_t)ThrottleBReading >> 3, (uint16_t)BrakeReading >> 3);
    sendCAN_VCU_ADCReadings();

    if (!isAdcDataFresh()) {
        ERROR_PRINT("Throttle readings are stale, no ADC scan in %d ms\n", ADC_STALE_TIMEOUT_MS);
        return false;
    }

    // TODO: 2027 VCU: return false if SNS_MON_1_INDEX or SNS_MON_2_INDEX (throttle A/B 5V supplies) is out of range

    // Read both TPS sensors
    if (are_throttles_in_range(thA, thB))
    {
        (*throttle1_percent) = calculate_throttle_percent1(thA);
        (*throttle2_percent) = calculate_throttle_percent2(thB);
    } else {
      ERROR_PRINT("Throttle pot out of range: (A: %lu, B: %lu)\n", (uint32_t)thA, (uint32_t)thB);
      return false;
    }

    return true;
}

// Get the throttle position as a percent
// @ret False if implausibility, true otherwise
bool getThrottlePositionPercent(float *throttleOut)
{
    float throttle1_percent, throttle2_percent;
    float throttle;
    (*throttleOut) = 0;

    if (!getThrottlePercents(&throttle1_percent, &throttle2_percent)) {
        return false;
    }

    // Check if two throttle pots agree
    if(!is_tps_within_tolerance(throttle1_percent, throttle2_percent))
    {
        ERROR_PRINT("implausible pedal! difference: %f %%\r\n", throttle1_percent - throttle2_percent);
        return false;
    } else {
        /*DEBUG_PRINT("t1 %ld, t2 %ld\n", throttle1_percent, throttle2_percent);*/
        throttle = (throttle1_percent + throttle2_percent) / TPS_SENSOR_COUNT;
    }

    *throttleOut = throttle;
    return true;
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
 *
 */
ThrottleStatus_t getNewThrottle(float *throttleOut)
{
    float throttle1_percent, throttle2_percent;
    float throttle = 0;
    (*throttleOut) = 0;

    if (!getThrottlePercents(&throttle1_percent, &throttle2_percent)) {
        return THROTTLE_FAULT;
    }

    if (is_tps_within_tolerance(throttle1_percent, throttle2_percent)) {
        tpsImplausible = false;
        throttle = (throttle1_percent + throttle2_percent) / TPS_SENSOR_COUNT;
    } else {
        // T.4.2.5 only requires cutting power once the pots disagree for over 100 ms,
        // so ride through brief mismatches on fast pedal moves using the lower pot
        TickType_t now = xTaskGetTickCount();
        if (!tpsImplausible) {
            tpsImplausible = true;
            tpsImplausibleStartTick = now;
        } else if (now - tpsImplausibleStartTick >= pdMS_TO_TICKS(TPS_IMPLAUSIBILITY_PERSIST_MS)) {
            ERROR_PRINT("implausible pedal for %d ms! difference: %f %%\r\n",
                        TPS_IMPLAUSIBILITY_PERSIST_MS, throttle1_percent - throttle2_percent);
            return THROTTLE_FAULT;
        }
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
    /*DEBUG_PRINT("Brake %f\n", getBrakePositionPercent());*/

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
            // DEBUG_PRINT("Throttle disabled, brake was pressed and throttle still not zero\n");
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

    if (!getThrottlePositionPercent(&throttle)) {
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

bool checkBPSState()
{
    if (!isAdcDataFresh()) {
        ERROR_PRINT("BPS Fault: readings are stale, no ADC scan in %d ms\n", ADC_STALE_TIMEOUT_MS);
        return false;
    }

    // TODO: 2027 VCU: return false if SNS_MON_4_INDEX (brake pressure 5V supply) is out of range. This function only runs
    // on EM enable, so InvCommandTask also needs a check to catch it while driving

    float v = getBrakePressureSensorVoltage();
    if (v < BRAKE_PRESSURE_SENSOR_OPEN_CIRCUIT_V || v > BRAKE_PRESSURE_SENSOR_SHORT_CIRCUIT_V) {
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

// TODO: 2027 VCU: add a function to convert GLV_VOLTAGE_INDEX to volts, nothing reads it yet

// Full left turn angle: -100 degrees
// Full right turn angle: 100 degrees
int getSteeringAngle() {
    // TODO: 2027 VCU: check SNS_MON_5_INDEX (steering 5V supply), this reading can't be trusted if it is out of range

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
    ThrottleStatus_t rc = getNewThrottle(throttlePercentReading);

    if (rc == THROTTLE_FAULT) {
        sendDTC_WARNING_Throttle_Failure(THROTTLE_FAILURE_DTC_DETAIL);
        return HAL_ERROR;
    }

    if(!isLockoutDisabled()) {
        // Send lockout release to MC
        if (sendLockoutReleaseToMC() != HAL_OK) {
            return HAL_ERROR;
        }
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
    // DEBUG_PRINT("Regen disabled\n");
    ENDURANCE_LED_OFF;
}

/*
 * Updates the pedal ADC readings and the pedal % for logging (MoTeC) only, no torque is commanded from these.
 * Same checks as getThrottlePositionPercent but silent, since printing every loop with a bad pedal
 * can block past the watchdog period
 */
static void updateThrottleReadingsForLogging(void)
{
    // still update throttle ADC moving filter
    float thA = getThrottleAFiltered();
    float thB = getThrottleBFiltered();
    float brake = brakeThrottleSteeringADCVals[BRAKE_POS_INDEX];

    ThrottleAReading = thA;
    ThrottleBReading = thB;
    BrakeReading = brake;
    // DEBUG_PRINT("ThA: %u, ThB: %u, Brake: %u\n", (uint16_t)ThrottleAReading >> 3, (uint16_t)ThrottleBReading >> 3, (uint16_t)BrakeReading >> 3);
    sendCAN_VCU_ADCReadings();

    float throttleA = calculate_throttle_percent1(thA);
    float throttleB = calculate_throttle_percent2(thB);
    if (isAdcDataFresh()
        && are_throttles_in_range(thA, thB)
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
 * Latches a throttle or torque request failure for the rest of this EM Enable: torque is held at 0 and HV off is
 * requested once. This task prints once for the fault, since printing every loop can block it past its watchdog.
 * Lower layers still print and wait on full queues: a torque request only fails after its CAN send waited 10 ms,
 * which already overruns this task's 8 ms watchdog, so that fault still ends in a watchdog fatal
 */
static void latchInvCommandFault(const char *reason)
{
    invCommandFaultLatched = true;
    // Before this function's print, the fault's own print and DTC have already gone out
    requestHvOffOnce();
    ERROR_PRINT("ERROR: %s, holding 0 torque%s\n", reason,
                getHvEnableState() ? " and requesting HV off" : ", HV already off");
}

// Called while the VCU is out of EM Enable, so the next EM Enable starts with no faults latched
static void clearEmEnableFaults(void)
{
    // Restart the implausibility timer so a stale start time can't fault on next enable
    tpsImplausible = false;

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
        // DEBUG_PRINT("Pres: %d\n",(int) brakePressure);

        if (sendCAN_VCU_Data() != HAL_OK) {
            ERROR_PRINT("Failed to send vcu can data\n");
        }
        vTaskDelay(pdMS_TO_TICKS(VCU_DATA_PUBLISH_TIME_MS));
    }
}


/**
 * @brief  Commands the inverter with motoring or regenerative torque
 *         Polls the throttle and brakes to determine the torque command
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
    InvCommandMode_t commandMode = MOTORING;
    while (1)
    {
        // Once EM Enabled, start polling throttle
        if (fsmGetState(&VCUFsmHandle) == STATE_EM_Enable)
        {
            if (invCommandFaultLatched) {
                // Torque is held at 0 for the rest of this EM Enable, keep logging the pedal but don't act on it
                updateThrottleReadingsForLogging();
            } else if (pollThrottle(&throttlePercentReading) != HAL_OK) {
                latchInvCommandFault("Failed to poll throttle");
            }

#if BRAKE_PERCENT_USE_COMBINED == 1
            // Check brake pos vs pressure: large discrepancy means hydraulic failure
            checkBrakeImplausibility();
#endif

            if (invCommandFaultLatched) {
                // Only retries if the HV off request never made it into the FSM queue
                requestHvOffOnce();

                // No regen either. Not re-latched or reported by this task, but requestTorqueFromMC and the CAN
                // layer still print (and wait 10 ms) on every failed send
                (void)requestTorqueFromMC(0, MOTORING);
            } else {
                float requestTorque = 0;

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
                // DEBUG_PRINT("A: %.2f, B: %.2f, T: %.1f, M: %d\n", throttlePercentReading, brakePercent, requestTorque, commandMode);
                if (requestTorqueFromMC(requestTorque, commandMode) != HAL_OK) {
                    latchInvCommandFault("Failed to request torque from MC");
                }
            }
        }
        else
        {
            // EM disabled
            clearEmEnableFaults();
            updateThrottleReadingsForLogging();
        }
        watchdogTaskCheckIn(INV_COMMAND_TASK_ID);
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(INV_COMMAND_TASK_PERIOD_MS));
    }
}
