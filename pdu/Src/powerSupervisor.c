/*
 * Keeps the LV system powered without damaging the LiPo, see powerSupervisor.h. Start reading at psStep(), it calls
 * everything else in order: work out what is going on, decide what to do about it, report faults.
 * Nothing is switched in here, the decisions are only variables. fillOutputs() shows who acts on each of them.
 */
#include "powerSupervisor.h"
#include <string.h>

// Counts how long a condition has been true, true once that reaches limitMs. Has to be called on every step
static bool trueFor(uint32_t *countMs, bool condition, uint32_t limitMs)
{
    *countMs = condition ? (*countMs + PS_STEP_PERIOD_MS) : 0;
    return *countMs >= limitMs;
}

// Sends the event only when the fault starts
static void setFault(PsState_t *s, bool *fault, bool active, uint32_t event)
{
    if (active && !*fault) {    // just started, not still going from last step
        s->events |= event;
    }
    *fault = active;
}

/* What is going on */

static void updateSource(PsState_t *s, const PsInputs_t *in)
{
    float presentV = s->dcdcPresent ? PS_DCDC_PRESENT_FALL_V : PS_DCDC_PRESENT_RISE_V;
    bool dcdcGood = (in->vDcdc >= presentV) && !in->dcdcFlt;    // DCDC voltage is high enough and its path has no fault

    if (!s->dcdcPresent) {
        if (trueFor(&s->count.dcdcOn, dcdcGood, PS_DCDC_PRESENT_ON_MS)) {    // DCDC has come up and stayed up
            s->dcdcPresent = true;
            s->count.dcdcOff = 0;
            s->events |= PS_EVENT_DCDC_PRESENT;
        }
    } else if (trueFor(&s->count.dcdcOff, !dcdcGood, PS_DCDC_PRESENT_OFF_MS)) {    // DCDC has dropped out
        s->dcdcPresent = false;
        s->count.dcdcOn = 0;
        s->events |= PS_EVENT_DCDC_LOST;
    }

    s->dcdcSupplying = in->iDcdc > (s->dcdcSupplying ? PS_SUPPLYING_OFF_A : PS_SUPPLYING_ON_A);
    s->lipoSupplying = in->iLipo > (s->lipoSupplying ? PS_SUPPLYING_OFF_A : PS_SUPPLYING_ON_A);

    float nearBusV = in->vBus - PS_SOURCE_NEAR_BUS_V;    // an input at about the bus voltage is the one feeding it
    s->lipoFeeding = (in->vLipo > PS_SOURCE_MIN_V) && (in->vLipo > nearBusV);    // LiPo is connected and at the bus voltage
    bool dcdcFeeding = (in->vDcdc > PS_SOURCE_MIN_V) && (in->vDcdc > nearBusV);    // DCDC is on and at the bus voltage

    s->onLipo = s->lipoFeeding && !s->dcdcPresent;     // running on the LiPo alone, false on a bench supply with no LiPo

    if (s->dcdcPresent || s->dcdcSupplying || (dcdcFeeding && !s->lipoFeeding)) {    // any sign that the DCDC is powering the bus
        s->source = s->lipoSupplying ? PS_SOURCE_DCDC_AND_LIPO : PS_SOURCE_DCDC;
    } else if (s->lipoFeeding || s->lipoSupplying) {    // no DCDC, the LiPo is powering the bus
        s->source = PS_SOURCE_LIPO_ONLY;
    } else {    // nothing seems to be feeding the bus, updateFaults() reports it if the bus is up
        s->source = PS_SOURCE_UNKNOWN;
    }
}

static bool isPackHot(const PsInputs_t *in)
{
    return in->packTempValid && (in->packTempC >= PS_PACK_OVERTEMP_C);
}

static bool isPackCold(const PsInputs_t *in)
{
    return in->packTempValid && (in->packTempC <= PS_PACK_UNDERTEMP_C);
}

static bool isPackSensorMissing(const PsInputs_t *in)
{
    return in->packSensorRequired && !in->packTempValid;
}

static void setPackTrip(PsState_t *s, PsPackTemp_t trip)
{
    s->packTrip = trip;
    s->count.packHot = 0;
    s->count.packCold = 0;
    s->count.packNoSensor = 0;
    s->count.packRecovered = 0;
    s->count.packSensorLost = 0;
}

