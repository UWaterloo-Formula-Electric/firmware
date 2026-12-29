/* Owen Brake - May 2021
 * This is an interface which all the ltc chip drivers will use as a sort of prototype
 * The idea is that we are somewhat often changing LTC chip version so this is a way to just abstract away some things
 * The current implemented chips are: LTC6812, LTC6804
 * */

#ifndef LTC_CHIP_INTERFACE_H
#define LTC_CHIP_INTERFACE_H
#include "ltc_common.h"
#include "ams_chain.h"
#include "ltc_chip.h"

typedef enum ltc_command_t {
	ADCV = 0,
	ADAX,
	ADOW_UP,
	ADOW_DOWN,
	ADSTAT,
	ADAX_UP,
	ADAX_DOWN,
	ADAX2,
	ADSV,
	ADCV_RD,      // ADCV with RD = 1: C-ADC and S-ADC together, compared against CTH (ADBMS6830)
	ADSV_OW_EVEN, // ADSV with the open wire switches on for even channels (ADBMS6830)
	ADSV_OW_ODD,  // ADSV with the open wire switches on for odd channels (ADBMS6830)
	CLEAR_CELL_RESULTS, // CLRCELL: C-ADC results to 0x8000 (ADBMS6830)
	CLEAR_S_RESULTS,    // CLRSPIN: S-ADC results to 0x8000 (ADBMS6830)
	CLEAR_AUX_RESULTS,  // CLRAUX: AUX (GPIO) results and status A/B to 0x8000 (ADBMS6830)
	ADAX_ITMP           // ADAX of the internal die temperature, result in status A (ADBMS6830)
} ltc_command_t;

typedef enum voltage_operation_t {
	OPEN_WIRE = 0,
	POLL_VOLTAGE = 1,
} voltage_operation_t;

typedef struct open_wire_failure_t {
	bool occurred: 1;
	uint8_t num_times_consec : 2;
} open_wire_failure_t;

void batt_init_chip_configs(void);
void batt_init_chip_configs_pwm(void);
HAL_StatusTypeDef batt_write_config(void);
HAL_StatusTypeDef batt_write_config_pwm(void);
HAL_StatusTypeDef batt_verify_config(void);
HAL_StatusTypeDef batt_readBackCellVoltage(float *cell_voltage_array, voltage_operation_t voltage_operation);
void batt_set_temp_config(size_t channel);
HAL_StatusTypeDef batt_broadcast_command(ltc_command_t curr_command); 
HAL_StatusTypeDef batt_read_thermistors(size_t channel, float *cell_temp_array);
void batt_set_balancing_cell (int board, int chip, int cell, uint8_t pwm);
void batt_unset_balancing_cell(int board, int chip, int cell);
bool batt_get_balancing_cell_state(int board, int chip, int cell);
HAL_StatusTypeDef batt_config_discharge_timer(DischargeTimerLength length);
HAL_StatusTypeDef batt_read_config(uint8_t configA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE], uint8_t configB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE]);
#if LTC_CHIP == ADBMS_CHIP_6830B
/* Reads config A and B back from every chip and checks the bits batt_verify_config checks (reference on, CTH, OV/UV
 * thresholds) match what was written. Prints only the first mismatch, and doesn't wait for the reference */
HAL_StatusTypeDef batt_check_config_written(void);
HAL_StatusTypeDef batt_read_config_ADSV(
	uint8_t adsv_a[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_b[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_c[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_d[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_e[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_f[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE]);
/* After ADSV conversion: read RDSVA..F into cell_voltage_array (same global indexing as batt_readBackCellVoltage). */
HAL_StatusTypeDef batt_read_ADSV(float *cell_voltage_array);
/* After ADCV: read the averaged C-ADC results RDACA..E (the average of 8 conversions) into cell_voltage_array */
HAL_StatusTypeDef batt_read_averaged_cell_voltages(float *cell_voltage_array);
/* Cell results after ADCV (cAdc) or ADSV, keeping every device that answers. deviceOk[dev] is false for the rest */
HAL_StatusTypeDef batt_read_cell_results_partial(bool cAdc, float *cell_voltage_array, bool deviceOk[NUM_DEVICES]);
/* RDPWMA/RDPWMB readback: 4-bit PWM duty per cell (same nibble layout as WRPWM / batt_set_balancing_cell). */
HAL_StatusTypeDef batt_read_pwm(uint8_t pwma[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t pwmb[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE]);
int batt_pwm_duty_from_pwm_readback(int global_cell,
	const uint8_t pwma[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	const uint8_t pwmb[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE]);
HAL_StatusTypeDef batt_read_rdstata(uint8_t stata[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE]);
HAL_StatusTypeDef batt_read_rdstatc(uint8_t statc[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE]);
HAL_StatusTypeDef batt_read_rdstatd(uint8_t statd[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE]);
/* CLRFLAG for the C-ADC vs S-ADC mismatch flags (CSxFLT, status C) only, on every chip */
HAL_StatusTypeDef batt_clear_cs_flags(void);
/* CLOVUV: clears every cell OV/UV flag (status D) on every chip */
HAL_StatusTypeDef batt_clear_ovuv_flags(void);
/* CLRFLAG for the SLEEP and THSD flags (status C) only, on every chip */
HAL_StatusTypeDef batt_clear_reset_flags(void);
/* Raw ADC code of a thermistor channel's last reading (same indexing as the temps) */
int16_t batt_get_thermistor_code(int channel);
HAL_StatusTypeDef batt_read_rdstate(uint8_t state_e[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE]);
#endif


extern open_wire_failure_t open_wire_failure[NUM_BOARDS*CELLS_PER_BOARD];

#endif
