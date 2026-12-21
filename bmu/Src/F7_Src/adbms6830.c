/**
 * @file    adbms6830.c
 * @author  Mohil Kadakia
 * @brief   Module for communicating with ADBMS6830B chips on the AMS boards
 * @details Datasheet: https://www.analog.com/media/en/technical-documentation/data-sheets/adbms6830b.pdf
 *
 */

#include "ltc_chip_interface.h"
#include "string.h"

#if LTC_CHIP == ADBMS_CHIP_6830B

// Table 50 Configuration Register Group A
#define WRCFGA_BYTE0  0x00
#define WRCFGA_BYTE1  0x01

#define WRCFGB_BYTE0  0x00
#define WRCFGB_BYTE1  0x24

#define RDCFGA_BYTE0  0x00
#define RDCFGA_BYTE1  0x02

#define RDCFGB_BYTE0  0x00
#define RDCFGB_BYTE1  0x26

#define RDCVA_BYTE0  0x00
#define RDCVA_BYTE1  0x04

#define RDCVB_BYTE0  0x00
#define RDCVB_BYTE1  0x06

#define RDCVC_BYTE0  0x00
#define RDCVC_BYTE1  0x08

#define RDCVD_BYTE0  0x00
#define RDCVD_BYTE1  0x0A

#define RDCVE_BYTE0  0x00
#define RDCVE_BYTE1  0x09

#define RDCVF_BYTE0  0x00
#define RDCVF_BYTE1  0x0B

#define RDCVALL_BYTE0  0x00
#define RDCVALL_BYTE1  0x0C

#define RDACA_BYTE0  0x00
#define RDACA_BYTE1  0x44

#define RDACB_BYTE0  0x00
#define RDACB_BYTE1  0x46

#define RDACC_BYTE0  0x00
#define RDACC_BYTE1  0x48

#define RDACD_BYTE0  0x00
#define RDACD_BYTE1  0x4A

#define RDACE_BYTE0  0x00
#define RDACE_BYTE1  0x49

#define RDACF_BYTE0  0x00
#define RDACF_BYTE1  0x4B

#define RDACALL_BYTE0  0x00
#define RDACALL_BYTE1  0x4C

#define RDSVA_BYTE0  0x00
#define RDSVA_BYTE1  0x03

#define RDSVB_BYTE0  0x00
#define RDSVB_BYTE1  0x05

#define RDSVC_BYTE0  0x00
#define RDSVC_BYTE1  0x07

#define RDSVD_BYTE0  0x00
#define RDSVD_BYTE1  0x0D

#define RDSVE_BYTE0  0x00
#define RDSVE_BYTE1  0x0E

#define RDSVF_BYTE0  0x00
#define RDSVF_BYTE1  0x0F

#define RDSALL_BYTE0  0x00
#define RDSALL_BYTE1  0x10

#define RDCSALL_BYTE0  0x00
#define RDCSALL_BYTE1  0x11

#define RDACSALL_BYTE0  0x00
#define RDACSALL_BYTE1  0x51

#define RDFCA_BYTE0  0x00
#define RDFCA_BYTE1  0x12

#define RDFCB_BYTE0  0x00
#define RDFCB_BYTE1  0x13

#define RDFCC_BYTE0  0x00
#define RDFCC_BYTE1  0x14

#define RDFCD_BYTE0  0x00
#define RDFCD_BYTE1  0x15

#define RDFCE_BYTE0  0x00
#define RDFCE_BYTE1  0x16

#define RDFCF_BYTE0  0x00
#define RDFCF_BYTE1  0x17

#define RDFCALL_BYTE0  0x00
#define RDFCALL_BYTE1  0x18

#define RDAUXA_BYTE0  0x00
#define RDAUXA_BYTE1  0x19

#define RDAUXB_BYTE0  0x00
#define RDAUXB_BYTE1  0x1A

#define RDAUXC_BYTE0  0x00
#define RDAUXC_BYTE1  0x1B

#define RDAUXD_BYTE0  0x00
#define RDAUXD_BYTE1  0x1F

#define RDRAXA_BYTE0  0x00
#define RDRAXA_BYTE1  0x1C

#define RDRAXB_BYTE0  0x00
#define RDRAXB_BYTE1  0x1D

#define RDRAXC_BYTE0  0x00
#define RDRAXC_BYTE1  0x1E

#define RDRAXD_BYTE0  0x00
#define RDRAXD_BYTE1  0x25

#define RDSTATA_BYTE0  0x00
#define RDSTATA_BYTE1  0x30

#define RDSTATB_BYTE0  0x00
#define RDSTATB_BYTE1  0x31

#define RDSTATC_BYTE0  0x00
#define RDSTATC_BYTE1  0x32

#define RDSTATC_ERR_BYTE0  0x00
#define RDSTATC_ERR_BYTE1  0x72

#define RDSTATD_BYTE0  0x00
#define RDSTATD_BYTE1  0x33

#define RDSTATE_BYTE0  0x00
#define RDSTATE_BYTE1  0x34

#define RDASALL_BYTE0  0x00
#define RDASALL_BYTE1  0x35

#define WRPWMA_BYTE0  0x00
#define WRPWMA_BYTE1  0x20

#define RDPWMA_BYTE0  0x00
#define RDPWMA_BYTE1  0x22

#define WRPWMB_BYTE0  0x00
#define WRPWMB_BYTE1  0x21

#define RDPWMB_BYTE0  0x00
#define RDPWMB_BYTE1  0x23

#define CMDIS_BYTE0  0x00
#define CMDIS_BYTE1  0x40

#define CMEN_BYTE0  0x00
#define CMEN_BYTE1  0x41

#define CMHB2_BYTE0  0x00
#define CMHB2_BYTE1  0x43

#define WRCMCFG_BYTE0  0x00
#define WRCMCFG_BYTE1  0x58

#define RDCMCFG_BYTE0  0x00
#define RDCMCFG_BYTE1  0x59

#define WRCMCELLT_BYTE0  0x00
#define WRCMCELLT_BYTE1  0x5A

#define RDCMCELLT_BYTE0  0x00
#define RDCMCELLT_BYTE1  0x5B

#define WRCMGPIOT_BYTE0  0x00
#define WRCMGPIOT_BYTE1  0x5C

#define RDCMGPIOT_BYTE0  0x00
#define RDCMGPIOT_BYTE1  0x5D

#define CLRCMFLAG_BYTE0  0x00
#define CLRCMFLAG_BYTE1  0x5E

#define RDCMFLAG_BYTE0  0x00
#define RDCMFLAG_BYTE1  0x5F

#define CLRCELL_BYTE0  0x07
#define CLRCELL_BYTE1  0x11

#define CLRFC_BYTE0  0x07
#define CLRFC_BYTE1  0x14

#define CLRAUX_BYTE0  0x07
#define CLRAUX_BYTE1  0x12

#define CLRSPIN_BYTE0  0x07
#define CLRSPIN_BYTE1  0x16

#define CLRFLAG_BYTE0  0x07
#define CLRFLAG_BYTE1  0x17

#define CLOVUV_BYTE0  0x07
#define CLOVUV_BYTE1  0x15

#define PLADC_BYTE0  0x07
#define PLADC_BYTE1  0x18

#define PLCADC_BYTE0  0x07
#define PLCADC_BYTE1  0x1C

#define PLSADC_BYTE0  0x07
#define PLSADC_BYTE1  0x1D

#define PLAUX_BYTE0  0x07
#define PLAUX_BYTE1  0x1E

#define PLAUX2_BYTE0  0x07
#define PLAUX2_BYTE1  0x1F

#define WRCOMM_BYTE0  0x07
#define WRCOMM_BYTE1  0x21

