
#include "ltc_chip.h"
#include "bsp.h"
#include "math.h"
#include "stdbool.h"
#include "errorHandler.h"
#include "debug.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include <stdio.h>
#include <string.h>
#include "ltc_chip_interface.h"
#include "batteries.h"

#define OPEN_WIRE_IBUS_TOLERANCE_A (10.0f)
#define OPEN_WIRE_MIN_DIVISOR_V (0.0002f)
#define MAX_OPEN_WIRE_PRINTS (5)

static StaticSemaphore_t amsLockBuffer;
static SemaphoreHandle_t amsLock = NULL;
// The task holding amsLock, so a second take from it doesn't deadlock and an unlock from anyone else is ignored
static volatile TaskHandle_t amsLockHolder = NULL;
// A task that gave up waiting and is using the AMS unlocked until its next unlock, so it doesn't wait again on every
// transaction. Only one task can be in this state: the other one holds the lock
static volatile TaskHandle_t amsLockBypasser = NULL;
// Tasks blocked waiting for amsLock, so the battery task knows to hand it over between passes
static volatile uint32_t amsLockWaiters = 0;

// Longest a task waits for the other to finish with the AMS before using it anyway, unlocked: monitoring the cells
// matters more than a CLI command's results. Well under the battery task's 500 ms watchdog, and longer than a pass
#define AMS_LOCK_WAIT_TICKS pdMS_TO_TICKS(300)
// How long the battery task steps aside at the end of a pass when a CLI command is waiting. The CLI is low priority,
// so it only runs while this task sleeps, and passes can run back to back with no sleep at all
#define AMS_LOCK_HANDOFF_TICKS 2

void batt_ams_lock_init(void)
{
    if (amsLock == NULL) {
        amsLock = xSemaphoreCreateMutexStatic(&amsLockBuffer);
    }
}

bool batt_ams_lock(uint32_t timeoutTicks)
{
    if (amsLock == NULL) {
        return false;
    }
    const TaskHandle_t self = xTaskGetCurrentTaskHandle();
    if (amsLockHolder == self || amsLockBypasser == self) {
        return true;
    }

    taskENTER_CRITICAL();
    amsLockWaiters++;
    taskEXIT_CRITICAL();
    const BaseType_t taken = xSemaphoreTake(amsLock, timeoutTicks);
    taskENTER_CRITICAL();
    amsLockWaiters--;
    taskEXIT_CRITICAL();

    if (taken != pdTRUE) {
        amsLockBypasser = self;
        return false;
    }
    amsLockHolder = self;
    return true;
}

void batt_ams_unlock(void)
{
    const TaskHandle_t self = xTaskGetCurrentTaskHandle();
    if (amsLockBypasser == self) {
        amsLockBypasser = NULL;
    }
    if (amsLock != NULL && amsLockHolder == self) {
        amsLockHolder = NULL;
        xSemaphoreGive(amsLock);
    }
}

void batt_ams_unlock_and_yield(void)
{
    batt_ams_unlock();
    if (amsLockWaiters > 0) {
        vTaskDelay(AMS_LOCK_HANDOFF_TICKS);
    }
}

void batt_ams_claim(void)
{
    if (amsLock == NULL) {
        return;
    }
    const TaskHandle_t self = xTaskGetCurrentTaskHandle();
    if (amsLockHolder == self || amsLockBypasser == self) {
        return;
    }
    if (!batt_ams_lock(AMS_LOCK_WAIT_TICKS)) {
        ERROR_PRINT("WARN: AMS busy in another task for 300 ms, using it anyway\n");
    }
}

// Overrides the CLI's weak hook (debug.c). A command that touched the AMS took the lock in batt_ams_claim, so let go
// of it once the command returns. Commands that don't use the AMS never wait for it
void cliCommandEnd(void)
{
    batt_ams_unlock();
}

// Waits out a single shot S-ADC conversion. vTaskDelay can return up to a tick early, so wait one tick more
static void waitForSAdcConversion(void)
{
    vTaskDelay(pdMS_TO_TICKS(SADC_CONVERSION_DELAY_MS) + 1);
}

// Waits out a single channel ADAX conversion, also a tick more since vTaskDelay can return up to a tick early
static void waitForAuxConversion(void)
{
    vTaskDelay(pdMS_TO_TICKS(TEMP_MEASURE_DELAY_MS) + 1);
}

/*
 * Starts a conversion, first setting the results it writes to 0x8000. A chip that misses the conversion command then
 * reads back 0x8000, which the reads reject, instead of its previous result with a valid PEC. ADCV and ADSV reset their
 * results themselves once received, but ADAX doesn't
 */
static HAL_StatusTypeDef clearAndStartConversion(ltc_command_t conversion)
{
#if LTC_CHIP == ADBMS_CHIP_6830B
    HAL_StatusTypeDef rc = HAL_OK;
    switch (conversion) {
        case ADCV:
            rc = batt_broadcast_command(CLEAR_CELL_RESULTS);
            break;
        case ADCV_RD:
            // Writes the S-ADC results too
            rc = batt_broadcast_command(CLEAR_CELL_RESULTS);
            if (rc == HAL_OK) {
                rc = batt_broadcast_command(CLEAR_S_RESULTS);
            }
            break;
        case ADSV:
        case ADSV_OW_EVEN:
        case ADSV_OW_ODD:
            rc = batt_broadcast_command(CLEAR_S_RESULTS);
            break;
        case ADAX_UP:
        case ADAX_DOWN:
        case ADAX_ITMP:
            rc = batt_broadcast_command(CLEAR_AUX_RESULTS);
            break;
        default:
            break;
    }
    if (rc != HAL_OK) {
        return rc;
    }
#endif
    return batt_broadcast_command(conversion);
}

#if LTC_CHIP == ADBMS_CHIP_6830B && CS_DIFF_LOG_ENABLED
// Averaged C-ADC minus S-ADC of each cell from the redundant readings, see batt_get_cs_diff
static float csDiffLatest[NUM_VOLTAGE_CELLS];
static float csDiffLowest[NUM_VOLTAGE_CELLS];
static float csDiffHighest[NUM_VOLTAGE_CELLS];
static uint32_t csDiffSamples = 0;

