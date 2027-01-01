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
 * 1. chain_roll_call, at the start of each battery pass, checks that every chip answers and has had every command, and
 *    picks the end(s) to use
 * 2. chain_write and chain_read then go through the end(s) in use, one after the other, since they share one SPI bus.
 *    Data is always in device order, so nothing outside this file has to know which end was used
 *
 * A loose link, which keeps losing messages but may work whenever it's tested, is left out like a broken one. Once a
 * link is left out that's kept until the BMU resets, so one that comes and goes doesn't cause repeated switching. Two
 * breaks, or a dead chip, leave chips that neither end reaches: reads fail and the AMS faults.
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

// Commands sent since the last roll call, see missedCommands
static uint32_t commandsSent = 0;

static void countCommand(void)
{
    batt_ams_claim(); // First, or a command that has to wait for a roll call in another task gets counted in it
    commandsSent++;
}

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
    countCommand();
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
    countCommand();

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

    int reach = 0; // Devices up to the last one that answered this try
    for (int position = 0; position < NUM_DEVICES; position++) {
        const int device = deviceAt(side, position);
        uint8_t *response = &rxBuffer[COMMAND_SIZE + PEC_SIZE + (position * responseSize)];
        const bool responseOk = checkPECData(response, read->size) == HAL_OK;
        if (responseOk) {
            reach = position + 1;
        }
        if (read->deviceOk[device]) {
            continue;
        }
        if (responseOk) {
            memcpy(&read->data[device * read->size], response, read->size);
            read->commandCount[device] = response[read->size] >> 2; // Shares a byte with the top of the PEC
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
    if (NUM_DEVICES - reach > read->cutOff) {
        read->cutOff = NUM_DEVICES - reach;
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

// The most devices cut off in a read that failed since the last roll call
static int failedReadCutOff = 0;

void chain_note_failed_read(const ChainRead_t *read)
{
    if (read->cutOff > failedReadCutOff) {
        failedReadCutOff = read->cutOff;
    }
}

/* --------------------------------------------------- Roll call --------------------------------------------------- */

// RDCFGA. The roll call only needs an answer with a good PEC, and reading the config changes nothing in the chips
#define ROLL_CALL_CMD_BYTE0 0x00
#define ROLL_CALL_CMD_BYTE1 0x02

// How long to leave the chain quiet before using it from its other end, so every isoSPI port has gone idle and takes
// its direction from whichever end speaks next. tIDLE is 6.7 ms at most on the ADBMS6822
#define CHAIN_IDLE_WAIT_MS 10
// The least time between tests of both ends while there are devices that neither reaches. A test takes about 100 ms and
// every roll call fails then, so testing on each one would hold up the AMS fault
#define BOTH_ENDS_TEST_MIN_PERIOD_MS 500
// How high linkLosses gets before a link counts as loose. Losing a message now and then can be noise. Has to stay under
// MAX_ERROR_COUNT (batteries.c), since the battery task's reads can fail every time too
#define LOOSE_LINK_LOSSES 3
// How often to check the return link, which nothing uses while the ring is whole. Takes about 25 ms
#define RETURN_LINK_CHECK_PERIOD_MS 10000

// See chain_get_break
static int chainBreak = CHAIN_NOT_BROKEN;

// For each link: goes up when a roll call finds that it lost messages, and down when all is well
static int linkLosses[NUM_DEVICES + 1] = {0};

// The last test found devices that neither end reaches
static bool devicesCutOff = false;
static TickType_t lastBothEndsTestTick = 0;
static TickType_t lastReturnLinkCheckTick = 0;

// What came of calling every device from one end. Both count from that end
typedef struct {
    int answering; // Devices in a row that answered
    int steady;    // Devices before a link that lost a try, or a command or failed read since the last roll call
} RollCall_t;

// Each device counts the commands it gets (not reads), from 1 to 63 and then from 1 again (data sheet p. 53). So the
// ones past a link that lost a command since the last roll call are behind, even if the link works again by now
static bool missedCommands(const ChainRead_t *read, int device)
{
    static uint8_t lastCount[NUM_DEVICES];
    static bool lastCountKnown[NUM_DEVICES];

    const uint8_t expected = (commandsSent == 0) ? lastCount[device] : (lastCount[device] + commandsSent - 1) % 63 + 1;
    const bool missed = lastCountKnown[device] && read->deviceOk[device] && read->commandCount[device] != expected;
    lastCount[device] = read->commandCount[device];
    lastCountKnown[device] = read->deviceOk[device];
    return missed;
}

// Calls every device from one end
static RollCall_t callDevices(ChainSide_t side)
{
    uint8_t data[NUM_DEVICES * BATT_CONFIG_SIZE];
    ChainRead_t read = {
        .cmdByte0 = ROLL_CALL_CMD_BYTE0, .cmdByte1 = ROLL_CALL_CMD_BYTE1, .size = BATT_CONFIG_SIZE, .data = data,
    };
    for (int attempt = 0; attempt <= AMS_READ_RETRIES && !chain_all_ok(&read); attempt++) {
        // A retry wakes the whole chain from sleep, in case a chip reset or slept
        (void)readFromSide(side, &read, attempt > 0);
    }

    RollCall_t call = { 0 };
    while (call.answering < NUM_DEVICES && read.deviceOk[deviceAt(side, call.answering)]) {
        call.answering++;
    }

    // A link that lost a command did so for every device past it. A device that is behind on its own has reset
    int upToDate = 0;
    for (int position = 0; position < NUM_DEVICES; position++) {
        const int device = deviceAt(side, position);
        if (!missedCommands(&read, device) && read.deviceOk[device]) {
            upToDate = position + 1;
        }
    }
    const int cutOff = (read.cutOff > failedReadCutOff) ? read.cutOff : failedReadCutOff;
    call.steady = (upToDate < NUM_DEVICES - cutOff) ? upToDate : NUM_DEVICES - cutOff;
    commandsSent = 0;
    failedReadCutOff = 0;
    return call;
}

void chain_wait_idle(void)
{
    // A tick more, since vTaskDelay can return up to a tick early
    vTaskDelay(pdMS_TO_TICKS(CHAIN_IDLE_WAIT_MS) + 1);
}

// Calls the devices from each end. The end in use gets another go here, after its roll call failed, so a burst of noise
// that has passed by now isn't taken for a break
static void testBothEnds(RollCall_t calls[NUM_CHAIN_SIDES])
{
    chain_wait_idle();
    calls[CHAIN_CS2] = callDevices(CHAIN_CS2);
    chain_wait_idle();
    calls[CHAIN_CS1] = callDevices(CHAIN_CS1);
    chain_wait_idle();
    lastBothEndsTestTick = xTaskGetTickCount();
}

// Which link it is, in words
static void formatLink(char *buf, size_t len, int link)
{
    const int devicesPerSegment = NUM_LTC_CHIPS_PER_BOARD * NUM_BOARDS_PER_SEGMENT;

    if (link == 0) {
        snprintf(buf, len, "link from BMU to segment 1");
    } else if (link == NUM_DEVICES) {
        snprintf(buf, len, "return link from segment %d", NUM_SEGMENTS);
    } else {
        snprintf(buf, len, "link between dev %d (segment %d) and dev %d (segment %d)", link - 1,
                 (link - 1) / devicesPerSegment + 1, link, link / devicesPerSegment + 1);
    }
}

bool chain_roll_call(void)
{
    if (chainMode == CHAIN_SPLIT) {
        return false; // Nothing more to try
    }
    if (devicesCutOff && xTaskGetTickCount() - lastBothEndsTestTick < pdMS_TO_TICKS(BOTH_ENDS_TEST_MIN_PERIOD_MS)) {
        return false;
    }

    const ChainSide_t sideNow = (chainMode == CHAIN_CS1_ONLY) ? CHAIN_CS1 : CHAIN_CS2;
    const RollCall_t now = callDevices(sideNow);
    if (now.steady == NUM_DEVICES) {
        // The usual case
        for (int link = 0; link <= NUM_DEVICES; link++) {
            if (linkLosses[link] > 0) {
                linkLosses[link]--;
            }
        }
        devicesCutOff = false;
        if (now.answering == NUM_DEVICES
            && xTaskGetTickCount() - lastReturnLinkCheckTick >= pdMS_TO_TICKS(RETURN_LINK_CHECK_PERIOD_MS)) {
            (void)chain_check_return_link();
        }
        return false;
    }

    RollCall_t calls[NUM_CHAIN_SIDES];
    testBothEnds(calls);
    const RollCall_t *again = &calls[sideNow];

    // Messages can get past a loose link for a while, but they never stop before it, so the lowest count is where it
    // is. If nothing gets past that link now, it's broken
    const int reached = (again->steady < now.steady) ? again->steady : now.steady;
    const int link = (sideNow == CHAIN_CS1) ? reached : NUM_DEVICES - reached;
    const bool broken = again->answering == reached;
    if (linkLosses[link] < LOOSE_LINK_LOSSES) {
        linkLosses[link]++;
    }
    // With CS2 in use there's no better end to change to for a loose link
    const bool loose = linkLosses[link] == LOOSE_LINK_LOSSES && chainMode == CHAIN_CS1_ONLY;

    char text[112];
    if (!broken && !loose) {
        formatLink(text, sizeof(text), link);
        ERROR_PRINT("WARN: AMS chain: %s lost messages\n", text);
        return true;
    }

    const int fromCs1 = calls[CHAIN_CS1].answering;
    const int fromCs2 = calls[CHAIN_CS2].answering;
    devicesCutOff = fromCs1 < link || fromCs2 < NUM_DEVICES - link;
    if (devicesCutOff) {
        ERROR_PRINT("AMS chain: no good link to dev %d to %d from either end\n", (fromCs1 < link) ? fromCs1 : link,
                    NUM_DEVICES - 1 - fromCs2);
        return false;
    }

    // Leave that link out: the devices before it are reached through CS1, the ones after it through CS2
    chainBreak = link;
    chainMode = (link == 0) ? CHAIN_CS2_ONLY : (link == NUM_DEVICES) ? CHAIN_CS1_ONLY : CHAIN_SPLIT;
    chain_format_status(text, sizeof(text));
    ERROR_PRINT("WARN: AMS chain: %s\n", text);
    return true;
}

HAL_StatusTypeDef chain_check_return_link(void)
{
    lastReturnLinkCheckTick = xTaskGetTickCount();
    // Only means something while the ring is whole
    if (chainBreak != CHAIN_NOT_BROKEN) {
        return HAL_OK;
    }
    chain_wait_idle();
    const int answering = callDevices(CHAIN_CS2).answering;
    chain_wait_idle();
    if (answering == NUM_DEVICES) {
        return HAL_OK;
    }
    chainBreak = NUM_DEVICES - answering;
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

    if (chainBreak == CHAIN_NOT_BROKEN) {
        snprintf(buf, len, "ok, read from %s", readFrom[chainMode]);
        return;
    }
    char link[72];
    formatLink(link, sizeof(link), chainBreak);
    snprintf(buf, len, "%s bad, read from %s", link, readFrom[chainMode]);
}

#endif
