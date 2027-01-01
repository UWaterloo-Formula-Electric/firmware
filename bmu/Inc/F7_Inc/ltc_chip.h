/* Owen Brake - May 2021
 * This is what all non driver C files should include to interface with the LTC chips
 * This has the user facing functions
 * */
#ifndef LTC_CHIP_H

#define LTC_CHIP_H

#include <stdint.h>
#include <stdbool.h>
#include "stm32f7xx_hal.h"
#include "bmu_can.h"

/** @defgroup AccumulatorConfig
 *
 * These defines change based upon the battery box layout.
 *
 * @{
 */

/// Number of AMS boards in system
#define NUM_SEGMENTS 5
#define NUM_BOARDS_PER_SEGMENT      1

#define NUM_BOARDS                  (NUM_SEGMENTS * NUM_BOARDS_PER_SEGMENT)
/// Number of valid cells per board, starting from the most negative terminal
#define CELLS_PER_BOARD             28
/// Number of thermistors attached to first AMS in each segment
#define SEGMENT_THERMISTORS_AMS1    14
/// Number of thermistors attached to second AMS in each segment
#define SEGMENT_THERMISTORS_AMS2    14
// Number of thermistors per chip
#define THERMISTORS_PER_SEGMENT     (SEGMENT_THERMISTORS_AMS1)

// This specifies which chip architecture we are using
#define LTC_CHIP_6812 1
#define LTC_CHIP_6804 2
#define ADBMS_CHIP_6830B 3

#define LTC_CHIP ADBMS_CHIP_6830B

#if LTC_CHIP == LTC_CHIP_6804
#define NUM_LTC_CHIPS_PER_BOARD 1
#define CONVERSION_TIME_7kHz_US (2480)
#elif LTC_CHIP == LTC_CHIP_6812
#define NUM_LTC_CHIPS_PER_BOARD 1
#define CONVERSION_TIME_7kHz_US (2480)
#elif LTC_CHIP == ADBMS_CHIP_6830B
#define NUM_LTC_CHIPS_PER_BOARD 2
#define CONVERSION_TIME_7kHz_US (2480)
#else
#error "No LTC Chip specified, please specify one"
#endif

// Number of Voltage Cells per chip
#define CELLS_PER_CHIP (CELLS_PER_BOARD / NUM_LTC_CHIPS_PER_BOARD) 

// Average 4 readings for both adcv and adsv in open wire test
#define NUM_OPEN_WIRE_TEST_VOLTAGE_READINGS 2
#define NUM_THERMISTOR_MEASUREMENTS_PER_CYCLE 14

#define NUM_PEC_MISMATCH_CONSECUTIVE_FAILS_ERROR (3)
#define NUM_PEC_MISMATCH_CONSECUTIVE_FAILS_WARNING (2)
#define PRINT_ALL_PEC_ERRORS (1)
// Extra attempts for an AMS read that fails its PEC before the read counts as failed
#define AMS_READ_RETRIES (2)

// Public defines
#define NUM_VOLTAGE_CELLS           (NUM_BOARDS*CELLS_PER_BOARD)
/* Temp channels: each segment has THERMISTORS_PER_SEGMENT probes across the AMS layout,
 * times NUM_LTC_CHIPS_PER_BOARD ADBMS devices on that segment's SPI chain.
 * (Older code used NUM_BOARDS/2, which was only correct when NUM_BOARDS == 2 * NUM_SEGMENTS.) */
#define NUM_TEMP_CELLS              (NUM_SEGMENTS * THERMISTORS_PER_SEGMENT*NUM_LTC_CHIPS_PER_BOARD)
#define NUM_DEVICES                 (NUM_BOARDS*NUM_LTC_CHIPS_PER_BOARD)