// After a redundant ADCV (RD = 1) the chip compares the averaged C-ADC results (8 conversions) with the S-ADC results,
// so log the same two. Information only: a failed read just skips this reading
static void logCsDiff(void)
{
    static float acVoltages[NUM_VOLTAGE_CELLS];
    static float sVoltages[NUM_VOLTAGE_CELLS];
    if (batt_read_averaged_cell_voltages(acVoltages) != HAL_OK || batt_read_ADSV(sVoltages) != HAL_OK) {
        return;
    }
    for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++) {
        const float diff = acVoltages[cell] - sVoltages[cell];
        csDiffLatest[cell] = diff;
        if (csDiffSamples == 0 || diff < csDiffLowest[cell]) {
            csDiffLowest[cell] = diff;
        }
        if (csDiffSamples == 0 || diff > csDiffHighest[cell]) {
            csDiffHighest[cell] = diff;
        }
    }
    csDiffSamples++;
}
#endif

#if LTC_CHIP == ADBMS_CHIP_6830B
// Chips whose balancing is held off after a thermal shutdown, and since when (batt_recover_reset_chips)
static bool balanceHeldOff[NUM_DEVICES];
static TickType_t balanceHeldOffTick[NUM_DEVICES];
// Chips whose die reached DIE_TEMP_HOT_C and hasn't cooled below DIE_TEMP_COOL_C yet (readDieTemps). Kept through
// failed reads, so a chip that stops answering stays held off
static bool dieTempHot[NUM_DEVICES];

static bool isBalanceHeldOff(int board, int chip)
{
    const int dev = board * NUM_LTC_CHIPS_PER_BOARD + chip;
    if (balanceHeldOff[dev]
        && xTaskGetTickCount() - balanceHeldOffTick[dev] >= pdMS_TO_TICKS(THERMAL_SHUTDOWN_BALANCE_HOLD_OFF_MS)) {
        balanceHeldOff[dev] = false;
        ERROR_PRINT("AMS board %d chip %d: balancing allowed again after its thermal shutdown\n", board, chip);
    }
    return balanceHeldOff[dev] || dieTempHot[dev];
}
#endif

#if LTC_CHIP == ADBMS_CHIP_6830B
void batt_roll_call(void)
{
    if (!chain_roll_call()) {
        return;
    }
    // The chips past the bad link may have missed writes, so send them their settings again. Twice, with a pause: until
    // the chips beside it have stopped passing traffic on, a loose link can let a write through from the other end, and
    // the chips past it then ignore their own end until their ports go idle
    for (int write = 0; write < 2; write++) {
        if (batt_write_config() != HAL_OK || batt_write_config_pwm() != HAL_OK) {
            ERROR_PRINT("Failed to write the AMS config after a link lost messages\n");
        }
        chain_wait_idle();
    }
}
#endif

HAL_StatusTypeDef batt_init()
{

    batt_init_chip_configs();
    batt_init_chip_configs_pwm();

    // If the BMU reset while the ring was split at a broken link, the two chips at the break may still be set not to pass
    // traffic on. Each write only gets as far as the next one of them and clears it, so it takes three to reach every chip,
    // waking the chips the last one opened up each time
    for (int write = 0; write < 3; write++) {
        if (batt_spi_wakeup(true) != HAL_OK || batt_write_config() != HAL_OK) {
            ERROR_PRINT("Failed to write batt config to boards\n");
            return HAL_ERROR;
        }
    }

#if LTC_CHIP == ADBMS_CHIP_6830B
    batt_roll_call();
#endif
    batt_spi_wakeup(false);

	if(batt_verify_config() != HAL_OK){
		ERROR_PRINT("Failed to read batt config from boards\n");
		return HAL_ERROR;
	}

#if LTC_CHIP == ADBMS_CHIP_6830B
    // The C-ADC vs S-ADC, OV/UV and SLEEP flags are all set after power up or sleep. batt_verify_config has already
    // waited for the reference, and the clears only work once it's up
    batt_spi_wakeup(false);
    if (batt_clear_cs_flags() != HAL_OK || batt_clear_ovuv_flags() != HAL_OK || batt_clear_reset_flags() != HAL_OK) {
        ERROR_PRINT("Failed to clear the AMS diagnostic flags\n");
        return HAL_ERROR;
    }

    // Only a warning: every chip can still be read without the return link (rollCallAmsChips)
    (void)chain_check_return_link();
#endif

    if(batt_start_ADC_conversion() != HAL_OK){
        ERROR_PRINT("Failed to start ADC conversion\n");
		return HAL_ERROR;
    }
    
    return HAL_OK;
}

HAL_StatusTypeDef batt_start_ADC_conversion(void)
{
    if (batt_spi_wakeup(false /* not sleeping*/))
    {
        return HAL_ERROR;
    }
    
    batt_spi_wakeup(false);

    if (batt_broadcast_command(ADCV) != HAL_OK) {
        return HAL_ERROR;
    }
    
    return HAL_OK;
}

HAL_StatusTypeDef batt_read_cell_voltages(float *cell_voltage_array)
{
    if (batt_spi_wakeup(false /* not sleeping*/))
    {
        return HAL_ERROR;
    }

#if LTC_CHIP == ADBMS_CHIP_6830B
    // Redundant measurement: the chips also compare each cell's C-ADC and S-ADC results, see
    // batt_check_diagnostic_flags
    if (clearAndStartConversion(ADCV_RD) != HAL_OK) {
        return HAL_ERROR;
    }
    waitForSAdcConversion();
#else
    if (batt_broadcast_command(ADCV) != HAL_OK) {
        return HAL_ERROR;
    }
    delay_us(VOLTAGE_MEASURE_DELAY_US);
#endif

    if (batt_spi_wakeup(false /* not sleeping*/))
    {
        return HAL_ERROR;
    }

    if (batt_readBackCellVoltage(cell_voltage_array, POLL_VOLTAGE) != HAL_OK)
    {
        return HAL_ERROR;
    }

#if LTC_CHIP == ADBMS_CHIP_6830B && CS_DIFF_LOG_ENABLED
    logCsDiff();
#endif

    return HAL_OK;
}

