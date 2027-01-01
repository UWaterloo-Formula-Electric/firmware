/**
 *****************************************************************************
 * @file    ilCheck.c
 * @brief   Works out from sense pins where shutdown loop broke
 * @details Points are in series. Everything after reads low. First low point is what opened
 *
 *   BOTS > ACC > BSPD > HVD > AMS latch > (IMD latch) > cockpit BRB > TSMS and contactor power
 *
 * IMD latch has no sense pin of its own. When open, CBRB point goes low (like when driver presses it). They need to be
 * told apart. Latch only opens when IMD brings OK pin low, which is what decides whether HV can come back up or not
 ******************************************************************************
 */

#include "ilCheck.h"

#include "faultMonitor.h"

static int findLowPoint(uint16_t pins)
{
    for (int point = BOTS_FAILED_BIT; point <= HW_CHECK_FAILED_BIT; point++) {
        if (point == IMD_FAILED_BIT) {
            continue;
        }
        if ((pins & (1u << point)) == 0) {
            return point;
        }
    }
    return IL_CLOSED;
}

IlEvent_t ilCheck(IlState_t *state, const IlInputs_t *in, int *point)
{
    const int lowPoint = findLowPoint(in->pins);
    const bool wasBroken = (state->lowPoint != IL_CLOSED);

    if (wasBroken && !(state->afterSwitch && in->coilsPowered)) {
        state->unpoweredMs += in->nowMs - state->lastMs;
    }
    state->lastMs = in->nowMs;

    if (lowPoint != state->lowPoint) {
        const bool dipped = (lowPoint == IL_CLOSED && !state->counted);
        if (dipped) {
            *point = state->lowPoint;
        }
        if (wasBroken && state->counted) {
            state->unpoweredMs = 0;
        }
        if (!wasBroken) {
            state->afterSwitch = in->msSinceContactorSwitched <= IL_CONTACTOR_SWITCH_MS;
            if (in->nowMs - state->changedMs >= IL_BREAK_GAP_MS) {
                state->unpoweredMs = 0;
            }
        }
        state->lowPoint = lowPoint;
        state->changedMs = in->nowMs;
        state->counted = false;
        return dipped ? IL_DIPPED : IL_NO_EVENT;
    }

    if (state->brbPressed && lowPoint == CBRB_FAILED_BIT && in->imdWasLow) {
        state->brbPressed = false;
        *point = IMD_FAILED_BIT;
        return IL_FAULT;
    }

    const uint32_t sameForMs = in->nowMs - state->changedMs;
    const bool isLongEnough = wasBroken ? (state->unpoweredMs >= IL_TRIP_MS || sameForMs >= IL_TRIP_AFTER_SWITCH_MS)
                                        : (sameForMs >= IL_TRIP_MS);
    if (state->counted || !isLongEnough) {
        return IL_NO_EVENT;
    }
    state->counted = true;

    if (lowPoint == IL_CLOSED) {
        const bool released = state->brbPressed;
        state->brbPressed = false;
        return released ? IL_BRB_RELEASED : IL_NO_EVENT;
    }

    if (lowPoint == CBRB_FAILED_BIT && in->hasCockpitBrb && !in->imdWasLow) {
        const bool alreadySent = state->brbPressed;
        state->brbPressed = true;
        return alreadySent ? IL_NO_EVENT : IL_BRB_PRESSED;
    }

    *point = (lowPoint == CBRB_FAILED_BIT) ? IMD_FAILED_BIT : lowPoint;
    return IL_FAULT;
}
