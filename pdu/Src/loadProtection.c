/**
 *******************************************************************************
 * @file    loadProtection.c
 * @date    Dec 2026
 * @brief   Per channel protection logic of the load switches. See loadProtection.h and loadSensor.h.
 *******************************************************************************
 */

#include "loadProtection.h"

#include <string.h>

void lpInit(LpChannel_t *channel)
{
    memset(channel, 0, sizeof(*channel));
    channel->state = LOAD_PROT_OK;
    channel->lastFault = LOAD_FAULT_NONE;
}

static void trip(LpChannel_t *channel, const LpInputs_t *in, LpOutputs_t *out, LoadFault_t fault)
{
    channel->lastFault = fault;
    channel->tripMs = in->nowMs;
    channel->faultScans = 0U;
    channel->healthyScans = 0U;
    channel->openLoadScans = 0U;
    channel->openLoad = false;
    if (channel->trips < UINT8_MAX)
    {
        channel->trips++;
    }

    out->hold = true;
    out->fault = fault;
    if (channel->trips > LOAD_TRIP_MAX_RETRIES)
    {
        channel->state = LOAD_PROT_LOCKED_OUT;
        out->lockedOut = true;
    }
    else
    {
        channel->state = LOAD_PROT_COOLDOWN;
    }
}

void lpStep(LpChannel_t *channel, const LpInputs_t *in, LpOutputs_t *out)
{
    memset(out, 0, sizeof(*out));
    out->fault = LOAD_FAULT_NONE;

    bool faultLevel = (in->raw >= LOAD_SENSE_FAULT_COUNTS);

    /*
     * Commanding a load off re-arms it (loadChannelSet() clears the inhibits when it does). The second condition
     * catches a load that was commanded off just as it was being tripped: nothing else would clear that inhibit.
     */
    if ((channel->state != LOAD_PROT_OK) && (!in->heldByProtection || !in->requested))
    {
        channel->state = LOAD_PROT_OK;
        channel->trips = 0U;
        channel->faultScans = 0U;
        channel->healthyScans = 0U;
        out->release = in->heldByProtection;
    }

    /*
     * Wire temperature model. Heats with the square of the current while the load is on, cools while it is off.
     * While the switch is reporting a fault instead of a current, or the reading cannot be trusted, the current is
     * not known and the model is left where it is.
     */
    if ((in->dtS > 0.0f) && (in->limitAmps > 0.0f))
    {
        float alpha = in->dtS / (LOAD_I2T_TAU_S + in->dtS);

        if (!in->driven)
        {
            channel->heat -= alpha * channel->heat;
        }
        else if (in->trusted && !faultLevel)
        {
            float ratio = in->amps / in->limitAmps;
            if (!(ratio >= 0.0f))       // negative or not a number
            {
                ratio = 0.0f;
            }
            channel->heat += alpha * ((ratio * ratio) - channel->heat);
        }
    }

    /* Diagnostics that switch nothing */
    if (in->trusted)
    {
        channel->offStateHigh = !in->driven && (in->raw >= LOAD_OFF_STATE_HIGH_COUNTS);

        if (in->driven && !faultLevel && (in->amps < in->openLoadAmps))
        {
            if (channel->openLoadScans < LOAD_OPEN_LOAD_SCANS)
            {
                channel->openLoadScans++;
            }
        }
        else
        {
            channel->openLoadScans = 0U;
        }
    }
    else if (!in->driven)
    {
        channel->openLoadScans = 0U;
    }
    channel->openLoad = (channel->openLoadScans >= LOAD_OPEN_LOAD_SCANS);

    switch (channel->state)
    {
        case LOAD_PROT_OK:
            if (!in->driven)
            {
                channel->faultScans = 0U;
                break;
            }
            if (!in->trusted)
            {
                break;      // no decision on a reading that cannot be trusted
            }

            if (faultLevel)
            {
                channel->healthyScans = 0U;
                channel->faultScans++;
                if (channel->faultScans >= LOAD_TRIP_DEBOUNCE_SCANS)
                {
                    trip(channel, in, out, LOAD_FAULT_TRIPPED);
                }
                break;
            }
            channel->faultScans = 0U;

#if LOAD_WIRE_PROTECTION_ENABLED
            if (channel->heat >= LOAD_I2T_TRIP_LEVEL)
            {
                trip(channel, in, out, LOAD_FAULT_OVERCURRENT);
                break;
            }
#endif

            // Running without a fault: after a while the earlier trips are forgotten
            if (channel->trips > 0U)
            {
                channel->healthyScans++;
                if (channel->healthyScans >= LOAD_TRIP_FORGET_SCANS)
                {
                    channel->trips = 0U;
                    channel->healthyScans = 0U;
                }
            }
            break;

        case LOAD_PROT_COOLDOWN:
            // IN has to stay low for more than 100 ms to clear the latch of the switch, and the wire model has to
            // have cooled, before the load is tried again
            if (((uint32_t)(in->nowMs - channel->tripMs) >= LOAD_TRIP_OFF_TIME_MS) &&
                (channel->heat < LOAD_I2T_RETRY_LEVEL))
            {
                channel->state = LOAD_PROT_OK;
                channel->faultScans = 0U;
                channel->healthyScans = 0U;
                out->release = true;
            }
            break;

        case LOAD_PROT_LOCKED_OUT:
        default:
            break;      // stays off until it is commanded off (handled at the top)
    }
}