HAL_StatusTypeDef batt_read_cell_temps_single_channel(uint8_t channel, float *cell_temp_array)
{
    if (batt_spi_wakeup(false /* not sleeping*/))
    {
        return HAL_ERROR;
    }

    // Validate parameters
    if(c_assert(channel < TEMP_CHANNELS_PER_BOARD))
    {
        DEBUG_PRINT("Temp channel %u index out of range\r\n", channel);
        return HAL_ERROR;
    }

	batt_set_temp_config(channel);

    if (batt_write_config() != HAL_OK)
    {
        ERROR_PRINT("Failed to setup mux for temp reading\n");
        return HAL_ERROR;
    }

    delay_us(MUX_MEASURE_DELAY_US);
    
    if (batt_spi_wakeup(false /* not sleeping*/))
    {
        return HAL_ERROR;
    }

    #if LTC_CHIP == LTC_CHIP_6804 || LTC_CHIP == LTC_CHIP_6812
    if (batt_broadcast_command(ADAX) != HAL_OK) {
        return HAL_ERROR;
    }
    #elif LTC_CHIP == ADBMS_CHIP_6830B
    if (clearAndStartConversion(ADAX_DOWN) != HAL_OK) {
        return HAL_ERROR;
    }
    #endif
    waitForAuxConversion();

    if (batt_spi_wakeup(false /* not sleeping*/))
    {
        return HAL_ERROR;
    }

    if (batt_read_thermistors(channel, cell_temp_array) != HAL_OK)
    {
        ERROR_PRINT("Failed to read temp adc vals\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

/*
              (Top of board #1) 
        X  15                   X  0
        X  14                   X  1
        X  13                   X  2
        X  12                   X  3
        X  11                   X  4
        X  10                   X  5
        X  9                    X  6
        NC 8                    NC 7


              (Top of board #2)  
        X  15                   X  0
        X  14                   X  1
        X  13                   X  2
        X  12                   X  3
        X  11                   X  4
        X  10                   X  5
        X  9                    NC 6
        NC 8                    NC 7

The images above represent the thermistor connections of the first and second AMS boards in each segment. The images are orineted upright (the text on the PCB will be correctly oriented).
An 'X' represents a connected thermistor, and 'NC' represents no thermistor connection.
On the actual connectors, a thermistor connection will require two adjacent pins, but this has been simplified to a sinlge 'X'.
Thermistors #7 and #8 are not connected on either board, allowing us to skip these readings all together.
Thermistor #6 is only connected on board 1, meaning we must still read it from both boards, but will parse the readings to only store the values from the first board in each segment.
The parsing and mapping of thermistors to their correct indices is done in the "batt_read_thermistors" function.
Differ any questions to Justin Vuong, Owen Brake or Andrew Stekar.

Future todo: could add a reading of VREF2 to get a better estimate of thermistor resistance
*/
HAL_StatusTypeDef batt_read_cell_temps(float *cell_temp_array)
{
    uint8_t channel_read_order[14] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
    static uint8_t curr_channel_read_index = 0;
    for (int i = 0; i < NUM_THERMISTOR_MEASUREMENTS_PER_CYCLE; i++)
    {
        if (batt_read_cell_temps_single_channel(channel_read_order[curr_channel_read_index], cell_temp_array) != HAL_OK)
        {
            return HAL_ERROR;
        }
        curr_channel_read_index = (curr_channel_read_index + 1) % 14;
    }

    return HAL_OK;
}

HAL_StatusTypeDef batt_read_cell_voltages_ADSV(float *cell_voltage_array)
{
#if LTC_CHIP != ADBMS_CHIP_6830B
    (void)cell_voltage_array;
    return HAL_ERROR;
#else
    /* Mirror batt_read_cell_voltages: wake → start conversion → settle → wake → read back. */
    if (batt_spi_wakeup(false /* not sleeping*/))
    {
        return HAL_ERROR;
    }

    // Open wire switches off, so this is a plain S-ADC reading
    if (clearAndStartConversion(ADSV) != HAL_OK) {
        return HAL_ERROR;
    }

    waitForSAdcConversion();

    if (batt_spi_wakeup(false /* not sleeping*/))
    {
        return HAL_ERROR;
    }

    if (batt_read_ADSV(cell_voltage_array) != HAL_OK)
    {
        return HAL_ERROR;
    }

    return HAL_OK;
#endif
}

#if LTC_CHIP == ADBMS_CHIP_6830B
// Each chip's die temperature, see batt_get_die_temp
static float dieTempLatest[NUM_DEVICES];
static float dieTempHighest[NUM_DEVICES];
static bool dieTempRead[NUM_DEVICES];

/*
 * Reads every chip's die temperature (ADAX of ITMP, then status A). A failed read or a reset value just leaves the
 * previous reading and hot state.
 * A chip at DIE_TEMP_HOT_C or above stops balancing until it's back below DIE_TEMP_COOL_C (isBalanceHeldOff). This
 * runs while the battery task has balancing paused for the measurements, so resumeBalance right after already
 * leaves that chip's cells off
 */
static void readDieTemps(void)
{
    static uint8_t stata[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE];

    if (batt_spi_wakeup(false) != HAL_OK || clearAndStartConversion(ADAX_ITMP) != HAL_OK) {
        return;
    }
    waitForAuxConversion();
    if (batt_spi_wakeup(false) != HAL_OK || batt_read_rdstata(stata) != HAL_OK) {
        return;
    }

    for (int board = 0; board < NUM_BOARDS; board++) {
        for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
            const int dev = board * NUM_LTC_CHIPS_PER_BOARD + chip;
            // Bytes 2-3, LSB first. 0x7FFF after power up or sleep, 0x8000 after CLRAUX: not converted
            const int16_t code = (int16_t)(((uint16_t)stata[board][chip][3] << 8) | stata[board][chip][2]);
            if (code == ADC_RESET_CODE || code == INT16_MAX) {
                continue;
            }
            // Temperature = (ITMP * 150 uV + 1.5 V) / 7.5 mV/C - 273 C = ITMP * 0.02 - 73 C (Table 105)
            const float temp = (code * 0.02f) - 73.0f;
            dieTempLatest[dev] = temp;
            if (!dieTempRead[dev] || temp > dieTempHighest[dev]) {
                dieTempHighest[dev] = temp;
            }
            dieTempRead[dev] = true;

            if (!dieTempHot[dev] && temp >= DIE_TEMP_HOT_C) {
                ERROR_PRINT("WARN: AMS board %d chip %d die at %.1f C, no balancing on it until below %.0f C\n",
                            board, chip, temp, DIE_TEMP_COOL_C);
                dieTempHot[dev] = true;
            } else if (dieTempHot[dev] && temp < DIE_TEMP_COOL_C) {
                ERROR_PRINT("AMS board %d chip %d die back down to %.1f C, balancing allowed again\n", board, chip,
                            temp);
                dieTempHot[dev] = false;
            }
        }
    }
}

bool batt_get_die_temp(int dev, float *latest, float *highest)
{
    if (dev < 0 || dev >= NUM_DEVICES || !dieTempRead[dev]) {
        return false;
    }
    *latest = dieTempLatest[dev];
    *highest = dieTempHighest[dev];
    return true;
}

void batt_format_die_temps(char *buf, size_t len)
{
    size_t used = 0;

    if (len == 0) {
        return;
    }
    buf[0] = '\0';
    for (int dev = 0; dev < NUM_DEVICES && used < len; dev++) {
        // A board's chips are separated by a space, boards by " | "
        const char *sep = (dev == 0) ? "" : (dev % NUM_LTC_CHIPS_PER_BOARD == 0) ? " | " : " ";
        // Not isBalanceHeldOff, which can change the hold-off state
        const char *heldOff = (balanceHeldOff[dev] || dieTempHot[dev]) ? "*" : "";
        const int written = dieTempRead[dev]
                                ? snprintf(buf + used, len - used, "%s%.0f%s", sep, dieTempLatest[dev], heldOff)
                                : snprintf(buf + used, len - used, "%s--%s", sep, heldOff);
        if (written < 0) {
            break;
        }
        used += (size_t)written;
    }
}
#endif

HAL_StatusTypeDef batt_read_cell_voltages_and_temps(float *cell_voltage_array, float *cell_temp_array){

    if (batt_read_cell_voltages(cell_voltage_array) != HAL_OK) {
        return HAL_ERROR;
    }
    if (batt_read_cell_temps(cell_temp_array) != HAL_OK) {
        ERROR_PRINT("Failed to read cell temperatures\n");
        return HAL_ERROR;
    }

#if LTC_CHIP == ADBMS_CHIP_6830B
    // After the thermistor sweep. Never fails this read
    readDieTemps();
#endif

    return HAL_OK;
}

float float_abs(float x)
{
    if (x<0) {
        return (-1*x);
    } else {
        return x;
    }
}

void addCellVoltages(float *cell_voltages, float *cell_voltages_average)
{
    for (int i = 0; i < CELLS_PER_BOARD * NUM_BOARDS; i++) {
        cell_voltages_average[i] += cell_voltages[i];
    }
}

void divideCellVoltages(float *cell_voltages_average, unsigned int num_readings)
{
    for (int i = 0; i < CELLS_PER_BOARD * NUM_BOARDS; i++) {
        cell_voltages_average[i] /= num_readings;
    }
}

// Arrays to use with open wire test
float cell_voltages_single_reading[CELLS_PER_BOARD * NUM_BOARDS];

// The readings the open wire test compares
typedef enum {
    OPEN_WIRE_PASS_C = 0,  // C-ADC
    OPEN_WIRE_PASS_S_EVEN, // S-ADC with the open wire switches on for even channels
    OPEN_WIRE_PASS_S_ODD,  // S-ADC with the open wire switches on for odd channels
    NUM_OPEN_WIRE_PASSES
} open_wire_pass_t;

#if LTC_CHIP == ADBMS_CHIP_6830B
static const ltc_command_t OPEN_WIRE_PASS_COMMANDS[NUM_OPEN_WIRE_PASSES] = { ADCV, ADSV_OW_EVEN, ADSV_OW_ODD };
#endif

// Waits for an open wire pass's conversion: about 1 ms for the C-ADC, 8 ms for the S-ADC
static void waitForOpenWirePassConversion(open_wire_pass_t pass)
{
    if (pass == OPEN_WIRE_PASS_C) {
        vTaskDelay(VOLTAGE_MEASURE_DELAY_MS);
        delay_us(VOLTAGE_MEASURE_DELAY_EXTRA_US);
    } else {
        waitForSAdcConversion();
    }
}

// Perform open wire test cell voltage reading for one pass
// Sums num_readings voltages into cell_voltages to account for noise; the caller divides.
HAL_StatusTypeDef performOpenCircuitTestReading(float *cell_voltages, open_wire_pass_t pass,
                                                unsigned int num_readings)
{
    if (num_readings <= 0) {
        return HAL_ERROR;
    }

    for (int i = 0; i < num_readings; i++) {
        if (batt_spi_wakeup(false /* not sleeping*/)) {
            return HAL_ERROR;
        }

        #if LTC_CHIP == LTC_CHIP_6804 || LTC_CHIP == LTC_CHIP_6812
        if (batt_broadcast_command(pass == OPEN_WIRE_PASS_C ? ADOW_UP : ADOW_DOWN) != HAL_OK) {
            return HAL_ERROR;
        }
        #elif LTC_CHIP == ADBMS_CHIP_6830B
        if (clearAndStartConversion(OPEN_WIRE_PASS_COMMANDS[pass]) != HAL_OK) {
            return HAL_ERROR;
        }
        #endif

        waitForOpenWirePassConversion(pass);

		if (batt_spi_wakeup(false /* not sleeping*/))
		{
			return HAL_ERROR;
		}

        #if LTC_CHIP == ADBMS_CHIP_6830B
        if (pass != OPEN_WIRE_PASS_C) {
            if (batt_read_ADSV(cell_voltages_single_reading) != HAL_OK) {
                return HAL_ERROR;
            }
        } else
        #endif
        {
            if (batt_readBackCellVoltage(cell_voltages_single_reading, OPEN_WIRE) != HAL_OK) {
                return HAL_ERROR;
            }
        }

		addCellVoltages(cell_voltages_single_reading, cell_voltages);
    }

    return HAL_OK;
}

// Cells with bleed resistors removed. 0-based, so battInfo's cell number minus 1
// S-ADC measures through the discharge path so the
// ADCV/ADSV ratio check will not work on these cells, and they can't be balanced
// Empty since the rev C AMS boards: every cell has its bleed resistor
static const uint8_t NO_DISCHARGE_CELLS[] = {};

bool batt_cell_can_discharge(int cell) {
    if (!NO_DISCHARGE_CELLS_ENABLED) {
        return true;
    }
    for (size_t i = 0; i < sizeof(NO_DISCHARGE_CELLS) / sizeof(NO_DISCHARGE_CELLS[0]); i++) {
        if (NO_DISCHARGE_CELLS[i] == cell) {
            return false;
        }
    }
    return true;
}

// Cells on either side of a high-resistance sense tap. 0-based, so battInfo's cell number minus 1
// Draining them displaces the tap for longer than the balance pause, so never balance them
// Empty since the rev C AMS boards
static const uint8_t DO_NOT_BALANCE_CELLS[] = {};

bool batt_cell_can_balance(int cell) {
    if (!batt_cell_can_discharge(cell)) {
        return false;
    }
#if LTC_CHIP == ADBMS_CHIP_6830B
    if (isBalanceHeldOff(cell / CELLS_PER_BOARD, (cell % CELLS_PER_BOARD) / CELLS_PER_CHIP)) {
        return false;
    }
#endif
    if (!DO_NOT_BALANCE_CELLS_ENABLED) {
        return true;
    }
    for (size_t i = 0; i < sizeof(DO_NOT_BALANCE_CELLS) / sizeof(DO_NOT_BALANCE_CELLS[0]); i++) {
        if (DO_NOT_BALANCE_CELLS[i] == cell) {
            return false;
        }
    }
    return true;
}

#if LTC_CHIP == ADBMS_CHIP_6830B
#if OPEN_WIRE_LOG_ENABLED
// Each cell's open wire ratios over the battery task's tests, see batt_get_open_wire_log
static float openWireOnLowest[NUM_VOLTAGE_CELLS];
static float openWireOnHighest[NUM_VOLTAGE_CELLS];
static float openWireOffLowest[NUM_VOLTAGE_CELLS];
static float openWireOffHighest[NUM_VOLTAGE_CELLS];
static uint32_t openWireStrays[NUM_VOLTAGE_CELLS];
static uint32_t openWireTests = 0;

// Information only. Logs failing tests too, but it's for the passing ones: a tap that goes high resistance for a
// moment shows here as a stray long before it fails a test
static void logOpenWireTest(const float *c, const float *sEvenOn, const float *sOddOn)
{
    if (openWireTests == 0) {
        for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++) {
            openWireOnLowest[cell] = INFINITY;
            openWireOnHighest[cell] = -INFINITY;
            openWireOffLowest[cell] = INFINITY;
            openWireOffHighest[cell] = -INFINITY;
            openWireStrays[cell] = 0;
        }
    }
    for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++) {
        float on, off;
        if (!batt_cell_can_discharge(cell) || !batt_open_wire_ratios(cell, c[cell], sEvenOn[cell], sOddOn[cell], &on, &off)) {
            continue;
        }
        openWireOnLowest[cell] = fminf(openWireOnLowest[cell], on);
        openWireOnHighest[cell] = fmaxf(openWireOnHighest[cell], on);
        openWireOffLowest[cell] = fminf(openWireOffLowest[cell], off);
        openWireOffHighest[cell] = fmaxf(openWireOffHighest[cell], off);
        if (float_abs(on - OPEN_WIRE_HEALTHY_ON_RATIO) > OPEN_WIRE_STRAY_RATIO
            || float_abs(off - OPEN_WIRE_HEALTHY_OFF_RATIO) > OPEN_WIRE_STRAY_RATIO) {
            openWireStrays[cell]++;
        }
    }
    openWireTests++;
}
#endif

