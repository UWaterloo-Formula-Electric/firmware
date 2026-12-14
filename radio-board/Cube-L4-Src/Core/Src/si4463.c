#include "si4463.h"

/* ---- GPIO helpers ---- */

// Select the radio (CS low)
static inline void pull_cs_low(const si4463_config_t *si4463_config)
{
    HAL_GPIO_WritePin(si4463_config->cs_port, si4463_config->cs_pin, GPIO_PIN_RESET);
}

// Deselect the radio (CS high)
static inline void pull_cs_high(const si4463_config_t *si4463_config)
{
    HAL_GPIO_WritePin(si4463_config->cs_port, si4463_config->cs_pin, GPIO_PIN_SET);
}

// Release the radio from shutdown (SDN low)
static inline void pull_sdn_low(const si4463_config_t *si4463_config)
{
    HAL_GPIO_WritePin(si4463_config->sdn_port, si4463_config->sdn_pin, GPIO_PIN_RESET);
}

// Put the radio in shutdown (SDN high)
static inline void pull_sdn_high(const si4463_config_t *si4463_config)
{
    HAL_GPIO_WritePin(si4463_config->sdn_port, si4463_config->sdn_pin, GPIO_PIN_SET);
}

/* ---- SPI helpers ---- */

// Poll CTS until the radio is ready or the timeout expires
static si4463_status_t wait_for_cts(const si4463_config_t *si4463_config)
{
    HAL_StatusTypeDef result;
    uint8_t Tx[2] = {SI4463_CMD_READ_CMD_BUFF, 0xFF};   // Command and filler byte
    uint8_t Rx[2];                                      // Rx[1] holds CTS

    uint32_t start = HAL_GetTick();

    while ((HAL_GetTick() - start) < SI4463_CTS_TIMEOUT_MS)
    {
        pull_cs_low(si4463_config);
        result = HAL_SPI_TransmitReceive(si4463_config->spi_handle, Tx, Rx, sizeof(Tx), SI4463_SPI_TIMEOUT_MS);
        pull_cs_high(si4463_config);

        // SPI transfer failed
        if (result != HAL_OK)
        {
            return SI4463_ERR_SPI;
        }

        // Radio is ready
        if (Rx[1] == SI4463_READ_CMD_BUFF_SUCCESSFUL_CTS)
        {
            return SI4463_OK;
        }
    }

    // Radio did not become ready in time
    return SI4463_ERR_CTS_TIMEOUT;
}

// Send a command and its arguments, then wait for CTS
static si4463_status_t send_command(const si4463_config_t *si4463_config, uint8_t command, const uint8_t *args, uint8_t len_args)
{
    HAL_StatusTypeDef result;

    // Check inputs
    if ((args == NULL) && (len_args > 0))
    {
        return SI4463_ERR_INVALID_ARG;
    }

    pull_cs_low(si4463_config);

    // Send command byte
    result = HAL_SPI_Transmit(si4463_config->spi_handle, &command, sizeof(command), SI4463_SPI_TIMEOUT_MS);
    if (result != HAL_OK)
    {
        pull_cs_high(si4463_config);
        return SI4463_ERR_SPI;
    }

    // Send argument bytes, if any
    if (len_args > 0)
    {
        result = HAL_SPI_Transmit(si4463_config->spi_handle, args, len_args, SI4463_SPI_TIMEOUT_MS);
        if (result != HAL_OK)
        {
            pull_cs_high(si4463_config);
            return SI4463_ERR_SPI;
        }
    }

    pull_cs_high(si4463_config);

    // Wait for the radio to finish the command
    return wait_for_cts(si4463_config);
}

// Read the reply to the last command
static si4463_status_t read_reply(const si4463_config_t *si4463_config, uint8_t *reply, uint8_t len)
{
    HAL_StatusTypeDef result;
    uint8_t cmd = SI4463_CMD_READ_CMD_BUFF;
    uint8_t cts_rx = 0;

    // Check inputs
    if ((reply == NULL) || (len == 0))
    {
        return SI4463_ERR_INVALID_ARG;
    }

    pull_cs_low(si4463_config);

    // Send READ_CMD_BUFF
    result = HAL_SPI_Transmit(si4463_config->spi_handle, &cmd, 1, SI4463_SPI_TIMEOUT_MS);

    // Read CTS byte
    if (result == HAL_OK)
    {
        result = HAL_SPI_Receive(si4463_config->spi_handle, &cts_rx, 1, SI4463_SPI_TIMEOUT_MS);
    }

    // Read reply bytes
    if (result == HAL_OK)
    {
        result = HAL_SPI_Receive(si4463_config->spi_handle, reply, len, SI4463_SPI_TIMEOUT_MS);
    }

    pull_cs_high(si4463_config);

    // SPI transfer failed
    if (result != HAL_OK)
    {
        return SI4463_ERR_SPI;
    }

    // Reply is only valid if the radio was ready
    if (cts_rx != SI4463_READ_CMD_BUFF_SUCCESSFUL_CTS)
    {
        return SI4463_ERR_CTS_TIMEOUT;
    }

    return SI4463_OK;
}

