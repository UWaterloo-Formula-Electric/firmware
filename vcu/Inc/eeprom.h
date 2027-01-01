#ifndef __EEPROM_H
#define __EEPROM_H

#include "stm32f7xx_hal.h"
#include "i2c.h"
#include <string.h>

/* AT24C16C I2C address (first 256-byte block, the other blocks are at 0x51 to 0x57) */
#define EEPROM_I2C_ADDRESS    (0x50U << 1)

/* EEPROM configuration */
#define EEPROM_SIZE_BYTES  256U  // Chip is 2048 bytes, driver only uses the first block
#define EEPROM_PAGE_SIZE   16U
#define EEPROM_WRITE_TIMEOUT_MS 10U  // Write cycle is 5 ms max
#define EEPROM_READ_TIMEOUT_MS 10U  // Boot read runs in the FSM task, which has a 20 ms watchdog

/* EEPROM driver initialization */
HAL_StatusTypeDef EEPROM_Init(void);

/* EEPROM operations */
HAL_StatusTypeDef EEPROM_Erase(void);
HAL_StatusTypeDef EEPROM_Write(uint8_t address, const uint8_t *data, uint16_t length);
HAL_StatusTypeDef EEPROM_Read(uint8_t address, uint8_t *data, uint16_t length);

#endif /* __EEPROM_H */