bool batt_get_open_wire_log(int cell, float *onLowest, float *onHighest, float *offLowest, float *offHighest,
                            uint32_t *strays)
{
#if OPEN_WIRE_LOG_ENABLED
    // A cell whose C read 0 V in every test has nothing logged
    if (cell < 0 || cell >= NUM_VOLTAGE_CELLS || openWireTests == 0 || openWireOnLowest[cell] > openWireOnHighest[cell]) {
        return false;
    }
    *onLowest = openWireOnLowest[cell];
    *onHighest = openWireOnHighest[cell];
    *offLowest = openWireOffLowest[cell];
    *offHighest = openWireOffHighest[cell];
    *strays = openWireStrays[cell];
    return true;
#else
    (void)cell;
    (void)onLowest;
    (void)onHighest;
    (void)offLowest;
    (void)offHighest;
    (void)strays;
    return false;
#endif
}

uint32_t batt_get_open_wire_log_tests(void)
{
#if OPEN_WIRE_LOG_ENABLED
    return openWireTests;
#else
    return 0;
#endif
}

void batt_reset_open_wire_log(void)
{
#if OPEN_WIRE_LOG_ENABLED
    openWireTests = 0;
#endif
}
#endif

HAL_StatusTypeDef checkForOpenCircuit(bool *readFailed)
{
    *readFailed = false;

    // Perform averaging of multiple voltage readings to account for potential
    // bad connections to AMS boards that causes noise. Static, since three of these don't fit the task's stack
    static float cell_voltages_pass[NUM_OPEN_WIRE_PASSES][CELLS_PER_BOARD * NUM_BOARDS];
    memset(cell_voltages_pass, 0, sizeof(cell_voltages_pass));

	float last_IBus = 0.0f;
	// If we can't get it from the IBus queue, skip the check
	bool skip_IBus_check = (getIBus(&last_IBus) != HAL_OK);

    for (int pass = 0; pass < NUM_OPEN_WIRE_PASSES; pass++) {
        if (performOpenCircuitTestReading(cell_voltages_pass[pass], (open_wire_pass_t)pass,
                                          NUM_OPEN_WIRE_TEST_VOLTAGE_READINGS)
            != HAL_OK)
        {
            *readFailed = true;
            return HAL_ERROR;
        }
        divideCellVoltages(cell_voltages_pass[pass], NUM_OPEN_WIRE_TEST_VOLTAGE_READINGS);
    }

    float curr_IBus = 0.0f;
	skip_IBus_check |= (getIBus(&curr_IBus) != HAL_OK);
	if (!skip_IBus_check)
	{
		float IBus_error = float_abs(last_IBus - curr_IBus);
		if (IBus_error > OPEN_WIRE_IBUS_TOLERANCE_A)
		{
			// Open Wire check only really works if IBus is constant
			DEBUG_PRINT("Sharp IBus spike over > %f A, at %f A\n", OPEN_WIRE_IBUS_TOLERANCE_A, IBus_error);
			return HAL_OK;
		}
	}

#if LTC_CHIP == ADBMS_CHIP_6830B && OPEN_WIRE_LOG_ENABLED
    logOpenWireTest(cell_voltages_pass[OPEN_WIRE_PASS_C], cell_voltages_pass[OPEN_WIRE_PASS_S_EVEN],
                    cell_voltages_pass[OPEN_WIRE_PASS_S_ODD]);
#endif

    int numFailed = 0;

    for (int cell = 0; cell < NUM_VOLTAGE_CELLS; cell++)
    {
        const float c = cell_voltages_pass[OPEN_WIRE_PASS_C][cell];
        const float sEvenOn = cell_voltages_pass[OPEN_WIRE_PASS_S_EVEN][cell];
        const float sOddOn = cell_voltages_pass[OPEN_WIRE_PASS_S_ODD][cell];
        const char *reason = batt_open_wire_reason(cell, c, sEvenOn, sOddOn);
        if (reason == NULL) {
            continue;
        }
        numFailed++;
        if (numFailed <= MAX_OPEN_WIRE_PRINTS) {
            ERROR_PRINT("Cell %d open wire: %s (C %.4f, S even %.4f, S odd %.4f)\n", cell, reason, c, sEvenOn, sOddOn);
        }
    }
    if (numFailed > MAX_OPEN_WIRE_PRINTS) {
        ERROR_PRINT("%d more cells failed the open wire test\n", numFailed - MAX_OPEN_WIRE_PRINTS);
    }

    return numFailed > 0 ? HAL_ERROR : HAL_OK;
}