/* ---- Public API ---- */

/**
 * @brief  Reset the radio using SDN and power it up with POWER_UP.
 *
 * @param[in]  si4463_config  Hardware config. Must not be NULL.
 *
 * @return SI4463_OK, SI4463_ERR_INVALID_ARG, SI4463_ERR_SPI,
 *         or SI4463_ERR_CTS_TIMEOUT.
 *
 * @note   Blocking (about 16 ms). Call before any other si4463_ function.
 */
si4463_status_t si4463_init(const si4463_config_t *si4463_config)
{
    si4463_status_t result;
    uint8_t power_up_args[6] = {0};

    // Check inputs
    if ((si4463_config == NULL) || (si4463_config->spi_handle == NULL))
    {
        return SI4463_ERR_INVALID_ARG;
    }

    // Deselect the radio
    pull_cs_high(si4463_config);

    // Hold the radio in shutdown (datasheet 3.3.2)
    pull_sdn_high(si4463_config);
    HAL_Delay(SI4463_SDN_HIGH_MS);

    // Release shutdown and wait for boot (datasheet Table 9)
    pull_sdn_low(si4463_config);
    HAL_Delay(SI4463_BOOT_WAIT_MS);

    // Wait until the radio is ready
    result = wait_for_cts(si4463_config);
    if (result != SI4463_OK)
    {
        return result;
    }

    // Build POWER_UP arguments
    power_up_args[0] = (SI4463_POWER_UP_BOOT_NO_PATCH << 7) | (SI4463_POWER_UP_FUNC_PRO << 0);   // Boot options
    power_up_args[1] = SI4463_POWER_UP_XTAL;                                                    // Crystal, not TCXO
    power_up_args[2] = (uint8_t)(SI4463_POWER_UP_XO_FREQ_HZ >> 24);                             // Crystal frequency, MSB first
    power_up_args[3] = (uint8_t)(SI4463_POWER_UP_XO_FREQ_HZ >> 16);
    power_up_args[4] = (uint8_t)(SI4463_POWER_UP_XO_FREQ_HZ >> 8);
    power_up_args[5] = (uint8_t)(SI4463_POWER_UP_XO_FREQ_HZ >> 0);

    // Send POWER_UP
    return send_command(si4463_config, SI4463_CMD_POWER_UP, power_up_args, sizeof(power_up_args));
}

/**
 * @brief  Read the part number using PART_INFO.
 *
 * @param[in]  si4463_config  Hardware config. Must not be NULL.
 * @param[out] part_number    Part number read from the radio. Must not be NULL.
 *
 * @return SI4463_OK, SI4463_ERR_INVALID_ARG, SI4463_ERR_SPI,
 *         SI4463_ERR_CTS_TIMEOUT, or SI4463_ERR_PART_MISMATCH.
 *
 * @note   Call si4463_init() first.
 */
si4463_status_t si4463_get_part_info(const si4463_config_t *si4463_config, uint16_t *part_number)
{
    si4463_status_t result;
    uint8_t part_info_reply[SI4463_PART_INFO_READ_LEN];

    // Check inputs
    if ((si4463_config == NULL) || (si4463_config->spi_handle == NULL) || (part_number == NULL))
    {
        return SI4463_ERR_INVALID_ARG;
    }

    // Send PART_INFO command
    result = send_command(si4463_config, SI4463_CMD_PART_INFO, NULL, 0);
    if (result != SI4463_OK)
    {
        return result;
    }

    // Read reply bytes
    result = read_reply(si4463_config, part_info_reply, sizeof(part_info_reply));
    if (result != SI4463_OK)
    {
        return result;
    }

    // Combine high and low bytes into part number
    *part_number = ((uint16_t)part_info_reply[SI4463_PART_INFO_PART_H_IDX] << 8) |
                   ((uint16_t)part_info_reply[SI4463_PART_INFO_PART_L_IDX] << 0);

    // Check part number matches Si4463
    if (*part_number != SI4463_PART_ID_EXPECTED)
    {
        return SI4463_ERR_PART_MISMATCH;
    }

    return SI4463_OK;
}