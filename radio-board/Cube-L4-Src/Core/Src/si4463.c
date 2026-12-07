#include "si4463.h"

static inline void pull_cs_low(const si4463_config_t *si4463_config){   HAL_GPIO_WritePin(si4463_config->cs_port, si4463_config->cs_pin, GPIO_PIN_RESET);   }

static inline void pull_cs_high(const si4463_config_t *si4463_config){  HAL_GPIO_WritePin(si4463_config->cs_port, si4463_config->cs_pin, GPIO_PIN_SET);     }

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

static si4463_status_t send_command(const si4463_config_t *si4463_config, uint8_t command, const uint8_t *args, uint8_t len_args)
{
    HAL_StatusTypeDef result;

    if ((args == NULL) && (len_args > 0))
    {
        return SI4463_ERR_INVALID_ARG;
    }

    pull_cs_low(si4463_config);

    result = HAL_SPI_Transmit(si4463_config->spi_handle, &command, sizeof(command), SI4463_SPI_TIMEOUT_MS);

    if(result != HAL_OK)
    {
        pull_cs_high(si4463_config);
        return SI4463_ERR_SPI;
    }
    
    if(len_args > 0)
    {
        result = HAL_SPI_Transmit(si4463_config->spi_handle, args, len_args, SI4463_SPI_TIMEOUT_MS);

        if(result != HAL_OK)
        {
            pull_cs_high(si4463_config);
            return SI4463_ERR_SPI;
        }
    }

    pull_cs_high(si4463_config);

    return wait_for_cts(si4463_config);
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
    return SI4463_ERR_INVALID_ARG;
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

