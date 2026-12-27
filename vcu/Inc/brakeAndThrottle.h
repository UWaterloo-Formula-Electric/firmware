#ifndef BRAKEANDTHROTTLE_H

#define BRAKEANDTHROTTLE_H

#include "FreeRTOS.h"
#include "bsp.h"

#define ADC_RESOLUTION_BITS 12
#define ADC_MAX_COUNT 4095
#define ADC_MIN_VALUE 0.0f
#define ADC_MAX_VALUE ((float)ADC_MAX_COUNT)
#define ADC_12_BIT_2_12_BIT(x) ((x) >> (ADC_RESOLUTION_BITS - ADC_RESOLUTION_BITS))

#define PERCENT_MIN 0.0f
#define PERCENT_MAX 100.0f
#define PERCENT_MIN_INT 0
#define PERCENT_MAX_INT 100
#define TPS_SENSOR_COUNT 2.0f
#define BRAKE_SENSOR_COUNT 2.0f
#define THROTTLE_FAILURE_DTC_DETAIL 0

#define MIN_BRAKE_PRESSED_VAL_PERCENT 15
#define APPS_BRAKE_PLAUSIBILITY_THRESHOLD 40.0f  // set experimentally based on driver feedback
#define MAX_ZERO_THROTTLE_VAL_PERCENT 5

#define BRAKE_PRESSURE_SENSOR_MIN_V 0.5f
#define BRAKE_PRESSURE_SENSOR_MAX_V 4.5f
#define BRAKE_PRESSURE_SENSOR_OPEN_CIRCUIT_V 0.25f
#define BRAKE_PRESSURE_SENSOR_SHORT_CIRCUIT_V 4.75f
#define BRAKE_PRESSURE_SENSOR_MIN_PSI 0.0f
#define BRAKE_PRESSURE_SENSOR_MAX_PSI 5000.0f
#define BRAKE_PRESSURE_ADC_REF_V 2.5f  // 2027 VCU: REF3425 on VREF+
#define BRAKE_PRESSURE_VOLTAGE_DIVIDER_SCALE 2.0f  // 2027 VCU: 100k/100k divider
#define MOCK_BRAKE_PRESSURE_PERCENT 95
#define BRAKE_POSITION_PRESSURE_TOLERANCE_PERCENT 10.0f

#define BRAKE_PERCENT_USE_PRESSURE 1
#define BRAKE_PERCENT_USE_POSITION 0
#define BRAKE_PERCENT_USE_COMBINED 0

#if (BRAKE_PERCENT_USE_PRESSURE + BRAKE_PERCENT_USE_POSITION + BRAKE_PERCENT_USE_COMBINED) != 1
#error "Exactly one brake percent source macro must be enabled"
#endif

#define TPS_TOLERANCE_PERCENT 15  // Should be 10 but pots are noisy
#define TPS_IMPLAUSIBILITY_PERSIST_MS 50  // T.4.2.5 allows 100 ms, rest is margin for median filter delay
#define ADC_STALE_TIMEOUT_MS 50  // No new ADC scan for this long is a fault. Scans are ~10 ms apart, T.4.2.5 allows 100 ms
#define TPS_MAX_WHILE_BRAKE_PRESSED_PERCENT 25
#define TPS_WHILE_BRAKE_PRESSED_RESET_PERCENT 5

// TODO: 2027 VCU: recalibrate all the raw ADC limits below (throttle A/B, brake position, brake pressure, steering) on
// the real board. They were measured on the old board, the new one has a 2.5V ADC reference, a 1/2 divider and a 4.7k
// pull-up to 5V on each sensor signal. Also unplug each sensor and check it reads outside its valid range (expect ~4000)
// The throttle limits are only the backup: the ones in use come from the EEPROM, see THROTTLE_CALIBRATION_USE_EEPROM in
// calibration.h
#define THROTT_A_LOW (380)
#define THROTT_B_LOW (2030)

#define THROTT_A_HIGH (2120)
#define THROTT_B_HIGH (3765)

