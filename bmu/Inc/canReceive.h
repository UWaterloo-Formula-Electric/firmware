#ifndef CAN_RECEIVE_H_
#define CAN_RECEIVE_H_

#include <stdbool.h>
#include <stdint.h>

#include "bsp.h"

extern uint32_t lastChargeCartHeartbeat;

/// IVT current sensor results the BMU records the last frame of, for the ivtStatus CLI command
typedef enum {
    IVT_RESULT_I = 0, ///< Shunt current, IBus (sign flipped)
    IVT_RESULT_U1,    ///< Voltage input 1, VBus
    IVT_RESULT_U2,    ///< Voltage input 2, VBatt
    IVT_RESULT_U3,    ///< Voltage input 3, unused
    IVT_RESULT_T,     ///< IVT temperature
    IVT_RESULT_COUNT
} IvtResult_t;

typedef struct {
    float value;       ///< As decoded with the DBC scaling, before any sign flip
    uint8_t state;     ///< The frame's 4 bit result state (bits 12-15), 0 means no flags
    uint8_t msgCount;  ///< The frame's 4 bit message counter (bits 8-11)
    uint32_t lastTick; ///< Tick the last frame arrived
    uint32_t frames;   ///< Frames received since boot, 0 means never
} IvtResultRecord_t;

/// Let PDU_Channel_Diag through the CAN filters. Call after canInit and before canStart
HAL_StatusTypeDef canAcceptPduChannelDiag(void);

/// Drops stuck frammes that would otherwise fill send queues (frame that isnt acknowledged stays in mailbox and is resent over and over)
void carCanDropStuckFrames(void);

/// Copy of the last frame of one IVT result
void ivtGetResult(IvtResult_t which, IvtResultRecord_t *out);
/// True if IVT stopped sending this result. False if it never sent it.
bool ivtResultIsStale(IvtResult_t which);

#endif /* CAN_RECEIVE_H_ */