// Only sets packTrip, updateBattery() decides what to do about it
static void updatePackTemp(PsState_t *s, const PsInputs_t *in)
{
    if (s->packTrip == PS_PACK_TEMP_OK) {    // not tripped yet, look for a reason to trip
        bool hot = trueFor(&s->count.packHot, isPackHot(in), PS_PACK_TEMP_TRIP_MS);
        bool cold = trueFor(&s->count.packCold, isPackCold(in), PS_PACK_TEMP_TRIP_MS);
        bool noSensor = trueFor(&s->count.packNoSensor, isPackSensorMissing(in), PS_PACK_SENSOR_FAULT_MS);

        if (hot) {
            setPackTrip(s, PS_PACK_TEMP_HOT);
        } else if (cold) {
            setPackTrip(s, PS_PACK_TEMP_COLD);
        } else if (noSensor) {
            setPackTrip(s, PS_PACK_TEMP_NO_SENSOR);
        }
        return;
    }

    bool insideLimits = in->packTempValid && (in->packTempC < PS_PACK_OVERTEMP_CLEAR_C) &&
                        (in->packTempC > PS_PACK_UNDERTEMP_CLEAR_C);    // back in the safe range, with some margin
    bool sensorLost = !in->packTempValid && !in->packSensorRequired;    // optional thermistor stopped reading, nothing left to go by

    bool recovered = trueFor(&s->count.packRecovered, insideLimits, PS_PACK_TEMP_CLEAR_MS);
    bool lost = trueFor(&s->count.packSensorLost, sensorLost, PS_PACK_SENSOR_LOST_MS);
    if (recovered || lost) {    // temperature is fine again, or can't be checked anymore
        setPackTrip(s, PS_PACK_TEMP_OK);
    }
}

/* Decision 1: is the LiPo safe to use? */

// For every battery state change except between OK and LOW, those have to keep the cutoff count going
static void setBatteryState(PsState_t *s, PsBattery_t battery)
{
    s->battery = battery;
    s->count.batteryLow = 0;
    s->count.batteryRecovered = 0;
    s->count.cutoff = 0;
    s->count.reconnect = 0;
    s->count.busAlive = 0;
}

// Asks lvMeasure.c to open the LiPo path. The board then loses power unless another source is holding the bus up
static void requestLipoDisconnect(PsState_t *s, bool busAlive)
{
    setBatteryState(s, s->packTempCutoff ? PS_BATT_TEMP_DISCONNECTED : PS_BATT_DISCONNECTED);
    s->busAlive = busAlive;
}

// Asks for every load off, checkPending() then asks for the LiPo path to be opened
static void requestLoadsOff(PsState_t *s, const PsInputs_t *in)
{
    setBatteryState(s, PS_BATT_CUTOFF_PENDING);
    s->pendingSinceMs = in->nowMs;
}

// Asks lvMeasure.c to close the LiPo path again
static void allowLipoReconnect(PsState_t *s)
{
    setBatteryState(s, PS_BATT_OK);
    s->busAlive = false;
    s->packTempCutoff = false;
    s->events |= PS_EVENT_LIPO_RECONNECTED;
}

static void checkStartup(PsState_t *s, const PsInputs_t *in)
{
    bool settled = (in->nowMs - s->firstValidMs) >= PS_STARTUP_SETTLE_MS;    // readings have been valid for long enough to trust
    bool waitingForSensor = isPackSensorMissing(in) && (s->packTrip != PS_PACK_TEMP_NO_SENSOR);    // required thermistor may still start reading
    if (!settled || waitingForSensor) {    // too early to judge the battery, keep the loads off
        return;
    }

    PsPackTemp_t trip = s->packTrip;
    if (isPackHot(in)) {    // nothing is on yet, so one reading is enough, no 5 s wait
        trip = PS_PACK_TEMP_HOT;
    } else if (isPackCold(in)) {    // same for too cold
        trip = PS_PACK_TEMP_COLD;
    }

    if (s->onLipo && (in->vLipo < PS_BATT_BOOT_MIN_V)) {    // LiPo is too flat to start on and there is no DCDC
        s->packTempCutoff = false;
        requestLipoDisconnect(s, false);
        s->events |= PS_EVENT_CUTOFF_LOW_BATTERY;
    } else if (s->onLipo && (trip != PS_PACK_TEMP_OK)) {    // LiPo is too hot, too cold or can't be checked, and there is no DCDC
        setPackTrip(s, trip);
        s->packTempCutoff = true;
        requestLipoDisconnect(s, false);
        s->events |= PS_EVENT_CUTOFF_PACK_TEMP;
    } else {    // battery is fine or the DCDC is up, turn the loads on
        setBatteryState(s, PS_BATT_OK);
    }
    s->events |= PS_EVENT_STARTUP_DONE;
}