#define BRAKE_POS_LOW (175)
#define BRAKE_POS_HIGH (204)


#define BRAKE_PRES_LOW (425)
#define BRAKE_PRES_HIGH (1720)


#define STEERING_ADC_RANGE (4096)
#define STEERING_WRAP_THRESHOLD (900)
#define STEERING_RAW_FULL_LEFT (689)
#define STEERING_RAW_FULL_RIGHT (1171)

#define STEERING_UNWRAPPED_LEFT (STEERING_RAW_FULL_LEFT)
#define STEERING_UNWRAPPED_RIGHT (STEERING_RAW_FULL_RIGHT - STEERING_ADC_RANGE)
#define STEERING_UNWRAPPED_CENTER ((STEERING_UNWRAPPED_LEFT + STEERING_UNWRAPPED_RIGHT) /2)
#define STEERING_HALF_TRAVEL ((STEERING_UNWRAPPED_LEFT - STEERING_UNWRAPPED_RIGHT) /2)

// How far (raw ADC) each pot may read past its calibrated end before it counts as failed.
// Named by pedal end, not raw high/low: A is inverted, so its 0% end is THROTT_A_HIGH.
// The zero side is wider because the pedal can be pulled back past its rest position (no hard stop yet).
// Zero side = measured max pull-back + ~50 (2026-12-01: A reached 2409, B 1752, so 289 and 278 past zero).
// TODO: back to 100 once a pedal stop is fitted
#define THROTT_A_ZERO_SIDE_DEADZONE (340)
#define THROTT_A_FULL_SIDE_DEADZONE (100)
#define THROTT_B_ZERO_SIDE_DEADZONE (330)
#define THROTT_B_FULL_SIDE_DEADZONE (100)

#define SNS_MON_NOMINAL   1741   // 5 V supply
#define SNS_MON_TOLERANCE 87    // 5%

// Past its 0% end a pot reads 0%, but A and B slope opposite ways, so a ground shift, supply droop or slipped pot
// pushes one past zero while the other reads above 0%, and their average could drive a few Nm with the pedal
// released. A real pull-back moves both past zero together. So a pot may only go this far past its 0% end on its
// own, beyond that (up to the zero side deadzone) the other pot must read at most
// THROTT_PULLBACK_OTHER_POT_MAX_PERCENT
#define THROTT_ZERO_SIDE_SOLO_DEADZONE (100)
#define THROTT_PULLBACK_OTHER_POT_MAX_PERCENT MAX_ZERO_THROTTLE_VAL_PERCENT

// Raw range each pot must stay in with the static limits, outside it the pot has failed (open, short, or slipped)
#define THROTT_A_MIN_VALID (THROTT_A_LOW - THROTT_A_FULL_SIDE_DEADZONE)
#define THROTT_A_MAX_VALID (THROTT_A_HIGH + THROTT_A_ZERO_SIDE_DEADZONE)
#define THROTT_B_MIN_VALID (THROTT_B_LOW - THROTT_B_ZERO_SIDE_DEADZONE)
#define THROTT_B_MAX_VALID (THROTT_B_HIGH + THROTT_B_FULL_SIDE_DEADZONE)

// An open or shorted pot is expected to read at an ADC rail, so the valid range must stay at least this far from
// both. Depends on the board's pull resistors, check by unplugging each pot (getThrottleAB)
#define THROTT_RAIL_MARGIN (100)

// Faults in EM Enable send their FSM event once (see sendFsmEventOnce). The queue send itself never waits, but a
// failed send prints. If the FSM queue is full the send is retried, no more often than this
#define FSM_EVENT_SEND_TIMEOUT_MS 0
#define FSM_EVENT_RETRY_MS 100

#define INV_COMMAND_TASK_ID 4
#define INV_COMMAND_FLAG_BIT (0)
#define VCU_DATA_PUBLISH_TIME_MS 10
#define INV_COMMAND_TASK_PERIOD_MS 4
#define VCU_DATA_STARTUP_DELAY_MS 500
#define INV_COMMAND_WATCHDOG_PERIOD_MULTIPLIER 2

