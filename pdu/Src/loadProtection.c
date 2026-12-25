/*
 * Protects each load's wiring and switch. loadSensor.c calls lpStep() with every new current reading, and it says whether to
 * turn the load off or let it back on. A load trips if its switch reports a fault or its wire has been over its limit too long.
 * It is retried after a cooldown, and after too many trips it stays off until it is commanded off then on.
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
    channel->tripMs = in->nowMs;    // the off time is counted from here
    channel->trips++;    // counts towards the lockout
    channel->faultScans = 0;    // start the counts over for the next try
    channel->healthyScans = 0;
    channel->openLoadScans = 0;
    channel->openLoad = false;

    out->hold = true;    // tells loadSensor.c to turn the load off
    out->fault = fault;
    out->lockedOut = (channel->trips > LOAD_TRIP_MAX_RETRIES);    // the first trip plus 3 failed retries
    channel->state = out->lockedOut ? LOAD_PROT_LOCKED_OUT : LOAD_PROT_COOLDOWN;
}

// Wire heating estimate: settles at (amps / limit)^2, so 1.0 is the wire running at its limit
static void updateWireHeat(LpChannel_t *channel, const LpInputs_t *in, bool switchFaulted)
{
    if ((in->dtS <= 0.0f) || (in->limitAmps <= 0.0f)) {    // no time has passed, or no limit to compare to
        return;
    }

    float alpha = in->dtS / (LOAD_I2T_TAU_S + in->dtS);    // how far to move towards the target this scan, about 1% per 100 ms
    if (!in->driven) {
        channel->heat -= alpha * channel->heat;             // off: cools towards 0
    } else if (in->trusted && !switchFaulted) {             // otherwise the current isn't known, leave the heat as is
        float ratio = in->amps / in->limitAmps;    // 1.0 = at the wire limit, 2.0 = twice the limit
        if (!(ratio >= 0.0f)) {                             // negative or NaN
            ratio = 0.0f;
        }
        channel->heat += alpha * ((ratio * ratio) - channel->heat);    // squared because wire heating is I^2 * R
    }
}

// These are only reported, they never turn a load off
static void updateDiagnostics(LpChannel_t *channel, const LpInputs_t *in, bool switchFaulted)
{
    bool drawsNothing = in->driven && !switchFaulted && (in->amps < in->openLoadAmps);    // on, but almost no current

    if (in->trusted) {    // off should read near 0, high means something else powers the output
        channel->offStateHigh = !in->driven && (in->raw >= LOAD_OFF_STATE_HIGH_COUNTS);
    }

    if (in->trusted && drawsNothing) {
        if (channel->openLoadScans < LOAD_OPEN_LOAD_SCANS) {    // stop counting at the limit so it can't overflow
            channel->openLoadScans++;
        }
    } else if (in->trusted || !in->driven) {    // a bad reading of an "on" load keeps the count
        channel->openLoadScans = 0;
    }
    channel->openLoad = (channel->openLoadScans >= LOAD_OPEN_LOAD_SCANS);    // 3 scans in a row, so 0.3 s
}

// The load is allowed on: look for a reason to trip it
static void checkForFaults(LpChannel_t *channel, const LpInputs_t *in, LpOutputs_t *out, bool switchFaulted)
{
    if (!in->driven) {
        channel->faultScans = 0;    // nothing to check while it is off
        return;
    }
    if (!in->trusted) {    // bad reading, keep the counts and wait for the next one
        return;
    }

    if (switchFaulted) {    // the switch reports a short, overload or over temperature
        channel->healthyScans = 0;
        channel->faultScans++;    // scans in a row with a fault
        if (channel->faultScans >= LOAD_TRIP_DEBOUNCE_SCANS) {      // long enough to rule out inrush
            trip(channel, in, out, LOAD_FAULT_TRIPPED);
        }
        return;
    }
    channel->faultScans = 0;

#if LOAD_WIRE_PROTECTION_ENABLED
    if (channel->heat >= LOAD_I2T_TRIP_LEVEL) {    // too much current for too long, the wire is getting hot
        trip(channel, in, out, LOAD_FAULT_OVERCURRENT);
        return;
    }
#endif

    if (channel->trips > 0) {    // has tripped before, count how long it has been fine since
        channel->healthyScans++;
        if (channel->healthyScans >= LOAD_TRIP_FORGET_SCANS) {    // ran fine for 30 s, forget the old trips
            channel->trips = 0;
            channel->healthyScans = 0;
        }
    }
}

void lpStep(LpChannel_t *channel, const LpInputs_t *in, LpOutputs_t *out)
{
    bool switchFaulted = (in->raw >= LOAD_SENSE_FAULT_COUNTS);      // a switch that shut itself off rails the ADC
    memset(out, 0, sizeof(*out));                                   // default: change nothing

    // Commanded off since the trip: start fresh
    if ((channel->state != LOAD_PROT_OK) && (!in->heldByProtection || !in->requested)) {
        channel->state = LOAD_PROT_OK;
        channel->trips = 0;
        channel->faultScans = 0;
        channel->healthyScans = 0;
        out->release = in->heldByProtection;    // commanded off just as it tripped, nothing else clears the hold
    }

    updateWireHeat(channel, in, switchFaulted);
    updateDiagnostics(channel, in, switchFaulted);

    if (channel->state == LOAD_PROT_OK) {    // allowed on, watch for faults
        checkForFaults(channel, in, out, switchFaulted);
    } else if (channel->state == LOAD_PROT_COOLDOWN) {    // tripped, wait until it can be tried again
        bool offLongEnough = (in->nowMs - channel->tripMs) >= LOAD_TRIP_OFF_TIME_MS;    // 1 s, also clears the latch in the switch
        if (offLongEnough && (channel->heat < LOAD_I2T_RETRY_LEVEL)) {    // the wire has to have cooled down too
            channel->state = LOAD_PROT_OK;
            out->release = true;    // try again
        }
    }
    // LOAD_PROT_LOCKED_OUT: stays off until it is commanded off (handled at the top)
}
