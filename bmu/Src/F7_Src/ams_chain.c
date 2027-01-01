/**
 * @file    ams_chain.c
 * @brief   Reaches every AMS chip over the isoSPI ring, even with one broken link
 * @details The chips are in a line, and each passes messages on to the next. Both ends of the line come back to the BMU,
 * so it can talk into either one. From CS1 device 0 answers first, from CS2 the last device does:
 *
 *      BMU CS1 -- dev 0 -- dev 1 -- ... -- dev 8 -- dev 9 -- BMU CS2
 *
 * Normally only CS1 is used. If a link breaks, CS1 reaches the chips before it and CS2 the ones after it:
 *
 *      BMU CS1 -- dev 0 -- ... -- dev 3 --X-- dev 4 -- ... -- dev 9 -- BMU CS2
 *
 * 1. chain_roll_call, at the start of each battery pass, checks that every chip answers, and picks the end(s) to use
 * 2. chain_write and chain_read then go through the end(s) in use, one after the other, since they share one SPI bus.
 *    Data is always in device order, so nothing outside this file has to know which end was used
 *
 * Once a break is found its mode is kept until the BMU resets, so a link that comes and goes doesn't cause repeated
 * switching. Two breaks, or a dead chip, leave chips that neither end reaches: reads fail and the AMS faults.
 */

#include <stdio.h>
#include <string.h>

#include "ams_chain.h"

typedef enum {
    CHAIN_CS1_ONLY, // Normal
    CHAIN_SPLIT,    // A link is broken: CS1 reaches the devices before it, CS2 the ones after it
    CHAIN_CS2_ONLY, // The link from the BMU to device 0 is broken, so CS2 reaches every device
} ChainMode_t;

static ChainMode_t chainMode = CHAIN_CS1_ONLY;

static bool sideInUse(ChainSide_t side)
{
    return chainMode == CHAIN_SPLIT || chainMode == ((side == CHAIN_CS1) ? CHAIN_CS1_ONLY : CHAIN_CS2_ONLY);
}

int batt_spi_wakeup(bool sleeping)
{
    for (ChainSide_t side = CHAIN_CS1; side < NUM_CHAIN_SIDES; side++) {
        if (sideInUse(side)) {
            batt_spi_wakeup_side(side, sleeping);
        }
    }
    return 0;
}

HAL_StatusTypeDef batt_spi_tx(uint8_t *txBuffer, size_t len)
{
    HAL_StatusTypeDef status = HAL_OK;
    for (ChainSide_t side = CHAIN_CS1; side < NUM_CHAIN_SIDES; side++) {
        if (sideInUse(side) && batt_spi_tx_side(side, txBuffer, len) != HAL_OK) {
            status = HAL_ERROR;
        }
    }
    return status;
}

// The older chips only use the two functions above, and always CS1
#if LTC_CHIP == ADBMS_CHIP_6830B

/* ---------------------------------------------- Writing and reading ---------------------------------------------- */

// The device at a position in the line, counting from the end being used
static int deviceAt(ChainSide_t side, int position)
{
    return (side == CHAIN_CS1) ? position : (NUM_DEVICES - 1 - position);
}

HAL_StatusTypeDef chain_write(uint8_t cmdByte0, uint8_t cmdByte1,
                              uint8_t data[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE])
{
    uint8_t txBuffer[COMMAND_SIZE + PEC_SIZE + ((BATT_CONFIG_SIZE + PEC_SIZE) * NUM_DEVICES)];
    uint8_t ordered[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE];
    HAL_StatusTypeDef status = HAL_OK;

    for (ChainSide_t side = CHAIN_CS1; side < NUM_CHAIN_SIDES; side++) {
        if (!sideInUse(side)) {
            continue;
        }
        // batt_format_write_config_command expects the data in the order the devices sit from this end
        for (int position = 0; position < NUM_DEVICES; position++) {
            const int device = deviceAt(side, position);
            memcpy(ordered[position / NUM_LTC_CHIPS_PER_BOARD][position % NUM_LTC_CHIPS_PER_BOARD],
                   data[device / NUM_LTC_CHIPS_PER_BOARD][device % NUM_LTC_CHIPS_PER_BOARD], BATT_CONFIG_SIZE);
        }
        if (batt_format_write_config_command(cmdByte0, cmdByte1, txBuffer, ordered, BATT_CONFIG_SIZE) != HAL_OK
            || batt_spi_tx_side(side, txBuffer, sizeof(txBuffer)) != HAL_OK) {
            status = HAL_ERROR;
        }
    }
    return status;
}