bool batt_open_wire_ratios(int cell, float c, float sEvenOn, float sOddOn, float *switchOn, float *switchOff)
{
    if (float_abs(c) < OPEN_WIRE_MIN_DIVISOR_V) {
        return false;
    }
    // The datasheet numbers each chip's channels from 1, so the even channels are the odd 0-based cells
    const bool evenChannel = ((cell % CELLS_PER_CHIP) % 2) == 1;
    // No abs(): a negative ratio is a wiring fault too
    *switchOn = (evenChannel ? sEvenOn : sOddOn) / c;
    *switchOff = (evenChannel ? sOddOn : sEvenOn) / c;
    return true;
}

/*
 * Same per cell criteria as checkForOpenCircuit. Returns NULL if the cell looks connected, otherwise why it looks open.
 * Cells in NO_DISCHARGE_CELLS can't be judged by their S-ADC readings, so they only get the C-ADC check
 */
const char *batt_open_wire_reason(int cell, float c, float sEvenOn, float sOddOn)
{
    if (float_abs(c) < OPEN_WIRE_MIN_DIVISOR_V) {
        return "C at 0 V";
    }
    if (c < OPEN_SUPPLY_TAP_MAX_V && cell % CELLS_PER_CHIP == 0) {
        return "chip's ground tap is open";
    }
    if (c < OPEN_SUPPLY_TAP_MAX_V && cell % CELLS_PER_CHIP == CELLS_PER_CHIP - 1) {
        return "chip's supply tap is open";
    }
    if (!batt_cell_can_discharge(cell)) {
        return NULL;
    }

    float ratioSwitchOn, ratioSwitchOff;
    batt_open_wire_ratios(cell, c, sEvenOn, sOddOn, &ratioSwitchOn, &ratioSwitchOff);
    if (c > STUCK_SWITCH_MIN_CELL_V && float_abs(ratioSwitchOn) < STUCK_SWITCH_MAX_RATIO
        && float_abs(ratioSwitchOff) < STUCK_SWITCH_MAX_RATIO) {
        return "switch stuck on, unplug the board";
    }
    if (ratioSwitchOn < OPEN_WIRE_SWITCH_ON_RATIO_MIN || ratioSwitchOn > OPEN_WIRE_SWITCH_ON_RATIO_MAX) {
        return "switch-on S/C out of range";
    }
    if (ratioSwitchOff < OPEN_WIRE_SWITCH_OFF_RATIO_MIN || ratioSwitchOff > OPEN_WIRE_SWITCH_OFF_RATIO_MAX) {
        return "switch-off S/C out of range";
    }
    return NULL;
}