#define RDCOMM_BYTE0  0x07
#define RDCOMM_BYTE1  0x22

#define STCOMM_BYTE0  0x07
#define STCOMM_BYTE1  0x23

#define MUTE_BYTE0  0x00
#define MUTE_BYTE1  0x28

#define UNMUTE_BYTE0  0x00
#define UNMUTE_BYTE1  0x29

#define RDSID_BYTE0  0x00
#define RDSID_BYTE1  0x2C

#define RSTCC_BYTE0  0x00
#define RSTCC_BYTE1  0x2E

#define SNAP_BYTE0  0x00
#define SNAP_BYTE1  0x2D

#define UNSNAP_BYTE0  0x00
#define UNSNAP_BYTE1  0x2F

#define SRST_BYTE0  0x00
#define SRST_BYTE1  0x27

#define ULRR_BYTE0  0x00
#define ULRR_BYTE1  0x38

#define WRRR_BYTE0  0x00
#define WRRR_BYTE1  0x39

#define RDRR_BYTE0  0x00
#define RDRR_BYTE1  0x3A

// ADCV, ADSV, ADAX, ADAX2

// Use normal MD (7kHz), Discharge not permission, all channels
// Might have to change these values later based on desired configuration
#define ADCV_BYTE0 0x02
#define ADCV_BYTE1 0x60

// ADCV with RD = 1 (Table 50): the S-ADC converts alongside the C-ADC, and each cell's two results are compared
// against CTH. Single shot takes 8 ms
#define ADCV_RD_BYTE0 0x03
#define ADCV_RD_BYTE1 0x60

// ADSV single shot, discharge not permitted. OW[1:0] (bits 1:0) picks the open wire switches (Table 20)
#define ADSV_BYTE0 0x01
#define ADSV_BYTE1(ow) (0x68 | (ow))
#define ADSV_OW_BITS_OFF  0x0 // Normal S-ADC reading
#define ADSV_OW_BITS_EVEN 0x1 // Switches on for even channels (2, 4, ...), off for odd ones
#define ADSV_OW_BITS_ODD  0x2 // Switches on for odd channels (1, 3, ...), off for even ones

// Read from GPIO 5 (MUX output)
#define ADAX_BYTE0 0x04
#define ADAX_BYTE1(PUP) (0x15 | ((PUP)<<7))
// ADAX of the internal die temperature (CH = 10011, Table 24), result in status A bytes 2-3
#define ADAX_ITMP_BYTE1 0x53

#define ADAX2_BYTE0 0x04
#define ADAX2_BYTE1 0x00


// Table 55 Configuration Register Group A
#ifdef REFON
#undef REFON // Remove previous definition
#endif

#define REFON(en)      ((en) << 7)
#define COMM_BK(en)    ((en) << 3)
#define MUTE_ST(en)    ((en) << 4)
#define CTH(en)    ((en) << 0)
// CTH[2:0] for the C-ADC vs S-ADC comparison of ADCV with RD = 1: 6 flags cells whose readings differ by more than
// 25.05 mV (Table 102)
#define CS_COMPARE_CTH 6

// Table 56 Configuration Register Group B
#define DTMEN(en)    ((en) << 7)
#define DTRNG(en)    ((en) << 6)




open_wire_failure_t open_wire_failure[NUM_BOARDS * CELLS_PER_BOARD];
static uint8_t m_batt_configA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};
static uint8_t m_batt_configB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};
static uint8_t m_batt_configA_pwm[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};
static uint8_t m_batt_configB_pwm[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};

/* PWM register layout (Tables for WRPWMA/WRPWMB): PWMA holds PWM1..PWM12 and PWMB holds
 * PWM13..PWM16, 4-bit per PWM cell with odd-numbered cell in the low nibble. */
#define PWMB_FIRST_CELL  13
#define PWM_DUTY_MASK    0x0Fu

/* Discharge control bits in Configuration Register Group B: CFGB[4] holds DCC[8:1] and
 * CFGB[5] holds DCC[16:9]. The PWM duty registers only modulate the discharge switch, they
 * do not enable it, so a cell balances only when its DCC bit is set as well. */
#define CFGB_DCC_LOW_BYTE   4
#define CFGB_DCC_HIGH_BYTE  5
#define DCC_BITS_PER_BYTE   8

static HAL_StatusTypeDef pwm_field_locate(int cell, bool *inGroupB, int *byteIdx, uint8_t *shift)
{
	if (cell < 0 || cell >= (int)CELLS_PER_CHIP) {
		ERROR_PRINT("PWM cell index out of range: %d\n", cell);
		return HAL_ERROR;
	}
	const int pwmNum = cell + 1; // datasheet numbers cells 1..16
	*inGroupB = pwmNum >= PWMB_FIRST_CELL; // In PWM Register Group B
	const int firstCellInGroup = *inGroupB ? PWMB_FIRST_CELL : 1;
	*byteIdx = (pwmNum - firstCellInGroup) / 2; // PWM Register Byte index
	*shift = (pwmNum % 2 == 1) ? 0u : 4u; // Upper or lower nibble of register
	return HAL_OK;
}

static uint8_t *pwm_config_byte(int board, int chip, int cell, uint8_t *shift)
{
	bool inGroupB;
	int byteIdx;
	if (pwm_field_locate(cell, &inGroupB, &byteIdx, shift) != HAL_OK) {
		return NULL;
	}
	return inGroupB ? &m_batt_configB_pwm[board][chip][byteIdx]
	                : &m_batt_configA_pwm[board][chip][byteIdx];
}

/* Locate a cell's DCC bit in CFGB. Cells are 0 based here, DCC is numbered from 1. */
static uint8_t *dcc_config_byte(int board, int chip, int cell, uint8_t *bit)
{
	if (cell < 0 || cell >= (int)CELLS_PER_CHIP) {
		ERROR_PRINT("DCC cell index out of range: %d\n", cell);
		return NULL;
	}
	if (cell < DCC_BITS_PER_BYTE) {
		*bit = (uint8_t)cell;
		return &m_batt_configB[board][chip][CFGB_DCC_LOW_BYTE];
	}
	*bit = (uint8_t)(cell - DCC_BITS_PER_BYTE);
	return &m_batt_configB[board][chip][CFGB_DCC_HIGH_BYTE];
}

void batt_init_chip_configs() {
	memset(open_wire_failure, 0, NUM_BOARDS*CELLS_PER_BOARD*sizeof(open_wire_failure_t));

	for(int board = 0; board < NUM_BOARDS; board++) {
		for(int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++){
            // Table 102 Configuration Register A Bit
			// Configuration Register A
            m_batt_configA[board][chip][0] = (REFON(1)) | (CTH(CS_COMPARE_CTH));
            m_batt_configA[board][chip][3] = 0x1F; // Turn pulldown off on all (connected) GPIOs 
            m_batt_configA[board][chip][5] = (COMM_BK(0)) | (MUTE_ST(0));
            
            // Table 103 Configuration Register B Bit
            // Configuration Register B (UV/OV thresholds)
            m_batt_configB[board][chip][0] = VUV & 0xFF;  // VUV[7:0]
            m_batt_configB[board][chip][1] = ((VOV << 4) & 0xF0) | ((VUV >> 8) & 0x0F);  // VOV[3:0], VUV[11:8]
            m_batt_configB[board][chip][2] = (VOV >> 4) & 0xFF;  // VOV[11:4]
		}
	}
}
void batt_init_chip_configs_pwm() {
    memset(m_batt_configA_pwm, 0, NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * BATT_CONFIG_SIZE * sizeof(uint8_t));
    memset(m_batt_configB_pwm, 0, NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * BATT_CONFIG_SIZE * sizeof(uint8_t));

	for(int board = 0; board < NUM_BOARDS; board++) {
		for(int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++){
			memset(m_batt_configA_pwm[board][chip], 0, BATT_CONFIG_SIZE);
			memset(m_batt_configB_pwm[board][chip], 0, BATT_CONFIG_SIZE);
		}
	}
}