// Open wire test: each cell's S-ADC reading divided by its C-ADC reading, from an ADSV with the open wire switches on
// for the even channels and one with them on for the odd channels. With intact wiring a channel reads 85-95 % of its
// cell voltage while its own switch is on (Table 2), and about 100 % while it's off
#define OPEN_WIRE_SWITCH_ON_RATIO_MIN 0.80f
#define OPEN_WIRE_SWITCH_ON_RATIO_MAX 1.00f
#define OPEN_WIRE_SWITCH_OFF_RATIO_MIN 0.95f
#define OPEN_WIRE_SWITCH_OFF_RATIO_MAX 1.05f
// A healthy rev C channel's ratios, the same to about 0.001 on every channel. The open wire log (owLog CLI command)
// counts a test as a stray for a cell more than OPEN_WIRE_STRAY_RATIO from these, far tighter than the limits above,
// to find a sense tap that only goes high resistance now and then
#define OPEN_WIRE_HEALTHY_ON_RATIO  0.896f
#define OPEN_WIRE_HEALTHY_OFF_RATIO 1.000f
#define OPEN_WIRE_STRAY_RATIO       0.01f
// No healthy cell reads below 0V
// adbms chips get supply current through bottomm and top taps. First/last cell will therefore do this when one of these is open
#define OPEN_SUPPLY_TAP_MAX_V       (-0.1f)
// Balancing switch that is stuck on shorts S pin of the cell. Basically S will read close to 0 but C will still be right
#define STUCK_SWITCH_MAX_RATIO      0.2f
#define STUCK_SWITCH_MIN_CELL_V     2.0f

// Set to 1 to skip the cells in NO_DISCHARGE_CELLS (ltc_chip.c) in the open wire check and never balance them, for
// cells whose bleed resistors are removed
#define NO_DISCHARGE_CELLS_ENABLED (0)

// Set to 1 to never balance the cells in DO_NOT_BALANCE_CELLS (ltc_chip.c), for cells next to a high-resistance sense
// tap: draining them displaces the tap and gives false readings. They keep every other check
#define DO_NOT_BALANCE_CELLS_ENABLED (0)

// Set to 0 to stop logging each cell's averaged C-ADC minus S-ADC difference after every redundant reading (csDiff CLI
// command). Information only, it never fails a read or faults. Costs one read of every AC and S group per pass
#define CS_DIFF_LOG_ENABLED (1)

// Set to 0 to stop logging each cell's open wire ratios after every open wire test the battery task runs (owLog CLI
// command). Information only, it never fails a test or faults
#define OPEN_WIRE_LOG_ENABLED (1)

// Set to 1 to fault the AMS on a flag the chips set themselves (batt_check_diagnostic_flags). At 0 it's only printed
#define CS_MISMATCH_FAULT_ENABLED (0) // A cell's averaged C-ADC and S-ADC readings differ by more than CTH
#define HW_OV_FAULT_ENABLED       (0) // A cell over VOV. Raw voltage, like the software overvoltage check
#define HW_UV_FAULT_ENABLED       (0) // A cell under VUV. Raw voltage, so it can trip under hard acceleration

// After a thermal shutdown, a chip's balancing stays off this long, or the discharge heats it into another shutdown
#define THERMAL_SHUTDOWN_BALANCE_HOLD_OFF_MS (5UL * 60UL * 1000UL)

// Each chip's die temperature is read every pass (chipTemps CLI command). It shuts itself down around 150 C
#define DIE_TEMP_HOT_C  (85.0f) // At or above this, the chip's balancing stops and a warning prints
#define DIE_TEMP_COOL_C (75.0f) // and stays off until the die is back below this

// PWM duty (0-15) written to the discharge registers while a cell is balancing
#define BALANCE_PWM_DUTY_MAX (0x0F)

#if NUM_TEMP_CELLS == 0
#error "NUM_TEMP_CELLS is 0: check NUM_BOARDS, SEGMENT_THERMISTORS_AMS1, SEGMENT_THERMISTORS_AMS2"
#endif

#if LTC_CHIP == ADBMS_CHIP_6830B
#if SEGMENT_THERMISTORS_AMS1 != SEGMENT_THERMISTORS_AMS2
#error "SEGMENT_THERMISTORS_AMS1 and SEGMENT_THERMISTORS_AMS2 must match: batt_read_thermistors strides by AMS1 on every chip"
#endif
#if NUM_LTC_CHIPS_PER_BOARD != 2
#error "The ADBMS6830 thermistor layout assumes exactly two chips (AMS1, AMS2) per board"
#endif
#endif

#if NUM_VOLTAGE_CELLS > VOLTAGECELL_COUNT
#error "DBC file has less voltage cells defined then they are in the system"
#endif

#if NUM_TEMP_CELLS > TEMPCHANNEL_COUNT
#error "DBC file has less temp cells defined then they are in the system"
#endif