#if LTC_CHIP == ADBMS_CHIP_6830B
/*
 * Open wire readings that don't need every configured board to answer, e.g. one segment on the bench with
 * NUM_SEGMENTS 5. Averages the C-ADC and both S-ADC open wire passes like checkForOpenCircuit, and deviceOk[dev] is
 * false for any device that didn't answer. Judge the readings with batt_open_wire_reason
 */
HAL_StatusTypeDef batt_open_wire_scan(bool deviceOk[NUM_DEVICES], float *c, float *sEvenOn, float *sOddOn)
{
    // Own buffer, so this doesn't share cell_voltages_single_reading with the battery task
    static float singleReading[NUM_VOLTAGE_CELLS];
    float *sums[NUM_OPEN_WIRE_PASSES] = { c, sEvenOn, sOddOn };

    for (int pass = 0; pass < NUM_OPEN_WIRE_PASSES; pass++) {
        memset(sums[pass], 0, sizeof(float) * NUM_VOLTAGE_CELLS);
    }
    for (int dev = 0; dev < NUM_DEVICES; dev++) {
        deviceOk[dev] = true;
    }

    // The chips may have been asleep and lost their config and reference, e.g. once the battery task stops on a fault
    if (batt_spi_wakeup(true) != HAL_OK || batt_write_config() != HAL_OK) {
        return HAL_ERROR;
    }
    vTaskDelay(pdMS_TO_TICKS(5)); // Reference power up

    for (int pass = 0; pass < NUM_OPEN_WIRE_PASSES; pass++) {
        const bool cAdc = (pass == OPEN_WIRE_PASS_C);
        for (int reading = 0; reading < NUM_OPEN_WIRE_TEST_VOLTAGE_READINGS; reading++) {
            if (batt_spi_wakeup(false) != HAL_OK || clearAndStartConversion(OPEN_WIRE_PASS_COMMANDS[pass]) != HAL_OK) {
                return HAL_ERROR;
            }
            waitForOpenWirePassConversion((open_wire_pass_t)pass);

            bool readOk[NUM_DEVICES];
            memset(singleReading, 0, sizeof(singleReading));
            if (batt_read_cell_results_partial(cAdc, singleReading, readOk) != HAL_OK) {
                return HAL_ERROR;
            }
            for (int dev = 0; dev < NUM_DEVICES; dev++) {
                deviceOk[dev] = deviceOk[dev] && readOk[dev];
            }
            addCellVoltages(singleReading, sums[pass]);
        }
        divideCellVoltages(sums[pass], NUM_OPEN_WIRE_TEST_VOLTAGE_READINGS);
    }

    return HAL_OK;
}

/*
 * The chips set these flags by themselves, and they stay set until cleared:
 * - CSxFLT (status C): the redundant ADCV (RD = 1) in batt_read_cell_voltages found a cell's C-ADC and S-ADC results
 *   differing by more than CTH
 * - CxOV/CxUV (status D): a C-ADC conversion was beyond VOV/VUV, a backstop to the software limits
 * Both are read here and then cleared. Every flag of one chip is printed on one line, bit n being the chip's cell n
 */