// Battery is OK or LOW
static void checkRunning(PsState_t *s, const PsInputs_t *in)
{
    bool cutoff = trueFor(&s->count.cutoff, s->onLipo && (in->vLipo < PS_BATT_CUTOFF_V), PS_BATT_CUTOFF_MS);  // LiPo is nearly empty

    if (s->packTrip != PS_PACK_TEMP_OK) {    // pack is too hot, too cold or can't be checked
        s->packTempCutoff = true;
        s->events |= PS_EVENT_CUTOFF_PACK_TEMP;
        if (s->onLipo) {    // the LiPo is powering the car, so the loads have to go off first
            requestLoadsOff(s, in);
        } else {    // the DCDC is powering the car, so the loads can stay on
            requestLipoDisconnect(s, true);
        }
    } else if (cutoff) {    // LiPo has been under 9.6 V for 2 s
        s->packTempCutoff = false;
        s->events |= PS_EVENT_CUTOFF_LOW_BATTERY;
        requestLoadsOff(s, in);
    } else if (s->battery == PS_BATT_OK) {    // was fine, check if it is getting low
        if (trueFor(&s->count.batteryLow, s->onLipo && (in->vLipo < PS_BATT_LOW_V), PS_BATT_LOW_MS)) {    // LiPo is getting low
            s->battery = PS_BATT_LOW;   // updateLoadShedding() does the shedding
            s->count.batteryRecovered = 0;
            s->events |= PS_EVENT_BATTERY_LOW;
        }
    } else {    // was low, check if it has recovered
        bool recovered = !s->onLipo || (in->vLipo > PS_BATT_LOW_CLEAR_V);    // DCDC took over, or the LiPo voltage came back up
        if (trueFor(&s->count.batteryRecovered, recovered, PS_BATT_LOW_CLEAR_MS)) {    // and it stayed that way
            s->battery = PS_BATT_OK;
            s->count.batteryLow = 0;
        }
    }
}

// Loads are off, give the DTC time to go out before the LiPo path is opened
static void checkPending(PsState_t *s, const PsInputs_t *in)
{
    if ((in->nowMs - s->pendingSinceMs) >= PS_CUTOFF_LOADS_OFF_MS) {    // loads have been off for 300 ms
        requestLipoDisconnect(s, false);
    }
}

// Still running with the LiPo path open: another source has the bus, or the disconnect didn't work
static void checkDisconnected(PsState_t *s, const PsInputs_t *in)
{
    bool tempDisconnect = (s->battery == PS_BATT_TEMP_DISCONNECTED);

    if (!s->busAlive) {    // loads are off, check if they can run on another source
        bool otherSource = (in->vBus > PS_BUS_ALIVE_MIN_V) && (in->vBus > (in->vLipo + PS_SOURCE_NEAR_BUS_V));    // bus is well above the LiPo
        if (trueFor(&s->count.busAlive, otherSource, PS_BUS_ALIVE_MS)) {    // something else is really holding the bus up
            s->busAlive = true;         // the loads can run on it
            s->count.busAlive = 0;
        }
    } else if (trueFor(&s->count.busAlive, s->onLipo && s->lipoSupplying, PS_BUS_ALIVE_MS)) {    // LiPo still supplies current, disconnect failed
        s->busAlive = false;
        s->count.busAlive = 0;
        s->events |= PS_EVENT_DISCONNECT_FAILED;
        s->events |= tempDisconnect ? PS_EVENT_CUTOFF_PACK_TEMP : PS_EVENT_CUTOFF_LOW_BATTERY;
    }

    bool reconnect;
    if (tempDisconnect) {    // disconnected for temperature, not low voltage
        reconnect = (s->packTrip == PS_PACK_TEMP_OK);    // pack temperature is fine again
    } else {
        bool recovered = s->dcdcPresent && (in->vLipo > PS_BATT_RECONNECT_V);    // DCDC carries the loads and the LiPo has recovered
        reconnect = trueFor(&s->count.reconnect, recovered, PS_BATT_RECONNECT_MS);
    }

    if (reconnect) {    // safe to use the LiPo again
        allowLipoReconnect(s);
    }
}

