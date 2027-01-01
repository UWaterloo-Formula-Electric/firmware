#ifndef AMS_CHAIN_H
#define AMS_CHAIN_H
#include <stdbool.h>
#include <stddef.h>
#include "ltc_common.h"

/* Reads and writes to the AMS chips, through whichever end of their isoSPI ring reaches them. See ams_chain.c */

/* Wakes the chips through the end(s) in use */
int batt_spi_wakeup(bool sleeping);
/* Sends a command that carries no data to every chip, through the end(s) in use */
HAL_StatusTypeDef batt_spi_tx(uint8_t *txBuffer, size_t len);

#if LTC_CHIP == ADBMS_CHIP_6830B
/* Checks which chips answer, and picks the end(s) of the ring to use from now on. The only place that changes them.
 * Run at the start of each pass. True if a link lost messages, and then every chip needs its settings written again:
 * the ones past it may have missed a write */
bool chain_roll_call(void);

/* Waits until every isoSPI port has gone idle, so the next message sets its direction */
void chain_wait_idle(void);

/* Checks every chip also answers through CS2, so a broken return link shows before it's needed. The roll call repeats
 * it every 10 s */
HAL_StatusTypeDef chain_check_return_link(void);

/* Writes each chip its own data */
HAL_StatusTypeDef chain_write(uint8_t cmdByte0, uint8_t cmdByte1,
                              uint8_t data[NUM_BOARDS][NUM_LTC_CHIPS_PER_BOARD][BATT_CONFIG_SIZE]);

/* A read of one register from every chip. Zero deviceOk before the first try */
typedef struct {
    uint8_t cmdByte0;
    uint8_t cmdByte1;
    unsigned int size;          // Bytes per device, without the PEC
    uint8_t *data;              // size bytes for each device, in device order
    bool deviceOk[NUM_DEVICES]; // The device's data arrived and passed its PEC
    bool replied[NUM_DEVICES];  // The device sent anything at all on the last try, good or not
    uint8_t commandCount[NUM_DEVICES]; // How many commands the device says it has had, if deviceOk
    int cutOff;                 // The most devices at the far end that one try got nothing good from
} ChainRead_t;

/* One try at a read. Can be called again to retry: devices already marked in deviceOk keep their data. HAL_OK only means
 * the SPI transfers worked, so check chain_all_ok too */
HAL_StatusTypeDef chain_read(ChainRead_t *read, bool fullWake);
bool chain_all_ok(const ChainRead_t *read);
/* Tells the next roll call about a read that failed every try */
void chain_note_failed_read(const ChainRead_t *read);

/* True for the chips either side of a break while both ends are in use. They get their COMM_BK bit set, which stops them
 * passing traffic on, so the two halves stay apart if the broken link makes contact again */
bool chain_is_beside_split(int device);

/* Where the ring is broken, as the number of devices before the break: 0 is the link from the BMU to device 0, n the
 * link between devices n-1 and n, and NUM_DEVICES the return link from the last device */
#define CHAIN_NOT_BROKEN (-1)
int chain_get_break(void);
/* Writes the state of the ring as text, for prints and the CLI */
void chain_format_status(char *buf, size_t len);
#endif

#endif
