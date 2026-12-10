#ifndef SI4463_H
#define SI4463_H

#include <stdint.h>
#include "stm32l4xx_hal.h"

/* ---- Command bytes, arguments and replies ---- 
 * Source: EZRadioPRO API documentation, REVB1 (Si4463-B1B)
 * (EZRadioPRO_REVB1_API.zip from silabs.com, replaces AN625)*/

//Commands
#define SI4463_CMD_POWER_UP			0x02U
#define SI4463_CMD_PART_INFO		0x01U
#define SI4463_CMD_READ_CMD_BUFF	0x44U

//Arguments
#define SI4463_POWER_UP_BOOT_NO_PATCH	0U
#define SI4463_POWER_UP_FUNC_PRO		1U
#define SI4463_POWER_UP_XTAL 			0U
#define SI4463_POWER_UP_XO_FREQ_HZ		30000000UL

//PART_INFO reply indexes (0 = first byte after CTS), length and expected result
#define SI4463_PART_INFO_CHIPREV_IDX    0U
#define SI4463_PART_INFO_PART_H_IDX    1U
#define SI4463_PART_INFO_PART_L_IDX    2U

#define SI4463_PART_INFO_READ_LEN   3U
#define SI4463_MAX_REPLY_LEN   16U   // longest reply read via READ_CMD_BUFF

#define SI4463_PART_ID_EXPECTED   0x4463U   // PART field for Si4463

//READ_CMD_BUFF reply
#define SI4463_READ_CMD_BUFF_SUCCESSFUL_CTS     0xFFU  



/* ---- Timing (datasheet) ---- */
#define SI4463_SDN_HIGH_MS      1U      // ≥10 µs required (datasheet §3.3.2)
#define SI4463_BOOT_WAIT_MS     15U     // Typical response time (Table 9)
#define SI4463_CTS_TIMEOUT_MS   50U     // Not in datasheet: ~3x worst case (15 ms boot, Table 9)
#define SI4463_SPI_TIMEOUT_MS   10U    // not in datasheet: per-transfer limit, transfers take µs at 2 MHz

/* ---- Return codes ---- */
typedef enum 
{
    SI4463_OK =                 0x00,	// Operation completed successfully
    SI4463_ERR_SPI =            0x01,	// HAL SPI transfer returned non-OK (error/busy/timeout)
    SI4463_ERR_CTS_TIMEOUT =    0x02,	// CTS never read 0xFF within SI4463_CTS_TIMEOUT_MS
    SI4463_ERR_PART_MISMATCH =  0x03,	// PART_INFO returned a part number other than 0x4463
    SI4463_ERR_INVALID_ARG =    0x04,	// NULL pointer or length out of range

} si4463_status_t;

/* ---- Hardware config ---- */
typedef struct
{
	SPI_HandleTypeDef *spi_handle;
	GPIO_TypeDef *cs_port;
	uint16_t cs_pin;
	GPIO_TypeDef *sdn_port;
	uint16_t sdn_pin;
	GPIO_TypeDef *nirq_port;
	uint16_t nirq_pin;

}si4463_config_t;

/* ---- API ---- */
si4463_status_t si4463_init(const si4463_config_t *si4463_config);

si4463_status_t si4463_get_part_info(const si4463_config_t *si4463_config, uint16_t *part_number);


#endif /* SI4463_H */