// One try at a read through one end, whether it's in use or not. Only fills in devices that aren't ok yet
static HAL_StatusTypeDef readFromSide(ChainSide_t side, ChainRead_t *read, bool fullWake)
{
    const size_t responseSize = read->size + PEC_SIZE;
    const size_t bufferSize = COMMAND_SIZE + PEC_SIZE + (responseSize * NUM_DEVICES);
    uint8_t rxBuffer[bufferSize];
    uint8_t txBuffer[bufferSize];
    memset(rxBuffer, 0xFF, bufferSize);
    memset(txBuffer, 0xFF, bufferSize);

    batt_spi_wakeup_side(side, fullWake);
    if (batt_format_command(read->cmdByte0, read->cmdByte1, txBuffer) != HAL_OK
        || spi_tx_rx_side(side, txBuffer, rxBuffer, bufferSize) != HAL_OK) {
        return HAL_ERROR;
    }

    for (int position = 0; position < NUM_DEVICES; position++) {
        const int device = deviceAt(side, position);
        uint8_t *response = &rxBuffer[COMMAND_SIZE + PEC_SIZE + (position * responseSize)];
        if (read->deviceOk[device]) {
            continue;
        }
        if (checkPECData(response, read->size) == HAL_OK) {
            memcpy(&read->data[device * read->size], response, read->size);
            read->deviceOk[device] = true;
        }
        // The line stays high when nothing answers
        for (size_t b = 0; b < responseSize; b++) {
            if (response[b] != 0xFF) {
                read->replied[device] = true;
                break;
            }
        }
    }
    return HAL_OK;
}

bool chain_all_ok(const ChainRead_t *read)
{
    for (int device = 0; device < NUM_DEVICES; device++) {
        if (!read->deviceOk[device]) {
            return false;
        }
    }
    return true;
}

HAL_StatusTypeDef chain_read(ChainRead_t *read, bool fullWake)
{
    HAL_StatusTypeDef status = HAL_OK;
    memset(read->replied, 0, sizeof(read->replied));
    for (ChainSide_t side = CHAIN_CS1; side < NUM_CHAIN_SIDES; side++) {
        if (sideInUse(side) && !chain_all_ok(read) && readFromSide(side, read, fullWake) != HAL_OK) {
            status = HAL_ERROR;
        }
    }
    return status;
}

/* --------------------------------------------------- Roll call --------------------------------------------------- */

// RDCFGA. The roll call only needs an answer with a good PEC, and reading the config changes nothing in the chips
#define ROLL_CALL_CMD_BYTE0 0x00
#define ROLL_CALL_CMD_BYTE1 0x02

// How long to leave the chain quiet before using it from its other end, so every isoSPI port has gone idle and takes
// its direction from whichever end speaks next. tIDLE is 6.7 ms at most on the ADBMS6822
#define CHAIN_IDLE_WAIT_MS 10
// The least time between testing both ends, which takes about 100 ms. With a dead chip every roll call fails, so testing
// on each one would hold up the AMS fault
#define BOTH_ENDS_TEST_MIN_PERIOD_MS 500

// See chain_get_break
static int chainBreak = CHAIN_NOT_BROKEN;

static bool bothEndsTested = false;
static TickType_t lastBothEndsTestTick = 0;

// How many devices in a row answer from one end
static int countAnswering(ChainSide_t side)
{
    uint8_t data[NUM_DEVICES * BATT_CONFIG_SIZE];
    ChainRead_t read = {
        .cmdByte0 = ROLL_CALL_CMD_BYTE0, .cmdByte1 = ROLL_CALL_CMD_BYTE1, .size = BATT_CONFIG_SIZE, .data = data,
    };
    for (int attempt = 0; attempt <= AMS_READ_RETRIES && !chain_all_ok(&read); attempt++) {
        // A retry wakes the whole chain from sleep, in case a chip reset or slept
        (void)readFromSide(side, &read, attempt > 0);
    }

    int count = 0;
    while (count < NUM_DEVICES && read.deviceOk[deviceAt(side, count)]) {
        count++;
    }
    return count;
}

static void waitForChainIdle(void)
{
    // A tick more, since vTaskDelay can return up to a tick early
    vTaskDelay(pdMS_TO_TICKS(CHAIN_IDLE_WAIT_MS) + 1);
}

// Counts the devices that answer from each end. The end in use gets counted again here, after its roll call failed, so a
// burst of noise that has passed by now isn't taken for a break
static void testBothEnds(int answering[NUM_CHAIN_SIDES])
{
    waitForChainIdle();
    answering[CHAIN_CS2] = countAnswering(CHAIN_CS2);
    waitForChainIdle();
    answering[CHAIN_CS1] = countAnswering(CHAIN_CS1);
    waitForChainIdle();

    bothEndsTested = true;
    lastBothEndsTestTick = xTaskGetTickCount();
}