HAL_StatusTypeDef batt_check_diagnostic_flags(bool *readFailed)
{
    static uint8_t statc[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE];
    static uint8_t statd[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE];
    *readFailed = false;

    if (batt_spi_wakeup(false) != HAL_OK || batt_read_rdstatc(statc) != HAL_OK || batt_read_rdstatd(statd) != HAL_OK) {
        *readFailed = true;
        return HAL_ERROR;
    }

    HAL_StatusTypeDef ret = HAL_OK;
    for (int board = 0; board < NUM_BOARDS; board++) {
        for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
            const int firstCell = board * CELLS_PER_BOARD + chip * CELLS_PER_CHIP;
            uint16_t csMismatch = 0;
            uint16_t overvoltage = 0;
            uint16_t undervoltage = 0;

            // Reset since batt_recover_reset_chips last ran: its flags are back at their defaults (all set), so they
            // mean nothing. The next pass restores it
            if (GETBIT(statc[board][chip][RDSTATC_STER5_IDX], RDSTATC_SLEEP_BIT)) {
                continue;
            }

            // Only the wired cells. Each status D byte holds 4 cells, UV in the even bit and OV in the odd bit
            for (int c = 0; c < CELLS_PER_CHIP; c++) {
                // S-ADC readings of a cell without its discharge path aren't comparable
                if (GETBIT(statc[board][chip][c / 8], c % 8) && batt_cell_can_discharge(firstCell + c)) {
                    csMismatch |= (1u << c);
                }
                if (GETBIT(statd[board][chip][c / 4], (c % 4) * 2 + 1)) {
                    overvoltage |= (1u << c);
                }
                if (GETBIT(statd[board][chip][c / 4], (c % 4) * 2)) {
                    undervoltage |= (1u << c);
                }
            }

            if (csMismatch || overvoltage || undervoltage) {
                ERROR_PRINT("AMS board %d chip %d (cells %d-%d): C/S mismatch 0x%04X, HW OV 0x%04X, HW UV 0x%04X\n",
                            board, chip, firstCell, firstCell + CELLS_PER_CHIP - 1,
                            csMismatch, overvoltage, undervoltage);
            }
            // Only the kinds of flag set to fault, the rest are just the print above
            if ((CS_MISMATCH_FAULT_ENABLED && csMismatch) || (HW_OV_FAULT_ENABLED && overvoltage)
                || (HW_UV_FAULT_ENABLED && undervoltage)) {
                ret = HAL_ERROR;
            }
        }
    }

    if (batt_clear_cs_flags() != HAL_OK || batt_clear_ovuv_flags() != HAL_OK) {
        // A flag that was set is still reported as one
        if (ret == HAL_OK) {
            *readFailed = true;
        }
        return HAL_ERROR;
    }
    return ret;
}

/// Times each chip has reset since boot, for the prints
static uint32_t chipResetCount[NUM_DEVICES];
/// Set when a chip's reset is reported, cleared once its SLEEP flag reads clear, so a reset whose restore fails or
/// doesn't take is reported once and not again every pass while it's retried
static bool chipResetReported[NUM_DEVICES];
/// Set once a failed restore is reported, cleared when a restore takes, so a restore failing every pass prints once
static bool restoreFailReported = false;

/// Restore attempts per pass before leaving it to the next pass
#define RESET_RESTORE_ATTEMPTS 2

/*
 * Writes the configuration and PWM registers back to every chip, checks the configuration took, and only then clears
 * the flags. Nothing answers a write, and one sent just after the chips wake from sleep can be lost: at start up the
 * first config read back can be the reset default, and after a sleep a lost write left the chips in standby with the
 * reference off, so every single shot C-ADC conversion finished too late to be read and read back 0x8000. While the
 * configuration hasn't taken, the SLEEP flags stay set, so the next pass restores the chips again
 */
static HAL_StatusTypeDef restoreResetChips(void)
{
    if (batt_write_config() != HAL_OK || batt_write_config_pwm() != HAL_OK) {
        return HAL_ERROR;
    }
    // The clears only work once the reference is back up
    vTaskDelay(pdMS_TO_TICKS(T_REFUP_MS) + 1);
    if (batt_spi_wakeup(false) != HAL_OK || batt_check_config_written() != HAL_OK) {
        return HAL_ERROR;
    }
    if (batt_clear_cs_flags() != HAL_OK || batt_clear_ovuv_flags() != HAL_OK || batt_clear_reset_flags() != HAL_OK) {
        return HAL_ERROR;
    }
    return HAL_OK;
}

/*
 * A chip that power cycled or slept (a brown-out from a connector bounce, a thermal shutdown, or no valid command for
 * about 2 s) comes back with every register at its default: reference off, CTH, VOV/VUV, MUX and discharge settings
 * gone, and all its flags set. Its SLEEP flag says so. Writing the configuration and PWM registers again restores it,
 * every chip getting its current settings, and its flags are cleared once the reference is back up and the
 * configuration reads back right (restoreResetChips). That also clears flags the other chips set since the last flag
 * check, but only on a pass where a chip reset.
 * A chip that shut down from heat gets its balancing turned off first and held off for
 * THERMAL_SHUTDOWN_BALANCE_HOLD_OFF_MS, so restoring it doesn't heat it straight into another shutdown.
 * The resets are printed after the restore, since a burst of prints can stall this task for longer than the isoSPI
 * ports stay up. resets[dev] is only set the pass a reset is first seen
 */