/* When isoSPI port A receives a WAKEUP signal, the isoSPI enters the READY state. This transition happens quickly (within t_READY) if the Core is in the STANDBY state because the DRIVE and VREG pins are already biased up. If the Core is in the SLEEP state when the isoSPI receives a WAKEUP signal, then it transitions to the READY state within t_WAKE. */

#if LTC_CHIP == LTC_CHIP_6804
// We set this to 3 as the last 3 cell connections are actually CELL7 which is on the 2nd chip
// If this changes in the future VOLTAGE_BLOCKS_PER_CHIP should be 4
#define VOLTAGE_BLOCKS_PER_CHIP    4   // Number of voltage blocks per AMS board
#define LTC_T_WAKE_MAX_US  300          // TYP=100us. Regulator Start-Up Time aka time to get VREG Generated from Drive Pin. This happens during transition from SLEEP to STANDBY states in core LTC state machine
#define LTC_T_READY_US 10               // If the core state machine is in standby wait this amount of time, if core state machine is in sleep then wait for T_WAKE. 

#elif LTC_CHIP == LTC_CHIP_6812
#define VOLTAGE_BLOCKS_PER_CHIP    5   // Number of voltage blocks per AMS board
#define LTC_T_WAKE_MAX_US  300          // TYP=100us. Regulator Start-Up Time aka time to get VREG Generated from Drive Pin. This happens during transition from SLEEP to STANDBY states in core LTC state machine
#define LTC_T_READY_US 10               // If the core state machine is in standby wait this amount of time, if core state machine is in sleep then wait for T_WAKE. 

#elif LTC_CHIP == ADBMS_CHIP_6830B
#define VOLTAGE_BLOCKS_PER_CHIP    4   // Number of voltage blocks per AMS board
#define LTC_T_WAKE_MAX_US  500          // TYP=200us
#define LTC_T_READY_US 10               // If the core state machine is in standby wait this amount of time, if core state machine is in sleep then wait for T_WAKE. 

#endif

/** @} */

typedef enum DischargeTimerLength {
    DT_OFF = 0,
    DT_30_SEC,
    DT_1_MIN,
    DT_2_MIN,
    DT_3_MIN,
    DT_4_MIN,
    DT_5_MIN,
    DT_10_MIN,
    DT_15_MIN,
    DT_20_MIN,
    INVALID_DT_TIME, // There is longer times, but we won't need it for now
} DischargeTimerLength;

/* Public Functions */
HAL_StatusTypeDef batt_read_cell_voltages(float *cell_voltage_array);
HAL_StatusTypeDef batt_read_cell_voltages_ADSV(float *cell_voltage_array);
HAL_StatusTypeDef batt_read_cell_temps(float *cell_temp_array);
HAL_StatusTypeDef batt_read_cell_voltages_and_temps(float *cell_voltage_array, float *cell_temp_array);


HAL_StatusTypeDef batt_balance_cell(int cell);
HAL_StatusTypeDef batt_stop_balance_cell(int cell);
bool batt_is_cell_balancing(int cell);
bool batt_cell_can_discharge(int cell);
bool batt_cell_can_balance(int cell);
HAL_StatusTypeDef batt_unset_balancing_all_cells(void);
/* Push the current balance state (PWM duty + CFGB discharge bits) out to the AMS boards */
HAL_StatusTypeDef batt_write_balancing_config(void);
/* Sets *readFailed if the AMS boards couldn't be read, as opposed to an open wire being detected */
HAL_StatusTypeDef checkForOpenCircuit(bool *readFailed);
/* Why one cell's averaged open wire readings look open, or NULL if they look fine: its C-ADC reading (c) and its S-ADC
 * readings with the even channels' switches on (sEvenOn) and with the odd channels' on (sOddOn) */
const char *batt_open_wire_reason(int cell, float c, float sEvenOn, float sOddOn);
/* The ratios batt_open_wire_reason judges: the cell's S-ADC reading over its C-ADC reading with its own channel's open
 * wire switch on (*switchOn) and with only its neighbours' on (*switchOff). False if c is too close to 0 V to divide */