HAL_StatusTypeDef format_and_send_config(uint8_t configA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE], uint8_t configB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE])
{
	const size_t BUFF_SIZE = (COMMAND_SIZE + PEC_SIZE) + ((BATT_CONFIG_SIZE + PEC_SIZE) * NUM_LTC_CHIPS_PER_BOARD * NUM_BOARDS);
	uint8_t txBuffer[BUFF_SIZE];

	// Send Config A
	if (batt_format_write_config_command(WRCFGA_BYTE0, WRCFGA_BYTE1, txBuffer, configA, BATT_CONFIG_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to send write configA command\n");
		return HAL_ERROR;
	}
	if (batt_spi_tx(txBuffer, BUFF_SIZE) != HAL_OK)
	{
		ERROR_PRINT("Failed to transmit configA to AMS boards\n");
		return HAL_ERROR;
	}

	// Send Config B
	if (batt_format_write_config_command(WRCFGB_BYTE0, WRCFGB_BYTE1, txBuffer, configB, BATT_CONFIG_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to send write configB command\n");
		return HAL_ERROR;
	}
	if (batt_spi_tx(txBuffer, BUFF_SIZE) != HAL_OK)
	{
		ERROR_PRINT("Failed to transmit configB to AMS boards\n");
		return HAL_ERROR;
	}
	return HAL_OK;
}

HAL_StatusTypeDef format_and_send_config_pwm(uint8_t configA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE], uint8_t configB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE]) {
	const size_t BUFF_SIZE = (COMMAND_SIZE + PEC_SIZE) + ((BATT_CONFIG_SIZE + PEC_SIZE) * NUM_LTC_CHIPS_PER_BOARD * NUM_BOARDS);
	uint8_t txBuffer[BUFF_SIZE];

	// Send Config A
	if (batt_format_write_config_command(WRPWMA_BYTE0, WRPWMA_BYTE1, txBuffer, configA, BATT_CONFIG_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to send write configA command\n");
		return HAL_ERROR;
	}
	if (batt_spi_tx(txBuffer, BUFF_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to transmit configA to AMS boards\n");
		return HAL_ERROR;
	}

	// Send Config B
	if (batt_format_write_config_command(WRPWMB_BYTE0, WRPWMB_BYTE1, txBuffer, configB, BATT_CONFIG_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to send write configB command\n");
		return HAL_ERROR;
	}
	if (batt_spi_tx(txBuffer, BUFF_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to transmit configB to AMS boards\n");
		return HAL_ERROR;
	}
	return HAL_OK;
}

HAL_StatusTypeDef batt_write_config(void) {
	return format_and_send_config(m_batt_configA, m_batt_configB);
}
HAL_StatusTypeDef batt_write_config_pwm(void) {
	return format_and_send_config_pwm(m_batt_configA_pwm, m_batt_configB_pwm);
}

static uint32_t PEC_count = 0;
static uint32_t last_PEC_tick = 0;

// Each chip's read failures print at most once per PEC_FAIL_PRINT_PERIOD_MS, with a count. A broken chain fails
// every read, and a full print queue drops prints and stalls the battery task
#define PEC_FAIL_PRINT_PERIOD_MS 1000
static uint32_t chipFailsSincePrint[NUM_DEVICES] = {0};
static TickType_t chipLastFailPrintTick[NUM_DEVICES] = {0};
static bool chipFailPrinted[NUM_DEVICES] = {0};

static void reportChipReadFail(int device, const uint8_t *chipData, unsigned int size,
                               uint8_t first_byte, uint8_t second_byte)
{
	chipFailsSincePrint[device]++;
	if (!PRINT_ALL_PEC_ERRORS) {
		return;
	}

	const TickType_t now = xTaskGetTickCount();
	if (chipFailPrinted[device] && now - chipLastFailPrintTick[device] < pdMS_TO_TICKS(PEC_FAIL_PRINT_PERIOD_MS)) {
		return;
	}

	// All 0xFF means nothing came back from this chip, usually a break in the chain before it
	bool noReply = true;
	for (unsigned int b = 0; b < size; b++) {
		if (chipData[b] != 0xFF) {
			noReply = false;
			break;
		}
	}

	DEBUG_PRINT("AMS fail: board %d chip %d (dev %d) %s, cmd 0x%02X%02X, x%lu since last print\r\n",
	            device / NUM_LTC_CHIPS_PER_BOARD, device % NUM_LTC_CHIPS_PER_BOARD, device,
	            noReply ? "no reply" : "bad PEC", first_byte, second_byte,
	            (unsigned long)chipFailsSincePrint[device]);
	chipFailsSincePrint[device] = 0;
	chipLastFailPrintTick[device] = now;
	chipFailPrinted[device] = true;
}

// attempt is 0 for the first try, 1..AMS_READ_RETRIES for retries (only used in the error prints)
static HAL_StatusTypeDef batt_read_data_once(uint8_t first_byte, uint8_t second_byte, uint8_t* data_buffer, unsigned int response_size, int attempt){
	const size_t BUFF_SIZE = COMMAND_SIZE + PEC_SIZE + ((response_size + PEC_SIZE) * NUM_LTC_CHIPS_PER_BOARD * NUM_BOARDS);
	const size_t DATA_START_IDX = COMMAND_SIZE + PEC_SIZE;
	uint8_t rxBuffer[BUFF_SIZE];
	uint8_t txBuffer[BUFF_SIZE];
	memset(rxBuffer, 0xFF, BUFF_SIZE);
	memset(txBuffer, 0xFF, BUFF_SIZE);

	// A retry wakes the whole chain from sleep, in case a chip reset or slept since the last read
	if(batt_spi_wakeup(attempt > 0) != HAL_OK){
		ERROR_PRINT("Failed to wake up boards\n");
		return HAL_ERROR;
	}

	if (batt_format_command(first_byte, second_byte, txBuffer) != HAL_OK) {
		ERROR_PRINT("Failed to send write config command\n");
		return HAL_ERROR;
	}

	if (spi_tx_rx(txBuffer, rxBuffer, BUFF_SIZE) != HAL_OK) {
		if (attempt == 0) {
			ERROR_PRINT("Failed to send read data command\n");
		} else {
			ERROR_PRINT("Failed to send read data command, retry %d of %d\n", attempt, AMS_READ_RETRIES);
		}
		return HAL_ERROR;
	}

	// Check every device instead of stopping at the first bad one, so every chip that fails gets named
	bool pecFailed = false;
	for (int i = 0; i < NUM_DEVICES; ++i)
	{
		const uint16_t startOfData = DATA_START_IDX + (i * (response_size + PEC_SIZE));
		if (checkPECData(&(rxBuffer[startOfData]), response_size) != HAL_OK) {
			pecFailed = true;
			reportChipReadFail(i, &(rxBuffer[startOfData]), response_size + PEC_SIZE, first_byte, second_byte);
		}
	}

	if (pecFailed) {
		PEC_count++;
		return HAL_ERROR;
	}


        if(xTaskGetTickCount() - last_PEC_tick > 10000)
        {
			PEC_count = 0;
			last_PEC_tick = xTaskGetTickCount();
        }

        for(int i = 0; i < NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD; i++) {
			memcpy(&(data_buffer[i*response_size]), &(rxBuffer[DATA_START_IDX + (i * (response_size + PEC_SIZE))]), response_size);
		}

	return HAL_OK;
}

// Reads are non-destructive, so a read that fails its PEC (or SPI transfer) is simply retried. This rides
// through an occasional corrupted frame from noise, while a chip that stays silent still fails every attempt
static HAL_StatusTypeDef batt_read_data(uint8_t first_byte, uint8_t second_byte, uint8_t* data_buffer, unsigned int response_size){
	for (int attempt = 0; attempt <= AMS_READ_RETRIES; attempt++) {
		if (batt_read_data_once(first_byte, second_byte, data_buffer, response_size, attempt) == HAL_OK) {
			if (attempt > 0 && PRINT_ALL_PEC_ERRORS) {
				DEBUG_PRINT("AMS read cmd 0x%02X%02X ok on retry %d of %d\r\n", first_byte, second_byte, attempt, AMS_READ_RETRIES);
			}
			return HAL_OK;
		}
	}
	if (PRINT_ALL_PEC_ERRORS) {
		DEBUG_PRINT("AMS read cmd 0x%02X%02X failed, all %d retries used\r\n", first_byte, second_byte, AMS_READ_RETRIES);
	}
	return HAL_ERROR;
}

/*
 * One read that doesn't need every device to answer: copies the data of each device that passes its PEC and marks
 * it in deviceOk. Prints nothing, the caller reports which devices didn't answer
 */
static HAL_StatusTypeDef batt_read_data_partial(uint8_t first_byte, uint8_t second_byte, uint8_t *data_buffer,
                                                unsigned int response_size, bool deviceOk[NUM_DEVICES],
                                                bool fullWake)
{
	const size_t BUFF_SIZE = COMMAND_SIZE + PEC_SIZE + ((response_size + PEC_SIZE) * NUM_DEVICES);
	const size_t DATA_START_IDX = COMMAND_SIZE + PEC_SIZE;
	uint8_t rxBuffer[BUFF_SIZE];
	uint8_t txBuffer[BUFF_SIZE];
	memset(rxBuffer, 0xFF, BUFF_SIZE);
	memset(txBuffer, 0xFF, BUFF_SIZE);

	if (batt_spi_wakeup(fullWake) != HAL_OK) {
		return HAL_ERROR;
	}
	if (batt_format_command(first_byte, second_byte, txBuffer) != HAL_OK) {
		return HAL_ERROR;
	}
	if (spi_tx_rx(txBuffer, rxBuffer, BUFF_SIZE) != HAL_OK) {
		return HAL_ERROR;
	}

	for (int i = 0; i < NUM_DEVICES; i++) {
		const size_t startOfData = DATA_START_IDX + (i * (response_size + PEC_SIZE));
		deviceOk[i] = (checkPECData(&(rxBuffer[startOfData]), response_size) == HAL_OK);
		if (deviceOk[i]) {
			memcpy(&(data_buffer[i * response_size]), &(rxBuffer[startOfData]), response_size);
		}
	}
	return HAL_OK;
}

/* Read ADSV snapshot groups RDSVA..RDSVF (6 bytes each: three 16-bit values, LSB first per pair). */
HAL_StatusTypeDef batt_read_config_ADSV(
	uint8_t adsv_a[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_b[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_c[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_d[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_e[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t adsv_f[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE])
{
	const size_t response_buffer_size = NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * BATT_CONFIG_SIZE;
	uint8_t response_buffer[response_buffer_size];

	struct {
		uint8_t (*out)[NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
		uint8_t cmd0;
		uint8_t cmd1;
	} steps[] = {
		{ adsv_a, RDSVA_BYTE0, RDSVA_BYTE1 },
		{ adsv_b, RDSVB_BYTE0, RDSVB_BYTE1 },
		{ adsv_c, RDSVC_BYTE0, RDSVC_BYTE1 },
		{ adsv_d, RDSVD_BYTE0, RDSVD_BYTE1 },
		{ adsv_e, RDSVE_BYTE0, RDSVE_BYTE1 },
		{ adsv_f, RDSVF_BYTE0, RDSVF_BYTE1 },
	};

	for (unsigned int s = 0; s < (sizeof(steps) / sizeof(steps[0])); s++) {
		memset(response_buffer, 0xFF, response_buffer_size);
		if (batt_read_data(steps[s].cmd0, steps[s].cmd1, response_buffer, BATT_CONFIG_SIZE) != HAL_OK) {
			ERROR_PRINT("Failed to read ADSV group %u (RDSV)\n", s);
			return HAL_ERROR;
		}
		for (int board = 0; board < NUM_BOARDS; board++) {
			for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
				int idx = (board * NUM_LTC_CHIPS_PER_BOARD) + chip;
				memcpy(steps[s].out[board][chip], &response_buffer[idx * BATT_CONFIG_SIZE], BATT_CONFIG_SIZE);
			}
		}
	}
	return HAL_OK;
}

HAL_StatusTypeDef batt_read_config(uint8_t configA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE], uint8_t configB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE]) {
    const size_t response_buffer_size = NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * BATT_CONFIG_SIZE;
	uint8_t response_bufferA[response_buffer_size];
	uint8_t response_bufferB[response_buffer_size];
	memset(response_bufferA, 0xFF, response_buffer_size);
	memset(response_bufferB, 0xFF, response_buffer_size);

	if (batt_read_data(RDCFGA_BYTE0, RDCFGA_BYTE1, response_bufferA, BATT_CONFIG_SIZE) != HAL_OK){
		ERROR_PRINT("Failed to read configA");
		return HAL_ERROR;
	} 
	if (batt_read_data(RDCFGB_BYTE0, RDCFGB_BYTE1, response_bufferB, BATT_CONFIG_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to read configB");
		return HAL_ERROR;
	}
    for(int board = 0; board < NUM_BOARDS; board++){
        for(int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++){
            int idx = (board * NUM_LTC_CHIPS_PER_BOARD) + chip;
            memcpy(&(configA[board][chip]), &(response_bufferA[idx * BATT_CONFIG_SIZE]), BATT_CONFIG_SIZE);
            memcpy(&(configB[board][chip]), &(response_bufferB[idx * BATT_CONFIG_SIZE]), BATT_CONFIG_SIZE);
        }
    }

	return HAL_OK;
}

HAL_StatusTypeDef batt_read_pwm(uint8_t pwma[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	uint8_t pwmb[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE])
{
	const size_t response_buffer_size = NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * BATT_CONFIG_SIZE;
	uint8_t response_bufferA[response_buffer_size];
	uint8_t response_bufferB[response_buffer_size];
	memset(response_bufferA, 0xFF, response_buffer_size);
	memset(response_bufferB, 0xFF, response_buffer_size);

	if (batt_read_data(RDPWMA_BYTE0, RDPWMA_BYTE1, response_bufferA, BATT_CONFIG_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to read RDPWMA");
		return HAL_ERROR;
	}
	if (batt_read_data(RDPWMB_BYTE0, RDPWMB_BYTE1, response_bufferB, BATT_CONFIG_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to read RDPWMB");
		return HAL_ERROR;
	}
	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			int idx = (board * NUM_LTC_CHIPS_PER_BOARD) + chip;
			memcpy(&(pwma[board][chip]), &(response_bufferA[idx * BATT_CONFIG_SIZE]), BATT_CONFIG_SIZE);
			memcpy(&(pwmb[board][chip]), &(response_bufferB[idx * BATT_CONFIG_SIZE]), BATT_CONFIG_SIZE);
		}
	}
	return HAL_OK;
}

int batt_pwm_duty_from_pwm_readback(int global_cell,
	const uint8_t pwma[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE],
	const uint8_t pwmb[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE])
{
	if (global_cell < 0 || global_cell >= NUM_VOLTAGE_CELLS) {
		ERROR_PRINT("Global cell index out of range: %d\n", global_cell);
		return 0;
	}
	int board = global_cell / CELLS_PER_BOARD;
	int chip = (global_cell % CELLS_PER_BOARD) / CELLS_PER_CHIP;
	int cell = global_cell % CELLS_PER_CHIP;

	bool inGroupB;
	int byteIdx;
	uint8_t shift;
	if (pwm_field_locate(cell, &inGroupB, &byteIdx, &shift) != HAL_OK) {
		return 0;
	}
	const uint8_t pwm_bit = inGroupB ? pwmb[board][chip][byteIdx] : pwma[board][chip][byteIdx];
	return (int)((pwm_bit >> shift) & PWM_DUTY_MASK);
}

/* Status A (Table 89): VREF2 in bytes 0-1, ITMP (die temperature) in bytes 2-3, LSB first */
HAL_StatusTypeDef batt_read_rdstata(uint8_t stata[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE]) {
	const size_t response_buffer_size = NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * STATUS_SIZE;
	uint8_t response_buffer[response_buffer_size];
	memset(response_buffer, 0xFF, response_buffer_size);
	if (batt_read_data(RDSTATA_BYTE0, RDSTATA_BYTE1, response_buffer, STATUS_SIZE) != HAL_OK) {
		return HAL_ERROR;
	}
	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			int idx = (board * NUM_LTC_CHIPS_PER_BOARD) + chip;
			memcpy(stata[board][chip], &response_buffer[idx * STATUS_SIZE], STATUS_SIZE);
		}
	}
	return HAL_OK;
}

/* Run ADSTAT first if status snapshots may be stale (datasheet). */
HAL_StatusTypeDef batt_read_rdstatc(uint8_t statc[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE]) {
	const size_t response_buffer_size = NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * STATUS_SIZE;
	uint8_t response_buffer[response_buffer_size];
	memset(response_buffer, 0xFF, response_buffer_size);
	if (batt_read_data(RDSTATC_BYTE0, RDSTATC_BYTE1, response_buffer, STATUS_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to read RDSTATC (status group C)\n");
		return HAL_ERROR;
	}
	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			int idx = (board * NUM_LTC_CHIPS_PER_BOARD) + chip;
			memcpy(statc[board][chip], &response_buffer[idx * STATUS_SIZE], STATUS_SIZE);
		}
	}
	return HAL_OK;
}

/* GPI1..GPI5: rdstate_gpi1_to_gpi5(state_e[b][c][RDSTATE_STER4_IDX]). Run ADSTAT first if snapshots are stale (datasheet). */
HAL_StatusTypeDef batt_read_rdstate(uint8_t state_e[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE]) {
	const size_t response_buffer_size = NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * STATUS_SIZE;
	uint8_t response_buffer[response_buffer_size];
	memset(response_buffer, 0xFF, response_buffer_size);
	if (batt_read_data(RDSTATE_BYTE0, RDSTATE_BYTE1, response_buffer, STATUS_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to read RDSTATE (status group E)\n");
		return HAL_ERROR;
	}
	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			int idx = (board * NUM_LTC_CHIPS_PER_BOARD) + chip;
			memcpy(state_e[board][chip], &response_buffer[idx * STATUS_SIZE], STATUS_SIZE);
		}
	}
	return HAL_OK;
}

/* Cell OV/UV flags (Table 92): byte c/4 holds cells 4c+1..4c+4, UV in the even bit and OV in the odd bit of each pair */
HAL_StatusTypeDef batt_read_rdstatd(uint8_t statd[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][STATUS_SIZE]) {
	const size_t response_buffer_size = NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD * STATUS_SIZE;
	uint8_t response_buffer[response_buffer_size];
	memset(response_buffer, 0xFF, response_buffer_size);
	if (batt_read_data(RDSTATD_BYTE0, RDSTATD_BYTE1, response_buffer, STATUS_SIZE) != HAL_OK) {
		ERROR_PRINT("Failed to read RDSTATD (status group D)\n");
		return HAL_ERROR;
	}
	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			int idx = (board * NUM_LTC_CHIPS_PER_BOARD) + chip;
			memcpy(statd[board][chip], &response_buffer[idx * STATUS_SIZE], STATUS_SIZE);
		}
	}
	return HAL_OK;
}

/* Send a command with the same 6 data bytes to every chip, like a config write */
static HAL_StatusTypeDef send_command_with_data(uint8_t first_byte, uint8_t second_byte,
                                                const uint8_t data[BATT_CONFIG_SIZE])
{
	const size_t BUFF_SIZE = (COMMAND_SIZE + PEC_SIZE) + ((BATT_CONFIG_SIZE + PEC_SIZE) * NUM_DEVICES);
	uint8_t txBuffer[BUFF_SIZE];
	uint8_t allData[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];

	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			memcpy(allData[board][chip], data, BATT_CONFIG_SIZE);
		}
	}
	if (batt_format_write_config_command(first_byte, second_byte, txBuffer, allData, BATT_CONFIG_SIZE) != HAL_OK) {
		return HAL_ERROR;
	}
	return batt_spi_tx(txBuffer, BUFF_SIZE);
}

HAL_StatusTypeDef batt_clear_cs_flags(void) {
	// CFD0 and CFD1 clear CS1FLT..CS16FLT (Table 25). Every other flag is left alone
	static const uint8_t clearCsFlags[BATT_CONFIG_SIZE] = { 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00 };
	if (send_command_with_data(CLRFLAG_BYTE0, CLRFLAG_BYTE1, clearCsFlags) != HAL_OK) {
		ERROR_PRINT("Failed to send CLRFLAG (C-ADC vs S-ADC flags)\n");
		return HAL_ERROR;
	}
	return HAL_OK;
}

HAL_StatusTypeDef batt_clear_ovuv_flags(void) {
	// STDR0..STDR3 clear the OV and UV flags of cells 1..16 (Table 26)
	static const uint8_t clearOvUvFlags[BATT_CONFIG_SIZE] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00 };
	if (send_command_with_data(CLOVUV_BYTE0, CLOVUV_BYTE1, clearOvUvFlags) != HAL_OK) {
		ERROR_PRINT("Failed to send CLOVUV\n");
		return HAL_ERROR;
	}
	return HAL_OK;
}