static void updateBattery(PsState_t *s, const PsInputs_t *in)
{
    switch (s->battery) {
        case PS_BATT_STARTUP:
            checkStartup(s, in);
            break;
        case PS_BATT_OK:
        case PS_BATT_LOW:
            checkRunning(s, in);
            break;
        case PS_BATT_CUTOFF_PENDING:
            checkPending(s, in);
            break;
        case PS_BATT_DISCONNECTED:
        case PS_BATT_TEMP_DISCONNECTED:
        default:
            checkDisconnected(s, in);
            break;
    }
}

/* Decision 2: are we using too much power? */

static bool needToShed(PsState_t *s, const PsInputs_t *in)
{
    bool dcdcOn = s->dcdcPresent || s->dcdcSupplying;   // supplying counts too, an overloaded DCDC can sag below "present"
    bool pathTooHot = in->pathTempValid && (in->pathTempC >= PS_PATH_OVERTEMP_C);    // power path FETs are overheating

    bool dcdcOver = trueFor(&s->count.dcdcOver, in->iDcdc > PS_DCDC_SHED_A, PS_DCDC_SHED_MS);    // DCDC is near its limit
    bool lipoOver = trueFor(&s->count.lipoOver, in->iLipo > PS_LIPO_SHED_A, PS_LIPO_SHED_MS);    // LiPo path is near its breaker limit
    bool lipoAssist = trueFor(&s->count.lipoAssist, dcdcOn && (in->iLipo > PS_LIPO_ASSIST_A), PS_LIPO_ASSIST_MS);    // DCDC needs help
    bool lowBattery = trueFor(&s->count.lowShed, s->onLipo && (in->vLipo < PS_BATT_LOW_V), PS_BATT_LOW_MS);    // make the LiPo last
    bool pathHot = trueFor(&s->count.pathHot, pathTooHot, PS_PATH_OVERTEMP_MS);    // less current is the only way to cool the FETs

    return dcdcOver || lipoOver || lipoAssist || lowBattery || pathHot;    // checked separately above so every count keeps running
}

// Comfortably below every shedding limit, so there is room to give a level back
static bool isCalm(const PsState_t *s, const PsInputs_t *in)
{
    bool lipoHelping = (s->dcdcPresent || s->dcdcSupplying) && (in->iLipo >= PS_SUPPLYING_ON_A);    // DCDC still can't do it alone
    bool batteryGood = !s->onLipo || (in->vLipo > PS_BATT_LOW_CLEAR_V);    // on the DCDC, or the LiPo isn't low

    return (in->iDcdc < PS_DCDC_RESTORE_A) && (in->iLipo < PS_LIPO_RESTORE_A) && !lipoHelping && batteryGood &&
           !s->pathOvertemp;    // currents are low, battery is good and the FETs are cool
}

// Only changes the level, loadChannels.c turns the loads off
static void raiseShedLevel(PsState_t *s, const PsInputs_t *in)
{
    // The next level needs the full time again, this just resets timer counters to run checks again for that level.
    s->count.dcdcOver = 0;
    s->count.lipoOver = 0;
    s->count.lipoAssist = 0;
    s->count.lowShed = 0;
    s->count.pathHot = 0;
    s->count.calm = 0;
    s->count.backoffReset = 0;

    if (s->shedLevel >= PS_SHED_MAX_LEVEL) {    // nothing left to shed
        return;
    }
    s->shedLevel++;
    s->events |= PS_EVENT_SHED_CHANGED;

    if (s->haveRestored && ((in->nowMs - s->lastRestoreMs) < PS_SHED_RETRIP_MS)) {    // the load we just gave back was too much, wait longer
        s->restoreMs *= 2;
        if (s->restoreMs > PS_SHED_RESTORE_MAX_MS) {    // don't wait forever
            s->restoreMs = PS_SHED_RESTORE_MAX_MS;
        }
    }
}