bool batt_open_wire_ratios(int cell, float c, float sEvenOn, float sOddOn, float *switchOn, float *switchOff);
#if LTC_CHIP == ADBMS_CHIP_6830B
/* Open wire readings that work with fewer boards connected than configured. deviceOk[dev] is false if it didn't answer */
HAL_StatusTypeDef batt_open_wire_scan(bool deviceOk[NUM_DEVICES], float *c, float *sEvenOn, float *sOddOn);
/* Checks the C-ADC vs S-ADC mismatch and hardware OV/UV flags the chips set themselves, then clears them. Run after
 * batt_read_cell_voltages. HAL_ERROR for a set flag only if its *_FAULT_ENABLED is 1. Sets *readFailed if the flags
 * couldn't be read or cleared, as opposed to a flag being set */
HAL_StatusTypeDef batt_check_diagnostic_flags(bool *readFailed);

typedef enum {
    CHIP_NOT_RESET = 0,
    CHIP_RESET,            // Power cycled or slept
    CHIP_THERMAL_SHUTDOWN, // Reset by its thermal shutdown, balancing held off for THERMAL_SHUTDOWN_BALANCE_HOLD_OFF_MS
} chip_reset_t;
/* Finds chips that power cycled or slept (SLEEP flag) and restores their registers and flags, filling resets[dev].
 * Run before a pass's conversions. Never a fault */
HAL_StatusTypeDef batt_recover_reset_chips(chip_reset_t resets[NUM_DEVICES]);

/* Checks which chips answer and picks the end(s) of the isoSPI ring to use (ams_chain.c), writing every chip its settings
 * again if that changed. Run at the start of a pass, before its conversions */
void batt_roll_call(void);
/* C-ADC minus S-ADC of a cell in volts, from the redundant readings since the last reset of the log: the latest, and the
 * lowest and highest seen. False if the cell has no logged reading yet */
bool batt_get_cs_diff(int cell, float *latest, float *lowest, float *highest);
/* Number of redundant readings logged, and the cell with the largest difference either way (-1 if none) */
uint32_t batt_get_cs_diff_samples(int *worstCell);
/* A chip's die temperature in C: the latest reading and the highest since boot. False if it hasn't been read yet */
bool batt_get_die_temp(int dev, float *latest, float *highest);
/* Every chip's latest die temperature in C, as "31 32 | 30 33 | ...": a board's chips, then the next board. "--" if
 * not read yet, and a "*" after a chip whose balancing is held off (too hot, or after a thermal shutdown) */
void batt_format_die_temps(char *buf, size_t len);
void batt_reset_cs_diff(void);
/* A cell's open wire ratios (batt_open_wire_ratios) over the battery task's tests since the last reset of the log: the
 * lowest and highest of each, and in how many tests it strayed (OPEN_WIRE_STRAY_RATIO). False if none logged yet */
bool batt_get_open_wire_log(int cell, float *onLowest, float *onHighest, float *offLowest, float *offHighest,
                            uint32_t *strays);
/* Number of open wire tests logged */
uint32_t batt_get_open_wire_log_tests(void);
void batt_reset_open_wire_log(void);
#endif
HAL_StatusTypeDef batt_start_ADC_conversion(void);
HAL_StatusTypeDef batt_start_ADSV_conversion(void);
HAL_StatusTypeDef batt_set_disharge_timer(DischargeTimerLength length);

HAL_StatusTypeDef batt_init();

/*
 * Lock around a run of AMS transactions, so the battery task and CLI commands don't interleave on the isoSPI chain
 * (one clearing or starting conversions in the middle of the other's read, or the mux moving mid thermistor sweep).
 * Only the battery task and the CLI drive the AMS.
 * - batt_ams_claim: take it if this task doesn't have it, waiting up to 300 ms, then carry on unlocked with a warning.
 *   Every AMS transaction calls it, so a CLI command gets the lock the first time it touches the AMS
 * - batt_ams_unlock: let go, a no-op from a task that doesn't hold it, so callers can unlock unconditionally
 * - batt_ams_unlock_and_yield: let go, and sleep a couple of ticks if a CLI command is waiting for it
 */
void batt_ams_lock_init(void);
bool batt_ams_lock(uint32_t timeoutTicks);
void batt_ams_claim(void);
void batt_ams_unlock(void);
void batt_ams_unlock_and_yield(void);

#endif /* end of include guard: LTC6811_H */