HAL_StatusTypeDef batt_clear_reset_flags(void) {
	// CFD5 clears status C byte 5 bit for bit (Table 25): CL_SLEEP and CL_THSD only
	static const uint8_t clearResetFlags[BATT_CONFIG_SIZE] = {
		0x00, 0x00, 0x00, 0x00, 0x00, (1u << RDSTATC_SLEEP_BIT) | (1u << RDSTATC_THERMAL_SHUTDOWN_BIT)
	};
	if (send_command_with_data(CLRFLAG_BYTE0, CLRFLAG_BYTE1, clearResetFlags) != HAL_OK) {
		ERROR_PRINT("Failed to send CLRFLAG (SLEEP and THSD flags)\n");
		return HAL_ERROR;
	}
	return HAL_OK;
}

static const uint8_t CFGA_VERIFY_MASK[BATT_CONFIG_SIZE] = { REFON(1) | CTH(0x7), 0, 0, 0, 0, 0 };
static const uint8_t CFGB_VERIFY_MASK[BATT_CONFIG_SIZE] = { 0xFF, 0xFF, 0xFF, 0, 0, 0 };

HAL_StatusTypeDef batt_verify_config() {
    uint8_t config_bufferA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};
    uint8_t config_bufferB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {0};
	if(batt_read_config(config_bufferA, config_bufferB) != HAL_OK){
		ERROR_PRINT("Failed to read config");
		return HAL_ERROR;
	}

    vTaskDelay(T_REFUP_MS); // Let core state machine transition from STANDBY to REFUP
	
	// Verify was set correctly
	for(int board = 0; board < NUM_BOARDS; board++) {
		for(int ltc_chip = 0; ltc_chip < NUM_LTC_CHIPS_PER_BOARD; ltc_chip++) {
			DEBUG_PRINT("\r\nConfig Read A, Board %d, Chip %d: ", board, ltc_chip); 
			for(int buff_byte = 0; buff_byte < BATT_CONFIG_SIZE; buff_byte++) {
				DEBUG_PRINT("0x%02X ", config_bufferA[board][ltc_chip][buff_byte]);
				const uint8_t mask = CFGA_VERIFY_MASK[buff_byte];
				if((m_batt_configA[board][ltc_chip][buff_byte] & mask) != (config_bufferA[board][ltc_chip][buff_byte] & mask)) {
					ERROR_PRINT("\n ERROR: board: %d, ltc_chip: %d, buff_byte %d, %u != %u  \n", board, ltc_chip, buff_byte, m_batt_configA[board][ltc_chip][buff_byte], config_bufferA[board][ltc_chip][buff_byte]);
					return HAL_ERROR;
				}
			}

			DEBUG_PRINT("\r\nConfig Read B, Board %d, Chip %d: ", board, ltc_chip); 
			for(int buff_byte = 0; buff_byte < BATT_CONFIG_SIZE; buff_byte++) {
				DEBUG_PRINT("0x%02X ", config_bufferB[board][ltc_chip][buff_byte]);
				const uint8_t mask = CFGB_VERIFY_MASK[buff_byte];
				if((m_batt_configB[board][ltc_chip][buff_byte] & mask) != (config_bufferB[board][ltc_chip][buff_byte] & mask)) {
					ERROR_PRINT("\n ERROR: board: %d, ltc_chip: %d, buff_byte %d, %u != %u  \n", board, ltc_chip, buff_byte, m_batt_configB[board][ltc_chip][buff_byte], config_bufferB[board][ltc_chip][buff_byte]);
					return HAL_ERROR;
				}
			}
			DEBUG_PRINT("\n");
		}
	}
	return HAL_OK;
}