HAL_StatusTypeDef batt_recover_reset_chips(chip_reset_t resets[NUM_DEVICES])
{
    static uint8_t statc[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE];
    for (int dev = 0; dev < NUM_DEVICES; dev++) {
        resets[dev] = CHIP_NOT_RESET;
    }
    if (batt_spi_wakeup(false) != HAL_OK || batt_read_rdstatc(statc) != HAL_OK) {
        return HAL_ERROR;
    }

    bool anyReset = false;
    for (int board = 0; board < NUM_BOARDS; board++) {
        for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
            const uint8_t flags = statc[board][chip][RDSTATC_STER5_IDX];
            const int dev = board * NUM_LTC_CHIPS_PER_BOARD + chip;
            if (!GETBIT(flags, RDSTATC_SLEEP_BIT)) {
                chipResetReported[dev] = false;
                continue;
            }
            // Restore it again whatever happens, but report the reset only once
            anyReset = true;
            if (chipResetReported[dev]) {
                continue;
            }
            chipResetReported[dev] = true;
            chipResetCount[dev]++;

            if (GETBIT(flags, RDSTATC_THERMAL_SHUTDOWN_BIT)) {
                // Before the restore, so its PWM write turns this chip's balancing off
                resets[dev] = CHIP_THERMAL_SHUTDOWN;
                balanceHeldOff[dev] = true;
                balanceHeldOffTick[dev] = xTaskGetTickCount();
                for (int cell = 0; cell < CELLS_PER_CHIP; cell++) {
                    batt_unset_balancing_cell(board, chip, cell);
                }
            } else {
                resets[dev] = CHIP_RESET;
            }
        }
    }
    if (!anyReset) {
        return HAL_OK;
    }

    HAL_StatusTypeDef ret = HAL_ERROR;
    for (int attempt = 0; attempt < RESET_RESTORE_ATTEMPTS && ret != HAL_OK; attempt++) {
        ret = restoreResetChips();
    }

    for (int dev = 0; dev < NUM_DEVICES; dev++) {
        const int board = dev / NUM_LTC_CHIPS_PER_BOARD;
        const int chip = dev % NUM_LTC_CHIPS_PER_BOARD;
        if (resets[dev] == CHIP_THERMAL_SHUTDOWN) {
            ERROR_PRINT("WARN: AMS board %d chip %d thermal shutdown, restoring it, no balancing for %lu s\n",
                        board, chip, THERMAL_SHUTDOWN_BALANCE_HOLD_OFF_MS / 1000UL);
        } else if (resets[dev] == CHIP_RESET) {
            ERROR_PRINT("WARN: AMS board %d chip %d power cycled or slept, restoring it\n", board, chip);
        } else {
            continue;
        }
        ERROR_PRINT("AMS board %d chip %d: %lu resets since boot\n", board, chip, (unsigned long)chipResetCount[dev]);
    }

    if (ret != HAL_OK) {
        if (!restoreFailReported) {
            ERROR_PRINT("WARN: AMS chips' restore didn't take after %d tries, retrying next pass\n",
                        RESET_RESTORE_ATTEMPTS);
            restoreFailReported = true;
        }
    } else if (restoreFailReported) {
        ERROR_PRINT("AMS chips restored\n");
        restoreFailReported = false;
    }
    return ret;
}

bool batt_get_cs_diff(int cell, float *latest, float *lowest, float *highest)
{
#if CS_DIFF_LOG_ENABLED
    if (cell < 0 || cell >= NUM_VOLTAGE_CELLS || csDiffSamples == 0) {
        return false;
    }
    *latest = csDiffLatest[cell];
    *lowest = csDiffLowest[cell];
    *highest = csDiffHighest[cell];
    return true;
#else
    (void)cell;
    (void)latest;
    (void)lowest;
    (void)highest;
    return false;
#endif
}

uint32_t batt_get_cs_diff_samples(int *worstCell)
{
    *worstCell = -1;
#if CS_DIFF_LOG_ENABLED
    float worst = 0.0f;
    for (int cell = 0; csDiffSamples > 0 && cell < NUM_VOLTAGE_CELLS; cell++) {
        const float largest = fmaxf(float_abs(csDiffLowest[cell]), float_abs(csDiffHighest[cell]));
        if (*worstCell < 0 || largest > worst) {
            worst = largest;
            *worstCell = cell;
        }
    }
    return csDiffSamples;
#else
    return 0;
#endif
}

void batt_reset_cs_diff(void)
{
#if CS_DIFF_LOG_ENABLED
    csDiffSamples = 0;
#endif
}
#endif

// Need to write config after
HAL_StatusTypeDef batt_balance_cell(int cell)
{
    if (c_assert(cell < NUM_VOLTAGE_CELLS))
    {
        DEBUG_PRINT("Tried to balance a cell out of range (needs to be < %u)\r\n", NUM_VOLTAGE_CELLS);
        return HAL_ERROR;
    }

    int boardIdx = cell / CELLS_PER_BOARD;
    int chipIdx = (cell % CELLS_PER_BOARD) / CELLS_PER_CHIP;
    int amsCellIdx = cell % CELLS_PER_CHIP;

#if LTC_CHIP == ADBMS_CHIP_6830B
    // Covers every way of turning balancing on, resumeBalance and the CLI included
    if (isBalanceHeldOff(boardIdx, chipIdx)) {
        return HAL_OK;
    }
#endif

    batt_set_balancing_cell(boardIdx, chipIdx, amsCellIdx, BALANCE_PWM_DUTY_MAX);

    return HAL_OK;
}

HAL_StatusTypeDef batt_stop_balance_cell(int cell)
{
    if (c_assert(cell < NUM_VOLTAGE_CELLS))
    {
        return HAL_ERROR;
    }

    int boardIdx = cell / CELLS_PER_BOARD;
    int chipIdx = (cell % CELLS_PER_BOARD) / CELLS_PER_CHIP;
    int amsCellIdx = cell % CELLS_PER_CHIP;

    batt_unset_balancing_cell(boardIdx, chipIdx, amsCellIdx);

    return HAL_OK;
}

// Need to read config first
bool batt_is_cell_balancing(int cell)
{
    if (c_assert(cell < NUM_VOLTAGE_CELLS))
    {
        return false;
    }

    int boardIdx = cell / CELLS_PER_BOARD;
    int chipIdx = (cell % CELLS_PER_BOARD) / CELLS_PER_CHIP;
    int amsCellIdx = cell - (boardIdx * CELLS_PER_BOARD + chipIdx * CELLS_PER_CHIP);

    return batt_get_balancing_cell_state(boardIdx, chipIdx, amsCellIdx);
}

HAL_StatusTypeDef batt_unset_balancing_all_cells(void)
{
    for (int board = 0; board < NUM_BOARDS; board++) {
    	for(int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			for (int cell = 0; cell < CELLS_PER_CHIP; cell++) {
				batt_unset_balancing_cell(board, chip, cell);
			}
		}
    }

    return HAL_OK;
}

HAL_StatusTypeDef batt_write_balancing_config(void)
{
    if (batt_write_config_pwm() != HAL_OK) {
        ERROR_PRINT("batt_write_config_pwm: WRPWM A/B failed\n");
        return HAL_ERROR;
    }

    if (batt_write_config() != HAL_OK) {
        ERROR_PRINT("batt_write_config: WRCFGA/B failed\n");
        return HAL_ERROR;
    }

    return HAL_OK;
}

HAL_StatusTypeDef batt_set_disharge_timer(DischargeTimerLength length)
{
    if (length >= INVALID_DT_TIME) {
        return HAL_ERROR;
    }
	
    return batt_config_discharge_timer(length);

}