#define MEDIAN_FILTER_MS 40
#define NUM_MEDIAN_FILTER_SAMPLES (MEDIAN_FILTER_MS / INV_COMMAND_TASK_PERIOD_MS)  // Number of samples to take for median filter

// Order must match the ADC1 regular ranks in CubeMX, one entry per rank. NUM_ADC_CHANNELS is also the DMA length
typedef enum ADC_Indices_t {
    THROTTLE_A_INDEX = 0,   // Rank 1, Sensor_Filtered_1 (PA1)
    THROTTLE_B_INDEX,       // Rank 2, Sensor_Filtered_2 (PA2)
    BRAKE_POS_INDEX,        // Rank 3, Sensor_Filtered_3 (PA3)
    BRAKE_PRES_INDEX,       // Rank 4, Sensor_Filtered_4 (PA4)
    STEERING_INDEX,         // Rank 5, Sensor_Filtered_5 (PA5)
    // SNS_MON_x: supply V = counts * 2.5 / 4095 * 4.70 (100k/27k divider), 5V reads ~1741
    // GLV_VOLTAGE: GLV V = counts * 2.5 / 4095 * 7.99 (100k/14.3k divider), 12V reads ~2459
    SNS_MON_1_INDEX,        // Rank 6, throttle A 5V supply (PC0)
    SNS_MON_2_INDEX,        // Rank 7, throttle B 5V supply (PC1)
    SNS_MON_3_INDEX,        // Rank 8, brake position 5V supply (PC2)
    SNS_MON_4_INDEX,        // Rank 9, brake pressure 5V supply (PC3)
    SNS_MON_5_INDEX,        // Rank 10, steering 5V supply (PA0)
    GLV_VOLTAGE_INDEX,      // Rank 11, ADC_V_GLV (PB1)
    NUM_ADC_CHANNELS
} ADC_Indices_t;

#define TPS_MULTPLIER PERCENT_MAX_INT
#define TPS_DIVISOR ADC_MAX_COUNT
#define TPS_MAX ADC_MAX_COUNT

#define BRAKE_POSITION_DIVIDER ADC_MAX_COUNT
#define BRAKE_POSITION_MULTIPLIER PERCENT_MAX_INT

#define BRAKE_PRESSURE_DIVIDER ADC_MAX_COUNT
#define BRAKE_PRESSURE_MULTIPLIER PERCENT_MAX_INT

#define STEERING_DIVIDER ADC_MAX_COUNT
#define STEERING_MULTIPLIER PERCENT_MAX_INT
#define STEERING_CENTRE_OFFSET_PERCENT 50


bool isRegenEnabled();
void toggleRegen();
void disableRegen();

typedef enum ThrottleStatus_t {
    THROTTLE_OK,        // Throttle is OK
    THROTTLE_DISABLED,  // Throttle disabled due to brake being pressed, but don't need to enter fault state, the value returned for throttle value will be zero
    THROTTLE_FAULT      // Throttle fault occured, need to enter fault state
} ThrottleStatus_t;

bool isBrakePressed();
bool throttleIsZero();
bool checkBPSState();
int getBrakePressure();
float getBrakePressurePercent();
HAL_StatusTypeDef brakeAndThrottleStart();
int getSteeringAngle();
float getBrakePositionPercent();
float getBrakePotentiometerPercent();

extern uint32_t brakeThrottleSteeringADCVals[NUM_ADC_CHANNELS];
bool isAdcDataFresh(void);

float getThrottleAFiltered();
float getThrottleBFiltered();

// For testing
uint16_t calculate_throttle_adc_from_percent1(uint16_t percent);
uint16_t calculate_throttle_adc_from_percent2(uint16_t percent);
uint16_t calculate_brake_pressure_adc_from_psi(float psi);
float calculate_throttle_percent1(uint16_t tps_value);
float calculate_throttle_percent2(uint16_t tps_value);
ThrottleStatus_t getNewThrottle(float *throttleOut);

#endif /* end of include guard: BRAKEANDTHROTTLE_H */