HAL_StatusTypeDef batt_check_config_written(void)
{
	static uint8_t readA[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
	static uint8_t readB[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
	if (batt_read_config(readA, readB) != HAL_OK) {
		return HAL_ERROR;
	}

	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			for (int byte = 0; byte < BATT_CONFIG_SIZE; byte++) {
				if ((m_batt_configA[board][chip][byte] ^ readA[board][chip][byte]) & CFGA_VERIFY_MASK[byte]) {
					ERROR_PRINT("AMS board %d chip %d config A byte %d reads 0x%02X, wrote 0x%02X\n", board, chip,
					            byte, readA[board][chip][byte], m_batt_configA[board][chip][byte]);
					return HAL_ERROR;
				}
				if ((m_batt_configB[board][chip][byte] ^ readB[board][chip][byte]) & CFGB_VERIFY_MASK[byte]) {
					ERROR_PRINT("AMS board %d chip %d config B byte %d reads 0x%02X, wrote 0x%02X\n", board, chip,
					            byte, readB[board][chip][byte], m_batt_configB[board][chip][byte]);
					return HAL_ERROR;
				}
			}
		}
	}
	return HAL_OK;
}


HAL_StatusTypeDef batt_readBackCellVoltage(float *cell_voltage_array, voltage_operation_t voltage_operation) {
    const uint8_t rd_cmds[5][2] = {
        { RDCVA_BYTE0, RDCVA_BYTE1 },
        { RDCVB_BYTE0, RDCVB_BYTE1 },
        { RDCVC_BYTE0, RDCVC_BYTE1 },
        { RDCVD_BYTE0, RDCVD_BYTE1 },
        { RDCVE_BYTE0, RDCVE_BYTE1 },
    };

    for (int block = 0; block < 5; block++)
    {
        uint8_t adc_vals[NUM_DEVICES * VOLTAGE_BLOCK_SIZE] = {0};
        
		if (batt_spi_wakeup(false /* not sleeping*/)) {
            ERROR_PRINT("Failed wakeup before voltage block read, block=%d\n", block);
            return HAL_ERROR;
		}

        if (batt_read_data(rd_cmds[block][0], rd_cmds[block][1], adc_vals, VOLTAGE_BLOCK_SIZE) != HAL_OK) {
            return HAL_ERROR;
        }

        // Each block contains 3 cell readings
        for (int cell = 0; cell < 3; cell++) {
			// Only populate the cells that are wired on this board.
			// (ADBMS6830 has up to 16 cell inputs; we may use fewer.)
            for (int board = 0; board < NUM_BOARDS; board++)
            {
				for(int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {

					const size_t cell_in_chip = block * 3 + cell;
              
					// Skip if this chip doesn't have this many cells wired
					if (cell_in_chip >= CELLS_PER_CHIP) {
						continue;
					}
	  
					const size_t device_idx = (board * NUM_LTC_CHIPS_PER_BOARD) + chip;
					const size_t data_idx = device_idx * VOLTAGE_BLOCK_SIZE + (cell * CELL_VOLTAGE_SIZE_BYTES);
					
					// adc_vals[data_idx] as LSB and adc_vals[data_idx+1] as MSB
					int16_t adc = (int16_t)(((uint16_t)adc_vals[data_idx + 1] << 8) |
									adc_vals[data_idx]);

					const size_t local_cell = chip * CELLS_PER_CHIP + cell_in_chip;
					const size_t global_cell = board * CELLS_PER_BOARD + local_cell;

					if (adc == ADC_RESET_CODE) {
						ERROR_PRINT("Cell %u C-ADC result is the reset value 0x8000, no conversion wrote it\n",
						            (unsigned)global_cell);
						return HAL_ERROR;
					}

					// Convert to volts
					// From Table 104: Cell Voltage = ADC × 150 uV + 1.5 V
					float voltage = (adc * 0.000150f) + 1.5f;

					cell_voltage_array[global_cell] = voltage;

					if(voltage_operation == OPEN_WIRE)
					{
						open_wire_failure[global_cell].num_times_consec = 0;
					}
				}

			}
		}
	}

    return HAL_OK;
}

void batt_set_temp_config(size_t channel) {
	const uint8_t gpioPins = channel;
	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			// Maximum of 13 thermisters (on the 2025 AMS), so only 4 bits needed 
			m_batt_configA[board][chip][3] = (gpioPins & 0x0F) | 0x10;
		}
	}
}

