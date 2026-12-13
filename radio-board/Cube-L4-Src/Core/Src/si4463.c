#include "si4463.h"

static inline void pull_cs_low(const si4463_config_t *si4463_config){   HAL_GPIO_WritePin(si4463_config->cs_port, si4463_config->cs_pin, GPIO_PIN_RESET);   }

static inline void pull_cs_high(const si4463_config_t *si4463_config){  HAL_GPIO_WritePin(si4463_config->cs_port, si4463_config->cs_pin, GPIO_PIN_SET);     }

static inline void pull_sdn_low(const si4463_config_t *si4463_config){HAL_GPIO_WritePin(si4463_config->sdn_port, si4463_config->sdn_pin, GPIO_PIN_RESET);}

static inline void pull_sdn_high(const si4463_config_t *si4463_config){HAL_GPIO_WritePin(si4463_config->sdn_port, si4463_config->sdn_pin, GPIO_PIN_SET);}

/* Poll READ_CMD_BUFF until the radio reports CTS (0xFF) or the timeout expires. */
static si4463_status_t wait_for_cts(const si4463_config_t *si4463_config)
{
    uint8_t dummybyte = 0xFF;
    HAL_StatusTypeDef result;
    uint8_t Tx[2] = {SI4463_CMD_READ_CMD_BUFF, dummybyte};  // command + filler byte to clock out CTS
    uint8_t Rx[2];                                          // Rx[1] holds CTS

    uint32_t start = HAL_GetTick();

    while ((HAL_GetTick() - start) < SI4463_CTS_TIMEOUT_MS)
    {
        pull_cs_low(si4463_config);
        result = HAL_SPI_TransmitReceive(si4463_config->spi_handle, Tx, Rx, sizeof(Tx), SI4463_SPI_TIMEOUT_MS);
        pull_cs_high(si4463_config);

        // SPI peripheral failed (error, busy or transfer timeout)
        if (result != HAL_OK)
        {
            return SI4463_ERR_SPI;
        }

        // Radio ready for the next command
        if (Rx[1] == SI4463_READ_CMD_BUFF_SUCCESSFUL_CTS)
        {
            return SI4463_OK;
        }
    }

    // Radio never reported ready within SI4463_CTS_TIMEOUT_MS
    return SI4463_ERR_CTS_TIMEOUT;
}

/* Send a command byte plus optional argument bytes in one CS frame, then wait for CTS. */
static si4463_status_t send_command(const si4463_config_t *si4463_config, uint8_t command, const uint8_t *args, uint8_t len_args)
{
    HAL_StatusTypeDef result;

    // args may be NULL only when there are no argument bytes
    if ((args == NULL) && (len_args > 0))
    {
        return SI4463_ERR_INVALID_ARG;
    }

    pull_cs_low(si4463_config);

    // Command byte
    result = HAL_SPI_Transmit(si4463_config->spi_handle, &command, sizeof(command), SI4463_SPI_TIMEOUT_MS);
    if (result != HAL_OK)
    {
        pull_cs_high(si4463_config);
        return SI4463_ERR_SPI;
    }

    // Argument bytes, same CS frame (skipped for commands with no arguments, e.g. PART_INFO)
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

    // Radio must finish processing before the next command (or before its reply is read)
    return wait_for_cts(si4463_config);
}

/* Read the reply to the last command: send READ_CMD_BUFF, check CTS, then read len reply bytes. */
static si4463_status_t read_reply(const si4463_config_t *si4463_config, uint8_t *reply, uint8_t len)
{
    HAL_StatusTypeDef result;
    uint8_t cmd = SI4463_CMD_READ_CMD_BUFF;   // send reply
    uint8_t cts_rx = 0;                       // first byte back: 0xFF = reply valid

    // Need somewhere to put the reply, and at least one byte to read
    if ((reply == NULL) || (len == 0))
    {
        return SI4463_ERR_INVALID_ARG;
    }

    pull_cs_low(si4463_config);

    // Each step only runs if the previous one succeeded
    result = HAL_SPI_Transmit(si4463_config->spi_handle, &cmd, 1, SI4463_SPI_TIMEOUT_MS);

    if (result == HAL_OK)
    {
        // CTS byte, kept out of the caller's buffer
        result = HAL_SPI_Receive(si4463_config->spi_handle, &cts_rx, 1, SI4463_SPI_TIMEOUT_MS);
    }

    if (result == HAL_OK)
    {
        // Reply bytes, straight into the caller's buffer
        result = HAL_SPI_Receive(si4463_config->spi_handle, reply, len, SI4463_SPI_TIMEOUT_MS);
    }

    // Released exactly once, on every path
    pull_cs_high(si4463_config);

    // Any of the three SPI calls failed
    if (result != HAL_OK)
    {
        return SI4463_ERR_SPI;
    }

    // Radio wasn't ready: the reply bytes are not valid
    if (cts_rx != SI4463_READ_CMD_BUFF_SUCCESSFUL_CTS)
    {
        return SI4463_ERR_CTS_TIMEOUT;
    }

    return SI4463_OK;
}

