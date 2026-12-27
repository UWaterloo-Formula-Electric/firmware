#include "eeprom.h"

// The chip NACKs its address until its internal write finishes. HAL_I2C_IsDeviceReady() retries a NACK immediately, so
// a trial count runs out in well under a write cycle, poll against a deadline instead
static HAL_StatusTypeDef waitForWriteComplete(void)
{
    uint32_t startTick = HAL_GetTick();

    do {
        if (HAL_I2C_IsDeviceReady(&hi2c1, EEPROM_I2C_ADDRESS, 1, EEPROM_WRITE_TIMEOUT_MS) == HAL_OK) {
            return HAL_OK;
        }
    } while (HAL_GetTick() - startTick <= EEPROM_WRITE_TIMEOUT_MS);

    return HAL_TIMEOUT;
}

HAL_StatusTypeDef EEPROM_Init(void)
{
    return HAL_I2C_IsDeviceReady(&hi2c1,
                                 EEPROM_I2C_ADDRESS,
                                 3,
                                 100);
}

HAL_StatusTypeDef EEPROM_Erase(void)
{
    uint8_t erase_buffer[EEPROM_PAGE_SIZE];
    HAL_StatusTypeDef status;

    /* Fill buffer with erased value */
    memset(erase_buffer, 0x00, sizeof(erase_buffer));

    /* Erase EEPROM page by page */
    for (uint16_t address = 0; address < EEPROM_SIZE_BYTES;
         address += EEPROM_PAGE_SIZE)
    {
        status = HAL_I2C_Mem_Write(&hi2c1,
                                  EEPROM_I2C_ADDRESS,
                                  address,
                                  I2C_MEMADD_SIZE_8BIT,
                                  erase_buffer,
                                  EEPROM_PAGE_SIZE,
                                  100);

        if (status != HAL_OK)
        {
            return status;
        }

        /* Wait for EEPROM internal write cycle to finish */
        status = waitForWriteComplete();

        if (status != HAL_OK)
        {
            return status;
        }
    }

    return HAL_OK;
}

HAL_StatusTypeDef EEPROM_Write(uint8_t address,
                               const uint8_t *data,
                               uint16_t length)
{
    HAL_StatusTypeDef status;
    uint16_t bytes_to_write;

    if (data == NULL || length == 0U)
    {
        return HAL_ERROR;
    }

    if (((uint16_t)address + length) > EEPROM_SIZE_BYTES)
    {
        return HAL_ERROR;
    }

    while (length > 0U)
    {
        /* Calculate bytes remaining in the current page */
        bytes_to_write = EEPROM_PAGE_SIZE -
                         (address % EEPROM_PAGE_SIZE);

        if (bytes_to_write > length)
        {
            bytes_to_write = length;
        }

        status = HAL_I2C_Mem_Write(&hi2c1,
                                   EEPROM_I2C_ADDRESS,
                                   address,
                                   I2C_MEMADD_SIZE_8BIT,
                                   (uint8_t *)data,
                                   bytes_to_write,
                                   100);

        if (status != HAL_OK)
        {
            return status;
        }

        /* Wait for the EEPROM write cycle to complete */
        status = waitForWriteComplete();

        if (status != HAL_OK)
        {
            return status;
        }

        /* Advance to the next chunk */
        address += bytes_to_write;
        data += bytes_to_write;
        length -= bytes_to_write;
    }

    return HAL_OK;
}

HAL_StatusTypeDef EEPROM_Read(uint8_t address,
                              uint8_t *data,
                              uint16_t length)
{
    if (data == NULL || length == 0U)
    {
        return HAL_ERROR;
    }

    if (((uint16_t)address + length) > EEPROM_SIZE_BYTES)
    {
        return HAL_ERROR;
    }

    // HAL_I2C_Mem_Read() waits 25 ms for a busy bus whatever the timeout, which would overrun the FSM task's watchdog
    if (__HAL_I2C_GET_FLAG(&hi2c1, I2C_FLAG_BUSY) == SET)
    {
        return HAL_BUSY;
    }

    return HAL_I2C_Mem_Read(&hi2c1,
                            EEPROM_I2C_ADDRESS,
                            address,
                            I2C_MEMADD_SIZE_8BIT,
                            data,
                            length,
                            EEPROM_READ_TIMEOUT_MS);
}