HAL_StatusTypeDef batt_send_command(ltc_command_t curr_command, bool broadcast, size_t board, size_t ltc_chip) {
    const size_t TX_BUFF_SIZE = COMMAND_SIZE + PEC_SIZE;
    uint8_t txBuffer[TX_BUFF_SIZE];
	
	uint8_t command_byte_low, command_byte_high;
	switch(curr_command) {
		case(ADCV): 
		{
			command_byte_low = ADCV_BYTE0;
			command_byte_high = ADCV_BYTE1;
			break;
		}
		case(ADCV_RD):
		{
			command_byte_low = ADCV_RD_BYTE0;
			command_byte_high = ADCV_RD_BYTE1;
			break;
		}
		case(ADSV):
		{
			command_byte_low = ADSV_BYTE0;
			command_byte_high = ADSV_BYTE1(ADSV_OW_BITS_OFF);
			break;
		}
		case(ADSV_OW_EVEN):
		{
			command_byte_low = ADSV_BYTE0;
			command_byte_high = ADSV_BYTE1(ADSV_OW_BITS_EVEN);
			break;
		}
		case(ADSV_OW_ODD):
		{
			command_byte_low = ADSV_BYTE0;
			command_byte_high = ADSV_BYTE1(ADSV_OW_BITS_ODD);
			break;
		}
		case(CLEAR_CELL_RESULTS):
		{
			command_byte_low = CLRCELL_BYTE0;
			command_byte_high = CLRCELL_BYTE1;
			break;
		}
		case(CLEAR_S_RESULTS):
		{
			command_byte_low = CLRSPIN_BYTE0;
			command_byte_high = CLRSPIN_BYTE1;
			break;
		}
		case(CLEAR_AUX_RESULTS):
		{
			command_byte_low = CLRAUX_BYTE0;
			command_byte_high = CLRAUX_BYTE1;
			break;
		}
		case(ADAX_ITMP):
		{
			command_byte_low = ADAX_BYTE0;
			command_byte_high = ADAX_ITMP_BYTE1;
			break;
		}
		case(ADAX_DOWN):
		{
			command_byte_low = ADAX_BYTE0;
			command_byte_high = ADAX_BYTE1(0);
			break;
		}
		case(ADAX_UP):
		{
			command_byte_low = ADAX_BYTE0;
			command_byte_high = ADAX_BYTE1(1);
			break;
		}
		case(ADAX2):
		{
			command_byte_low = ADAX2_BYTE0;
			command_byte_high = ADAX2_BYTE1;
			break;
		}
		default:
			return HAL_ERROR;
	}

	if (batt_format_command(command_byte_low, command_byte_high, txBuffer) != HAL_OK)
	{
		ERROR_PRINT("Failed to format read voltage command\n");
		return HAL_ERROR;
	}

	if (batt_spi_tx(txBuffer, TX_BUFF_SIZE) != HAL_OK)
	{
		ERROR_PRINT("Failed to transmit read voltage command\n");
		return HAL_ERROR;
	}
	return HAL_OK;
}