// Only changes the level, loadChannels.c turns the loads back on
static void lowerShedLevel(PsState_t *s, const PsInputs_t *in)
{
    s->shedLevel--;
    s->count.calm = 0;
    s->haveRestored = true;
    s->lastRestoreMs = in->nowMs;
    s->events |= PS_EVENT_SHED_CHANGED;
}

static void updateLoadShedding(PsState_t *s, const PsInputs_t *in)
{
    if (!in->pathTempValid || (in->pathTempC < PS_PATH_OVERTEMP_CLEAR_C)) {    // FETs have cooled down, or can't be checked
        s->pathOvertemp = false;
    } else if (in->pathTempC >= PS_PATH_OVERTEMP_C) {    // FETs are too hot, in between stays as it was
        s->pathOvertemp = true;
    }

    if (needToShed(s, in)) {    // using too much power
        raiseShedLevel(s, in);
    } else if (s->shedLevel > 0) {    // something is shed, check if it can come back
        s->count.backoffReset = 0;
        if (trueFor(&s->count.calm, isCalm(s, in), s->restoreMs)) {    // fine for long enough to try one level
            lowerShedLevel(s, in);
        }
    } else {    // nothing is shed
        s->count.calm = 0;
        if (trueFor(&s->count.backoffReset, isCalm(s, in), PS_SHED_BACKOFF_RESET_MS)) {    // fine for a minute, go back to the normal wait
            s->restoreMs = PS_SHED_RESTORE_MS;
            s->haveRestored = false;
        }
    }
}

/* Report only */

static void updateFaults(PsState_t *s, const PsInputs_t *in)
{
    bool dcdcTripped = in->dcdcFlt && (in->vDcdc > PS_DCDC_FLT_VALID_MIN_V) && (in->vDcdc < PS_DCDC_FLT_VALID_MAX_V);    // breaker trip
    bool lipoTripped = in->lipoFlt && (in->vLipo > PS_LIPO_FLT_VALID_MIN_V);    // breaker trip, the pin is also low when the LiPo is flat
    bool overvoltage = in->vDcdc > PS_DCDC_OVERVOLTAGE_V;    // DCDC output is too high
    bool missing = in->hvOn && !s->dcdcPresent;    // HV is on, so the DCDC should be too
    bool lipoReadingBad = s->lipoSupplying && !s->lipoFeeding;    // LiPo gives current but its voltage reads too low, so no low battery cutoff
    bool noSource = (s->source == PS_SOURCE_UNKNOWN) && (in->vBus > PS_BUS_ALIVE_MIN_V);    // bus is up with nothing feeding it

    setFault(s, &s->dcdcPathFault, trueFor(&s->count.dcdcFlt, dcdcTripped, PS_PATH_FLT_MS),
             PS_EVENT_DCDC_PATH_FAULT);
    setFault(s, &s->lipoPathFault, trueFor(&s->count.lipoFlt, lipoTripped, PS_PATH_FLT_MS),
             PS_EVENT_LIPO_PATH_FAULT);
    setFault(s, &s->dcdcOvervoltage, trueFor(&s->count.dcdcOvervoltage, overvoltage, PS_DCDC_OVERVOLTAGE_MS),
             PS_EVENT_DCDC_OVERVOLTAGE);
    setFault(s, &s->dcdcMissing, trueFor(&s->count.dcdcMissing, missing, PS_DCDC_MISSING_MS),
             PS_EVENT_DCDC_MISSING);
    setFault(s, &s->sourceFault, trueFor(&s->count.sourceFault, lipoReadingBad || noSource, PS_SOURCE_FAULT_MS),
             PS_EVENT_SOURCE_FAULT);
}

