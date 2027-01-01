#ifndef IL_CHECK_H
#define IL_CHECK_H

#include <stdbool.h>
#include <stdint.h>

#define IL_TRIP_MS 10
#define IL_BREAK_GAP_MS 50
#define IL_CONTACTOR_SWITCH_MS 300
#define IL_TRIP_AFTER_SWITCH_MS 200
#define IL_IMD_LOOKBACK_MS 500

/// For lowPoint: no break anywhere
#define IL_CLOSED (-1)

typedef enum {
    IL_NO_EVENT = 0,
    IL_DIPPED,       /// Broke at *point, but closed again too soon to count
    IL_FAULT,        /// Broke at *point. That's IMD_FAILED_BIT for the IMD latch
    IL_BRB_PRESSED,  /// Cockpit BRB, not a fault
    IL_BRB_RELEASED, /// Whole loop is closed again after IL_BRB_PRESSED
} IlEvent_t;

typedef struct {
    uint32_t nowMs;
    uint16_t pins;                     /// Bit n is the point with faultMonitorBits_e bit n, 1 when it has power
    uint32_t msSinceContactorSwitched;
    bool coilsPowered;                 /// Main contactors that are told to close draw coil current
    bool imdWasLow;                    /// IMD OK pin was low in the last IL_IMD_LOOKBACK_MS
    bool hasCockpitBrb;                /// False on charge cart
} IlInputs_t;

typedef struct {
    uint32_t lastMs;      /// The last call
    int lowPoint;         /// Where the loop is broken now, IL_CLOSED if not
    uint32_t changedMs;   /// When lowPoint last changed
    uint32_t unpoweredMs; /// How long the contactors have been without power
    bool afterSwitch;     /// This break started right after a contactor switched
    bool counted;         /// lowPoint has lasted long enough
    bool brbPressed;      /// IL_BRB_PRESSED was sent, IL_BRB_RELEASED wasn't yet
} IlState_t;

/// Start with the whole loop closed
#define IL_STATE_INIT { .lowPoint = IL_CLOSED, .counted = true }

/**
 * Work out what happened to the shutdown loop since the last call. Call every 1 ms
 */
IlEvent_t ilCheck(IlState_t *state, const IlInputs_t *in, int *point);

#endif
