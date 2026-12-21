#ifndef FAULTMONITOR_H

#define FAULTMONITOR_H

#include "bsp.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum faultMonitorBits_e {
    BOTS_FAILED_BIT = 0,
    EBOX_FAILED_BIT,
    BSPD_FAILED_BIT,  
    HVD_FAILED_BIT,
    AMS_FAILED_BIT,
    IMD_FAILED_BIT, 
    CBRB_FAILED_BIT,   
    TSMS_FAILED_BIT,
    HW_CHECK_FAILED_BIT,
    FSM_STATE_BIT,
}faultMonitorBits_e;

// CAN Logging
#define NO_FAULTS        (0ul) 
#define BOTS_FAILED      (1ul << BOTS_FAILED_BIT)
#define EBOX_FAILED      (1ul << EBOX_FAILED_BIT)
#define BSPD_FAILED      (1ul << BSPD_FAILED_BIT)
#define HVD_FAILED       (1ul << HVD_FAILED_BIT)
#define AMS_FAILED       (1ul << AMS_FAILED_BIT)
#define IMD_FAILED       (1ul << IMD_FAILED_BIT)
#define CBRB_FAILED      (1ul << CBRB_FAILED_BIT)
#define TSMS_FAILED      (1ul << TSMS_FAILED_BIT)
#define HW_CHECK_FAILED  (1ul << HW_CHECK_FAILED_BIT)
#define FSM_STATE_FAILED (1ul << FSM_STATE_BIT)

bool getBOTS_Status();
bool getEbox_Il_Status();
bool getBSPD_Status();
bool getHVD_Status();
bool getAMS_Status();
bool getIMD_Status();
bool getCBRB_Status();
bool getTSMS_Status();
bool getHwCheck_Status();

/* Raw sense pin of every IL point: bit n is the point with faultMonitorBits_e bit n (BOTS ... HW check), 1 when the
 * loop is powered there. Unlike the get*_Status functions, CHARGE_CART_MODE doesn't force any of them to read OK */
uint16_t getIlRawPins(void);
/* Writes pins as "BOTS 1 EBOX 1 ... HW 1" */
void formatIlRawPins(uint16_t pins, char *buf, size_t len);

#endif /* end of include guard: FAULTMONITOR_H */