// Readings can't be used: decide nothing new, and start every count over so nothing finishes on old data
static void holdDecisions(PsState_t *s, const PsInputs_t *in)
{
    memset(&s->count, 0, sizeof(s->count));
    s->source = PS_SOURCE_UNKNOWN;

    if ((s->battery == PS_BATT_STARTUP) && ((in->nowMs - s->startMs) >= PS_STARTUP_NO_ADC_MS)) {    // ADC never worked, run without a check
        s->battery = PS_BATT_OK;
        s->events |= PS_EVENT_STARTUP_UNCHECKED | PS_EVENT_STARTUP_DONE;
    } else if (s->battery == PS_BATT_CUTOFF_PENDING) {    // cutoff was decided on good readings, finish it
        checkPending(s, in);
    }
}

// The decisions leave the file here, lvMeasure.c acts on them right after psStep()
static void fillOutputs(const PsState_t *s, PsOutputs_t *out)
{
    bool disconnected = (s->battery == PS_BATT_DISCONNECTED) || (s->battery == PS_BATT_TEMP_DISCONNECTED);

    bool noOtherSource = disconnected && !s->busAlive;    // LiPo path is open and nothing else can run the loads

    out->cutoffLoads = (s->battery == PS_BATT_STARTUP) || (s->battery == PS_BATT_CUTOFF_PENDING) || noOtherSource;    // loadChannels.c turns every load off
    out->openLipoPath = disconnected;    // lvMeasure.c sets the MCU_BAT_DISC pin, which opens the LiPo path
    out->shedLevel = s->shedLevel;    // loadChannels.c turns off the loads in this level

    // The rest is only for reporting
    out->battery = s->battery;
    out->source = s->source;
    out->dcdcPresent = s->dcdcPresent;
    out->dcdcSupplying = s->dcdcSupplying;
    out->lipoSupplying = s->lipoSupplying;
    out->dcdcPathFault = s->dcdcPathFault;
    out->lipoPathFault = s->lipoPathFault;
    out->dcdcOvervoltage = s->dcdcOvervoltage;
    out->dcdcMissing = s->dcdcMissing;
    out->packTrip = s->packTrip;
    out->pathOvertemp = s->pathOvertemp;
    out->events = s->events;
}

void psInit(PsState_t *state)
{
    memset(state, 0, sizeof(*state));
    state->battery = PS_BATT_STARTUP;
    state->restoreMs = PS_SHED_RESTORE_MS;
}

void psStep(PsState_t *s, const PsInputs_t *in, PsOutputs_t *out)
{
    s->events = 0;
    if (!s->started) {    // first step since boot
        s->started = true;
        s->startMs = in->nowMs;
    }
    if (in->valid && !s->wasValid) {    // readings just became usable
        s->firstValidMs = in->nowMs;
    }
    s->wasValid = in->valid;

    if (!in->valid) {    // ADC readings can't be trusted
        holdDecisions(s, in);
    } else {
        // What is going on
        updateSource(s, in);
        updatePackTemp(s, in);

        // What to do about it
        updateBattery(s, in);
        updateLoadShedding(s, in);

        // Report only
        updateFaults(s, in);
    }

    fillOutputs(s, out);
}

const char *psBatteryName(PsBattery_t battery)
{
    switch (battery) {
        case PS_BATT_STARTUP:           return "startup";
        case PS_BATT_OK:                return "ok";
        case PS_BATT_LOW:               return "LOW";
        case PS_BATT_CUTOFF_PENDING:    return "CUTOFF PENDING";
        case PS_BATT_DISCONNECTED:      return "DISCONNECTED";
        case PS_BATT_TEMP_DISCONNECTED: return "PACK TEMP DISCONNECTED";
        default:                        return "?";
    }
}

const char *psPackTempName(PsPackTemp_t packTrip)
{
    switch (packTrip) {
        case PS_PACK_TEMP_OK:           return "ok";
        case PS_PACK_TEMP_HOT:          return "TOO HOT";
        case PS_PACK_TEMP_COLD:         return "TOO COLD";
        case PS_PACK_TEMP_NO_SENSOR:    return "NO THERMISTOR";
        default:                        return "?";
    }
}

const char *psSourceName(PsSource_t source)
{
    switch (source) {
        case PS_SOURCE_LIPO_ONLY:       return "LiPo";
        case PS_SOURCE_DCDC:            return "DCDC";
        case PS_SOURCE_DCDC_AND_LIPO:   return "DCDC+LiPo";
        case PS_SOURCE_UNKNOWN:
        default:                        return "unknown";
    }
}