// Picks the mode that reaches every device, and sets where the break is. False if there isn't one
static bool chooseMode(const int answering[NUM_CHAIN_SIDES])
{
    if (answering[CHAIN_CS1] == NUM_DEVICES) {
        // Only gets here if CS2 was in use and stopped reaching them all, so it's the return link that is broken
        chainMode = CHAIN_CS1_ONLY;
        chainBreak = NUM_DEVICES;
    } else if (answering[CHAIN_CS2] == NUM_DEVICES) {
        chainMode = CHAIN_CS2_ONLY;
        chainBreak = answering[CHAIN_CS1];
    } else if (answering[CHAIN_CS1] + answering[CHAIN_CS2] >= NUM_DEVICES) {
        chainMode = CHAIN_SPLIT;
        chainBreak = answering[CHAIN_CS1];
    } else {
        return false;
    }
    return true;
}

bool chain_roll_call(void)
{
    if (chainMode == CHAIN_SPLIT) {
        return false; // Nothing more to try
    }
    if (bothEndsTested && xTaskGetTickCount() - lastBothEndsTestTick < pdMS_TO_TICKS(BOTH_ENDS_TEST_MIN_PERIOD_MS)) {
        return false;
    }

    const ChainSide_t sideNow = (chainMode == CHAIN_CS1_ONLY) ? CHAIN_CS1 : CHAIN_CS2;
    if (countAnswering(sideNow) == NUM_DEVICES) {
        return false; // The usual case
    }

    int answering[NUM_CHAIN_SIDES];
    testBothEnds(answering);
    if (answering[sideNow] == NUM_DEVICES) {
        ERROR_PRINT("AMS chain: every device answers again, link not broken\n");
        return false;
    }
    if (!chooseMode(answering)) {
        ERROR_PRINT("AMS chain: dev %d to %d don't answer from either end\n", answering[CHAIN_CS1],
                    NUM_DEVICES - 1 - answering[CHAIN_CS2]);
        return false;
    }

    char status[112];
    chain_format_status(status, sizeof(status));
    ERROR_PRINT("WARN: AMS chain: %s\n", status);
    return true;
}

HAL_StatusTypeDef chain_check_return_link(void)
{
    // Only means something while the ring is whole
    if (chainBreak != CHAIN_NOT_BROKEN) {
        return HAL_OK;
    }
    waitForChainIdle();
    const int answering = countAnswering(CHAIN_CS2);
    waitForChainIdle();
    if (answering == NUM_DEVICES) {
        DEBUG_PRINT("AMS chain: every device answers from both ends\n");
        return HAL_OK;
    }
    chainBreak = NUM_DEVICES;
    ERROR_PRINT("WARN: AMS chain: only %d of %d devices answer through CS2, so there's no backup if a link breaks\n",
                answering, NUM_DEVICES);
    return HAL_ERROR;
}

/* ----------------------------------------------------- State ----------------------------------------------------- */

bool chain_is_beside_split(int device)
{
    return chainMode == CHAIN_SPLIT && (device == chainBreak - 1 || device == chainBreak);
}

int chain_get_break(void)
{
    return chainBreak;
}

void chain_format_status(char *buf, size_t len)
{
    static const char *const readFrom[] = {
        [CHAIN_CS1_ONLY] = "CS1", [CHAIN_SPLIT] = "both ends", [CHAIN_CS2_ONLY] = "CS2",
    };
    const int devicesPerSegment = NUM_LTC_CHIPS_PER_BOARD * NUM_BOARDS_PER_SEGMENT;

    if (chainBreak == CHAIN_NOT_BROKEN) {
        snprintf(buf, len, "ok, read from %s", readFrom[chainMode]);
    } else if (chainBreak == 0) {
        snprintf(buf, len, "link from BMU to segment 1 broken, read from %s", readFrom[chainMode]);
    } else if (chainBreak == NUM_DEVICES) {
        snprintf(buf, len, "return link from segment %d broken, read from %s", NUM_SEGMENTS, readFrom[chainMode]);
    } else {
        snprintf(buf, len, "link between dev %d (segment %d) and dev %d (segment %d) broken, read from %s",
                 chainBreak - 1, (chainBreak - 1) / devicesPerSegment + 1,
                 chainBreak, chainBreak / devicesPerSegment + 1, readFrom[chainMode]);
    }
}

#endif