HAL_StatusTypeDef batt_broadcast_command(ltc_command_t curr_command) {
	if(batt_send_command(curr_command, true, 0, 0) != HAL_OK){
		ERROR_PRINT("Failed to send command: %d", curr_command);
		return HAL_ERROR;
	}
	return HAL_OK;
}

/* RDSVA..F after ADSV: 6 bytes/group, three 16-bit cell codes (LSB first per word). */
HAL_StatusTypeDef batt_read_ADSV(float *cell_voltage_array)
{
	uint8_t adsv_a[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
	uint8_t adsv_b[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
	uint8_t adsv_c[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
	uint8_t adsv_d[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
	uint8_t adsv_e[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
	uint8_t adsv_f[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];

	if (batt_read_config_ADSV(adsv_a, adsv_b, adsv_c, adsv_d, adsv_e, adsv_f) != HAL_OK) {
		return HAL_ERROR;
	}

	const uint8_t (*grp[6])[NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE] = {
		adsv_a, adsv_b, adsv_c, adsv_d, adsv_e, adsv_f
	};

	for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			for (size_t c = 0; c < CELLS_PER_CHIP; c++) {
				const uint8_t *b = grp[c / 3u][board][chip];
				size_t off = (c % 3u) * 2u;
				int16_t adc = (int16_t)(((uint16_t)b[off + 1] << 8) | b[off]);
				const size_t global_cell = (size_t)board * CELLS_PER_BOARD + (size_t)chip * CELLS_PER_CHIP + c;
				if (adc == ADC_RESET_CODE) {
					ERROR_PRINT("Cell %u S-ADC result is the reset value 0x8000, no conversion wrote it\n",
					            (unsigned)global_cell);
					return HAL_ERROR;
				}
				cell_voltage_array[global_cell] = (adc * 0.000150f) + 1.5f;
			}
		}
	}
	return HAL_OK;
}

/* RDACA..E after ADCV: 6 bytes/group, three 16-bit averaged cell codes (LSB first per word). Fails silently on a reset
 * value (0x8000), the only user being the information only C-S log */
HAL_StatusTypeDef batt_read_averaged_cell_voltages(float *cell_voltage_array)
{
	static const uint8_t rdacCmds[5][2] = {
		{ RDACA_BYTE0, RDACA_BYTE1 }, { RDACB_BYTE0, RDACB_BYTE1 }, { RDACC_BYTE0, RDACC_BYTE1 },
		{ RDACD_BYTE0, RDACD_BYTE1 }, { RDACE_BYTE0, RDACE_BYTE1 },
	};

	// Each group holds 3 cells per device
	for (int group = 0; group * 3 < CELLS_PER_CHIP; group++) {
		uint8_t data[NUM_DEVICES * VOLTAGE_BLOCK_SIZE];
		if (batt_read_data(rdacCmds[group][0], rdacCmds[group][1], data, VOLTAGE_BLOCK_SIZE) != HAL_OK) {
			return HAL_ERROR;
		}
		for (int dev = 0; dev < NUM_DEVICES; dev++) {
			const int board = dev / NUM_LTC_CHIPS_PER_BOARD;
			const int chip = dev % NUM_LTC_CHIPS_PER_BOARD;
			for (int cell = 0; cell < 3 && group * 3 + cell < CELLS_PER_CHIP; cell++) {
				const size_t dataIdx = dev * VOLTAGE_BLOCK_SIZE + (cell * CELL_VOLTAGE_SIZE_BYTES);
				const int16_t adc = (int16_t)(((uint16_t)data[dataIdx + 1] << 8) | data[dataIdx]);
				if (adc == ADC_RESET_CODE) {
					return HAL_ERROR;
				}
				// Averaged cell voltage = ACxV * 150 uV + 1.5 V (Table 104)
				cell_voltage_array[board * CELLS_PER_BOARD + chip * CELLS_PER_CHIP + group * 3 + cell] =
					(adc * 0.000150f) + 1.5f;
			}
		}
	}
	return HAL_OK;
}

/*
 * Read the cell results after ADCV (cAdc true, RDCVA..E) or ADSV (RDSVA..E) without needing every device to answer,
 * for tools that have to work with fewer boards connected than configured. deviceOk[dev] ends up false for a device
 * that failed its PEC on every attempt of any group or returned a reset value (0x8000), and that device's cells are
 * then not all valid
 */
HAL_StatusTypeDef batt_read_cell_results_partial(bool cAdc, float *cell_voltage_array, bool deviceOk[NUM_DEVICES])
{
	static const uint8_t rdcvCmds[5][2] = {
		{ RDCVA_BYTE0, RDCVA_BYTE1 }, { RDCVB_BYTE0, RDCVB_BYTE1 }, { RDCVC_BYTE0, RDCVC_BYTE1 },
		{ RDCVD_BYTE0, RDCVD_BYTE1 }, { RDCVE_BYTE0, RDCVE_BYTE1 },
	};
	static const uint8_t rdsvCmds[5][2] = {
		{ RDSVA_BYTE0, RDSVA_BYTE1 }, { RDSVB_BYTE0, RDSVB_BYTE1 }, { RDSVC_BYTE0, RDSVC_BYTE1 },
		{ RDSVD_BYTE0, RDSVD_BYTE1 }, { RDSVE_BYTE0, RDSVE_BYTE1 },
	};
	const uint8_t (*cmds)[2] = cAdc ? rdcvCmds : rdsvCmds;

	for (int dev = 0; dev < NUM_DEVICES; dev++) {
		deviceOk[dev] = true;
	}

	// Each group holds 3 cells per device
	for (int group = 0; group * 3 < CELLS_PER_CHIP; group++) {
		uint8_t data[NUM_DEVICES * VOLTAGE_BLOCK_SIZE];
		bool groupOk[NUM_DEVICES] = {false};

		// Retry while some device hasn't answered. A device keeps the data from the last attempt it answered
		for (int attempt = 0; attempt <= AMS_READ_RETRIES; attempt++) {
			bool attemptOk[NUM_DEVICES];
			// Like batt_read_data, a retry wakes the whole chain from sleep
			if (batt_read_data_partial(cmds[group][0], cmds[group][1], data, VOLTAGE_BLOCK_SIZE, attemptOk,
			                           attempt > 0) != HAL_OK) {
				return HAL_ERROR;
			}
			bool allOk = true;
			for (int dev = 0; dev < NUM_DEVICES; dev++) {
				groupOk[dev] = groupOk[dev] || attemptOk[dev];
				allOk = allOk && groupOk[dev];
			}
			if (allOk) {
				break;
			}
		}

		for (int dev = 0; dev < NUM_DEVICES; dev++) {
			if (!groupOk[dev]) {
				deviceOk[dev] = false;
				continue;
			}
			const int board = dev / NUM_LTC_CHIPS_PER_BOARD;
			const int chip = dev % NUM_LTC_CHIPS_PER_BOARD;
			for (int cell = 0; cell < 3; cell++) {
				const int cellInChip = group * 3 + cell;
				if (cellInChip >= CELLS_PER_CHIP) {
					break;
				}
				const size_t dataIdx = dev * VOLTAGE_BLOCK_SIZE + (cell * CELL_VOLTAGE_SIZE_BYTES);
				// LSB first. Cell voltage = ADC * 150 uV + 1.5 V (Table 104)
				const int16_t adc = (int16_t)(((uint16_t)data[dataIdx + 1] << 8) | data[dataIdx]);
				if (adc == ADC_RESET_CODE) {
					deviceOk[dev] = false;
					continue;
				}
				cell_voltage_array[board * CELLS_PER_BOARD + chip * CELLS_PER_CHIP + cellInChip] =
					(adc * 0.000150f) + 1.5f;
			}
		}
	}
	return HAL_OK;
}

// Raw ADC code of each thermistor channel's last reading, for checks that need it exact
static int16_t thermistorCodes[NUM_TEMP_CELLS];

int16_t batt_get_thermistor_code(int channel) {
	return thermistorCodes[channel];
}

HAL_StatusTypeDef batt_read_thermistors(size_t channel, float *cell_temp_array) {
	// adc values for one AUX block from all boards
	uint8_t adc_vals[AUX_BLOCK_SIZE * NUM_BOARDS * NUM_LTC_CHIPS_PER_BOARD] = {0};

	if (batt_read_data(RDAUXB_BYTE0, RDAUXB_BYTE1, adc_vals, AUX_BLOCK_SIZE) != HAL_OK) {
        DEBUG_PRINT("ADBMS6830 GPIO (thermistor) read failed for channel %zu\r\n", channel);
        return HAL_ERROR;
    }

	// Process the readings for each board
    for (int board = 0; board < NUM_BOARDS; board++) {
		for (int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {
			size_t tempIdx = board * (SEGMENT_THERMISTORS_AMS1 + SEGMENT_THERMISTORS_AMS2) + chip * SEGMENT_THERMISTORS_AMS1 + channel;

			// GPIO 5 is in AUXB register (bytes 2-3)
			const size_t boardStartIdx = (board * NUM_LTC_CHIPS_PER_BOARD + chip) * AUX_BLOCK_SIZE;
			int16_t adcCounts = (int16_t)(((uint16_t)adc_vals[boardStartIdx + 3] << 8) |
								adc_vals[boardStartIdx + 2]);

			if (adcCounts == ADC_RESET_CODE) {
				ERROR_PRINT("Temp ch %u GPIO result is the reset value 0x8000, no conversion wrote it\n",
				            (unsigned)tempIdx);
				return HAL_ERROR;
			}

			thermistorCodes[tempIdx] = adcCounts;

			// Convert ADC code to volts
			// From Table 104: GPIO Voltage = ADC × 150 uV + 1.5 V
			float voltageThermistor = (adcCounts * 0.000150f) + 1.5f;
			cell_temp_array[tempIdx] = batt_convert_voltage_to_temp(voltageThermistor);
		}
	}
	return HAL_OK;
}

/* Discharge needs both halves: the DCC bit in CFGB closes the discharge switch and the PWM
 * duty modulates it. Setting duty alone leaves the switch open, so write both. The caller
 * must follow up with batt_write_balancing_config() to push WRPWM and WRCFG to the chips. */
void batt_set_balancing_cell(int board, int chip, int cell, uint8_t pwm) {
	uint8_t shift;
	uint8_t *reg = pwm_config_byte(board, chip, cell, &shift);
	if (reg == NULL) {
		return;
	}
	uint8_t bit = 0;
	uint8_t *dcc = dcc_config_byte(board, chip, cell, &bit);
	if (dcc == NULL) {
		return;
	}
	*reg = (uint8_t)((*reg & ~(PWM_DUTY_MASK << shift)) | ((pwm & PWM_DUTY_MASK) << shift));
	SETBIT(*dcc, bit);
}

void batt_unset_balancing_cell(int board, int chip, int cell) {
	uint8_t shift;
	uint8_t *reg = pwm_config_byte(board, chip, cell, &shift);
	if (reg == NULL) {
		return;
	}
	uint8_t bit = 0;
	uint8_t *dcc = dcc_config_byte(board, chip, cell, &bit);
	if (dcc == NULL) {
		return;
	}
	*reg = (uint8_t)(*reg & ~(PWM_DUTY_MASK << shift));
	CLEARBIT(*dcc, bit);
}

/* A cell only discharges when its discharge switch is enabled (DCC) and its duty is non-zero. */
bool batt_get_balancing_cell_state(int board, int chip, int cell) {
	uint8_t shift;
	const uint8_t *reg = pwm_config_byte(board, chip, cell, &shift);
	if (reg == NULL) {
		return false;
	}
	uint8_t bit = 0;
	const uint8_t *dcc = dcc_config_byte(board, chip, cell, &bit);
	if (dcc == NULL) {
		return false;
	}
	return (((*reg >> shift) & PWM_DUTY_MASK) != 0u) && (GETBIT(*dcc, bit) != 0u);
}

HAL_StatusTypeDef batt_config_discharge_timer(DischargeTimerLength length) {
    if (length >= INVALID_DT_TIME) {
        return HAL_ERROR;
    }

	static const uint8_t discharge_minutes[] = {
        [DT_OFF]    = 0,
        [DT_30_SEC] = 1,
        [DT_1_MIN]  = 1,
        [DT_2_MIN]  = 2,
        [DT_3_MIN]  = 3,
        [DT_4_MIN]  = 4,
        [DT_5_MIN]  = 5,
        [DT_10_MIN] = 10,
        [DT_15_MIN] = 15,
        [DT_20_MIN] = 20,
    };

	uint8_t minutes = discharge_minutes[length];

	if (minutes > 63) {
        return HAL_ERROR;
	}

    for (int board = 0; board < NUM_BOARDS; board++) {
		for(int chip = 0; chip < NUM_LTC_CHIPS_PER_BOARD; chip++) {	
			m_batt_configB[board][chip][3] &= 0x00; // Clear previous timer settings
			m_batt_configB[board][chip][3] |= DTMEN(1);
			// m_batt_configB[board][chip][3] |= DTRNG(0);

			if (minutes > 0) {
                // Store timeout
                m_batt_configB[board][chip][3] |= (minutes & 0x3F);
            }
		}
    }

    return HAL_OK;
}

#endif