/**
 * @brief  Reset the radio via SDN and power it up with POWER_UP.
 *
 * @param[in]  si4463_config  Hardware config (SPI handle, pins). Must not be NULL.
 *
 * @return SI4463_OK on success, SI4463_ERR_INVALID_ARG if config is NULL,
 *         SI4463_ERR_SPI on SPI failure, SI4463_ERR_CTS_TIMEOUT if the radio
 *         never became ready.
 *
 * @note   Blocking (~16 ms). Call before any other si4463_ function.
 */
si4463_status_t si4463_init(const si4463_config_t *si4463_config)
{
    si4463_status_t result;
    uint8_t command;
    uint8_t power_up_args[6] = {0};

    // Config and its SPI handle must exist (config checked first so -> is safe)
    if ((si4463_config == NULL) || (si4463_config->spi_handle == NULL))
    {
        return SI4463_ERR_INVALID_ARG;
    }

    // Deselect the radio before resetting it
    pull_cs_high(si4463_config);

    // Reset: hold SDN high (shutdown) for >= 10 us, datasheet §3.3.2
    pull_sdn_high(si4463_config);
    HAL_Delay(SI4463_SDN_HIGH_MS);

    // Release SDN and wait for the radio to boot, datasheet Table 9
    pull_sdn_low(si4463_config);
    HAL_Delay(SI4463_BOOT_WAIT_MS);

    // Confirm the radio is ready before sending POWER_UP
    result = wait_for_cts(si4463_config);
    if (result != SI4463_OK)
    {
        return result;
    }

    // POWER_UP arguments (EZRadioPRO API REVB1)
    command = SI4463_CMD_POWER_UP;
    power_up_args[0] = (SI4463_POWER_UP_BOOT_NO_PATCH << 7) | (SI4463_POWER_UP_FUNC_PRO << 0);  // BOOT_OPTIONS: no patch, PRO mode
    power_up_args[1] = SI4463_POWER_UP_XTAL << 0;                                              // XTAL_OPTIONS: crystal, not TCXO
    power_up_args[2] = (uint8_t)(SI4463_POWER_UP_XO_FREQ_HZ >> 24);                            // XO_FREQ, MSB first
    power_up_args[3] = (uint8_t)(SI4463_POWER_UP_XO_FREQ_HZ >> 16);
    power_up_args[4] = (uint8_t)(SI4463_POWER_UP_XO_FREQ_HZ >> 8);
    power_up_args[5] = (uint8_t)(SI4463_POWER_UP_XO_FREQ_HZ >> 0);                             // XO_FREQ, LSB

    // Send POWER_UP (send_command waits for CTS afterwards)
    return send_command(si4463_config, command, power_up_args, sizeof(power_up_args));
}


/**
 * @brief  Read the radio's 16-bit part number with PART_INFO (expect 0x4463).
 *
 * @param[in]  si4463_config  Hardware config. Must not be NULL.
 * @param[out] part_number    Receives the part number. Must not be NULL.
 *
 * @return SI4463_OK on success, SI4463_ERR_INVALID_ARG if a pointer is NULL,
 *         SI4463_ERR_SPI on SPI failure, SI4463_ERR_CTS_TIMEOUT if no CTS.
 *
 * @note   Call si4463_init() first.
 */
si4463_status_t si4463_get_part_info(const si4463_config_t *si4463_config, uint16_t *part_number)
{
    return SI4463_ERR_INVALID_ARG;
}

