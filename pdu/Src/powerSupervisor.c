/**
 *******************************************************************************
 * @file    powerSupervisor.c
 * @date    Dec 2026
 * @brief   Power path decision logic of the 2027 PDU. See powerSupervisor.h.
 *
 * No HAL, no FreeRTOS, no globals: psStep() is a pure function of its state and inputs, so the exact code that
 * runs on the car is also run on a PC against scripted scenarios (pdu/Test/powerSupervisorTest.c).
 *******************************************************************************
 */

#include "powerSupervisor.h"

#include <string.h>

/*********************************************************************************************************************/
/*-----------------------------------------------------Helpers-------------------------------------------------------*/
/*********************************************************************************************************************/
// True once cond has been true on every call for at least ms. Any call with cond false restarts it.
static bool heldFor(PsTimer_t *timer, bool cond, uint32_t nowMs, uint32_t ms)
{
    if (!cond)
    {
        timer->active = false;
        return false;
    }
    if (!timer->active)
    {
        timer->active = true;
        timer->sinceMs = nowMs;
    }
    return (uint32_t)(nowMs - timer->sinceMs) >= ms;
}

static void stopTimer(PsTimer_t *timer)
{
    timer->active = false;
}

// Measurements are not usable: forget every half finished debounce so nothing completes on stale data
static void stopAllTimers(PsState_t *s)
{
    stopTimer(&s->tDcdcOn);
    stopTimer(&s->tDcdcOff);
    stopTimer(&s->tLow);
    stopTimer(&s->tLowClear);
    stopTimer(&s->tCutoff);
    stopTimer(&s->tReconnect);
    stopTimer(&s->tBusAlive);
    stopTimer(&s->tPackHot);
    stopTimer(&s->tPackCold);
    stopTimer(&s->tPackSensor);
    stopTimer(&s->tPackClear);
    stopTimer(&s->tPackLost);
    stopTimer(&s->tDcdcOver);
    stopTimer(&s->tLipoAssist);
    stopTimer(&s->tLipoOver);
    stopTimer(&s->tLowShed);
    stopTimer(&s->tPathHot);
    stopTimer(&s->tCalm);
    stopTimer(&s->tBackoffReset);
    stopTimer(&s->tDcdcFlt);
    stopTimer(&s->tLipoFlt);
    stopTimer(&s->tDcdcOv);
    stopTimer(&s->tDcdcMissing);
}

static void fillOutputs(const PsState_t *s, PsSource_t source, uint32_t events, PsOutputs_t *out)
{
    bool disconnected = (s->battery == PS_BATT_DISCONNECTED) || (s->battery == PS_BATT_TEMP_DISCONNECTED);

    out->battery = s->battery;
    out->source = source;
    out->shedLevel = s->overloadShed;
    out->cutoffLoads = (s->battery == PS_BATT_STARTUP) || (s->battery == PS_BATT_CUTOFF_PENDING) ||
                       (disconnected && !s->busAlive);
    out->openLipoPath = disconnected;
    out->dcdcPresent = s->dcdcPresent;
    out->dcdcSupplying = s->dcdcSupplying;
    out->lipoSupplying = s->lipoSupplying;
    out->dcdcPathFault = s->dcdcPathFault;
    out->lipoPathFault = s->lipoPathFault;
    out->dcdcOvervoltage = s->dcdcOvervoltage;
    out->dcdcMissing = s->dcdcMissing;
    out->packTrip = s->packTrip;
    out->pathOvertemp = s->pathOvertemp;
    out->events = events;
}

/*********************************************************************************************************************/
/*------------------------------------------------------API----------------------------------------------------------*/
/*********************************************************************************************************************/
void psInit(PsState_t *state)
{
    memset(state, 0, sizeof(*state));
    state->battery = PS_BATT_STARTUP;
    state->restoreMs = PS_SHED_RESTORE_MS;
}

void psStep(PsState_t *s, const PsInputs_t *in, PsOutputs_t *out)
{
    const uint32_t now = in->nowMs;
    uint32_t events = 0U;

    if (!s->started)
    {
        s->started = true;
        s->startMs = now;
    }

    /*
     * No usable measurements (ADC stalled, reference implausible). Freeze: keep every output as it is and restart
     * the debounces. At boot, do not hold the car off for ever because of a dead ADC: after PS_STARTUP_NO_ADC_MS
     * release the start-up hold and run without battery protection (the caller raises the ADC fault).
     * The hardware still stops the LiPo at 7.54 V.
     */
    if (!in->valid)
    {
        stopAllTimers(s);
        if ((s->battery == PS_BATT_STARTUP) && ((uint32_t)(now - s->startMs) >= PS_STARTUP_NO_ADC_MS))
        {
            s->battery = PS_BATT_OK;
            events |= PS_EVENT_STARTUP_UNCHECKED | PS_EVENT_STARTUP_DONE;
        }
        else if ((s->battery == PS_BATT_CUTOFF_PENDING) &&
                 ((uint32_t)(now - s->pendingSinceMs) >= PS_CUTOFF_LOADS_OFF_MS))
        {
            // The cut-off was already decided on good data: finish it
            s->battery = s->packTempCutoff ? PS_BATT_TEMP_DISCONNECTED : PS_BATT_DISCONNECTED;
            s->busAlive = false;
        }
        s->everValid = false;   // the settle time starts again when the measurements come back
        fillOutputs(s, PS_SOURCE_UNKNOWN, events, out);
        return;
    }

    if (!s->everValid)
    {
        s->everValid = true;
        s->firstValidMs = now;
    }

    /*------------------------------------------- Which source is there -------------------------------------------*/
    bool dcdcVoltsOk = in->vDcdc >= (s->dcdcPresent ? PS_DCDC_PRESENT_FALL_V : PS_DCDC_PRESENT_RISE_V);
    bool dcdcGood = dcdcVoltsOk && !in->dcdcFlt;
    if (!s->dcdcPresent)
    {
        if (heldFor(&s->tDcdcOn, dcdcGood, now, PS_DCDC_PRESENT_ON_MS))
        {
            s->dcdcPresent = true;
            stopTimer(&s->tDcdcOff);
            events |= PS_EVENT_DCDC_PRESENT;
        }
    }
    else
    {
        if (heldFor(&s->tDcdcOff, !dcdcGood, now, PS_DCDC_PRESENT_OFF_MS))
        {
            s->dcdcPresent = false;
            stopTimer(&s->tDcdcOn);
            events |= PS_EVENT_DCDC_LOST;
        }
    }

    s->dcdcSupplying = in->iDcdc > (s->dcdcSupplying ? PS_SUPPLYING_OFF_A : PS_SUPPLYING_ON_A);
    s->lipoSupplying = in->iLipo > (s->lipoSupplying ? PS_SUPPLYING_OFF_A : PS_SUPPLYING_ON_A);

    // An input that sits at the bus voltage is the one holding the bus up
    bool lipoFeeding = (in->vLipo > PS_SOURCE_MIN_V) && (in->vLipo > (in->vBus - PS_SOURCE_NEAR_BUS_V));
    bool dcdcFeeding = (in->vDcdc > PS_SOURCE_MIN_V) && (in->vDcdc > (in->vBus - PS_SOURCE_NEAR_BUS_V));

    bool dcdcSide = s->dcdcPresent || s->dcdcSupplying || (dcdcFeeding && !lipoFeeding);
    PsSource_t source;
    if (dcdcSide)
    {
        source = s->lipoSupplying ? PS_SOURCE_DCDC_AND_LIPO : PS_SOURCE_DCDC;
    }
    else if (lipoFeeding || s->lipoSupplying)
    {
        source = PS_SOURCE_LIPO_ONLY;
    }
    else
    {
        source = PS_SOURCE_UNKNOWN;
    }

    // The LiPo can only be discharging if it is at the bus voltage and there is no healthy DCDC above it.
    // (Bench supply on the DCDC input with no LiPo fitted: vLipo is about 0, so none of the battery limits act.)
    bool onLipo = lipoFeeding && !s->dcdcPresent;

    /*------------------------------------------ Pack temperature protection ---------------------------------------*/
    bool packHotNow = in->packTempValid && (in->packTempC >= PS_PACK_OVERTEMP_C);
    bool packColdNow = in->packTempValid && (in->packTempC <= PS_PACK_UNDERTEMP_C);
    bool packNoSensor = in->packSensorRequired && !in->packTempValid;

    if (s->packTrip == PS_PACK_TEMP_OK)
    {
        bool hot = heldFor(&s->tPackHot, packHotNow, now, PS_PACK_TEMP_TRIP_MS);
        bool cold = heldFor(&s->tPackCold, packColdNow, now, PS_PACK_TEMP_TRIP_MS);
        bool noSensor = heldFor(&s->tPackSensor, packNoSensor, now, PS_PACK_SENSOR_FAULT_MS);

        if (hot)
        {
            s->packTrip = PS_PACK_TEMP_HOT;
        }
        else if (cold)
        {
            s->packTrip = PS_PACK_TEMP_COLD;
        }
        else if (noSensor)
        {
            s->packTrip = PS_PACK_TEMP_NO_SENSOR;
        }

        if (s->packTrip != PS_PACK_TEMP_OK)
        {
            stopTimer(&s->tPackClear);
            stopTimer(&s->tPackLost);
        }
    }
    else
    {
        // Released once the reading has been back inside both limits, with their hysteresis, for long enough
        bool inside = in->packTempValid && (in->packTempC < PS_PACK_OVERTEMP_CLEAR_C) &&
                      (in->packTempC > PS_PACK_UNDERTEMP_CLEAR_C);
        bool cleared = heldFor(&s->tPackClear, inside, now, PS_PACK_TEMP_CLEAR_MS);
        // An optional thermistor that stops reading while tripped leaves nothing to judge the pack by: release
        // (tempSensor.c reports the sensor). A required one keeps the pack off the bus until it reads again.
        bool lost = heldFor(&s->tPackLost, !in->packTempValid && !in->packSensorRequired, now, PS_PACK_SENSOR_LOST_MS);
        if (cleared || lost)
        {
            s->packTrip = PS_PACK_TEMP_OK;
            stopTimer(&s->tPackHot);
            stopTimer(&s->tPackCold);
            stopTimer(&s->tPackSensor);
        }
    }

    /*------------------------------------------------- Battery ----------------------------------------------------*/
    switch (s->battery)
    {
        case PS_BATT_STARTUP:
        {
            // Loads are held off (cutoffLoads) until the battery has been looked at with settled measurements.
            // A required pack thermistor with no reading yet holds this back until it reads or has been given up on
            // (PS_PACK_SENSOR_FAULT_MS), so the boards are not switched on only to be switched off again.
            bool settled = (uint32_t)(now - s->firstValidMs) >= PS_STARTUP_SETTLE_MS;
            bool packKnown = !packNoSensor || (s->packTrip == PS_PACK_TEMP_NO_SENSOR);
            if (settled && packKnown)
            {
                // The trip itself takes PS_PACK_TEMP_TRIP_MS. Before anything is switched on, one look is enough
                PsPackTemp_t bootTrip = s->packTrip;
                if (packHotNow)
                {
                    bootTrip = PS_PACK_TEMP_HOT;
                }
                else if (packColdNow)
                {
                    bootTrip = PS_PACK_TEMP_COLD;
                }

                if (onLipo && (in->vLipo < PS_BATT_BOOT_MIN_V))
                {
                    // Flat pack and nothing else to run from. Nothing is on yet, so there is nothing to wait for:
                    // open the path at once (build spec: "at every boot, if the pack is under 9.9 V and the DCDC
                    // is absent, set it again at once"). The board loses power here.
                    s->battery = PS_BATT_DISCONNECTED;
                    s->packTempCutoff = false;
                    s->busAlive = false;
                    events |= PS_EVENT_CUTOFF_LOW_BATTERY;
                }
                else if (onLipo && (bootTrip != PS_PACK_TEMP_OK))
                {
                    // Rebooted into a pack that is still too hot or too cold, or whose required thermistor is still
                    // missing (the cut-off does not latch through a power loss)
                    s->packTrip = bootTrip;
                    stopTimer(&s->tPackClear);
                    stopTimer(&s->tPackLost);
                    s->battery = PS_BATT_TEMP_DISCONNECTED;
                    s->packTempCutoff = true;
                    s->busAlive = false;
                    events |= PS_EVENT_CUTOFF_PACK_TEMP;
                }
                else
                {
                    s->battery = PS_BATT_OK;
                }
                events |= PS_EVENT_STARTUP_DONE;
            }
            break;
        }

        case PS_BATT_OK:
        case PS_BATT_LOW:
        {
            bool cutoff = heldFor(&s->tCutoff, onLipo && (in->vLipo < PS_BATT_CUTOFF_V), now, PS_BATT_CUTOFF_MS);

            if (s->packTrip != PS_PACK_TEMP_OK)
            {
                s->packTempCutoff = true;
                events |= PS_EVENT_CUTOFF_PACK_TEMP;
                if (onLipo)
                {
                    // The LiPo is carrying the car: loads off first, then open the path (the board then dies)
                    s->battery = PS_BATT_CUTOFF_PENDING;
                    s->pendingSinceMs = now;
                }
                else
                {
                    // Another source has the bus: just take the pack off it, the loads carry on
                    s->battery = PS_BATT_TEMP_DISCONNECTED;
                    s->busAlive = true;
                }
            }
            else if (cutoff)
            {
                s->battery = PS_BATT_CUTOFF_PENDING;
                s->packTempCutoff = false;
                s->pendingSinceMs = now;
                events |= PS_EVENT_CUTOFF_LOW_BATTERY;
            }
            else if (s->battery == PS_BATT_OK)
            {
                if (heldFor(&s->tLow, onLipo && (in->vLipo < PS_BATT_LOW_V), now, PS_BATT_LOW_MS))
                {
                    s->battery = PS_BATT_LOW;     // the shedding itself is done by the load shedding block below
                    stopTimer(&s->tLowClear);
                    events |= PS_EVENT_BATTERY_LOW;
                }
            }
            else
            {
                bool recovered = !onLipo || (in->vLipo > PS_BATT_LOW_CLEAR_V);
                if (heldFor(&s->tLowClear, recovered, now, PS_BATT_LOW_CLEAR_MS))
                {
                    s->battery = PS_BATT_OK;
                    stopTimer(&s->tLow);
                }
            }

            if ((s->battery != PS_BATT_OK) && (s->battery != PS_BATT_LOW))
            {
                stopTimer(&s->tCutoff);
                stopTimer(&s->tLow);
                stopTimer(&s->tLowClear);
                stopTimer(&s->tReconnect);
                stopTimer(&s->tBusAlive);
            }
            break;
        }

        case PS_BATT_CUTOFF_PENDING:
        {
            // Every load is off (cutoffLoads). Give the DTC time to go out, then open the LiPo path.
            if ((uint32_t)(now - s->pendingSinceMs) >= PS_CUTOFF_LOADS_OFF_MS)
            {
                s->battery = s->packTempCutoff ? PS_BATT_TEMP_DISCONNECTED : PS_BATT_DISCONNECTED;
                s->busAlive = false;
                stopTimer(&s->tBusAlive);
                stopTimer(&s->tReconnect);
            }
            break;
        }

        case PS_BATT_DISCONNECTED:
        case PS_BATT_TEMP_DISCONNECTED:
        default:
        {
            /*
             * MCU_BAT_DISC is high. Normally the board loses power here and nothing below ever runs.
             * If we are still running, either another source holds the bus (bus up and clearly above the LiPo
             * input: the loads may run on it), or the disconnect did not work (bus still at the LiPo voltage:
             * keep the loads off, that is all firmware can do for the pack).
             */
            bool busHeldByOther = (in->vBus > PS_BUS_ALIVE_MIN_V) && (in->vBus > (in->vLipo + PS_SOURCE_NEAR_BUS_V));
            if (!s->busAlive)
            {
                if (heldFor(&s->tBusAlive, busHeldByOther, now, PS_BUS_ALIVE_MS))
                {
                    s->busAlive = true;
                    stopTimer(&s->tBusAlive);
                }
            }
            else if (heldFor(&s->tBusAlive, onLipo && s->lipoSupplying, now, PS_BUS_ALIVE_MS))
            {
                // The loads were left running on the other source, that source has gone, and the pack is now
                // delivering current through a path that is commanded open: the disconnect is not working.
                // Loads off, the same as in every other case where the board is still alive after a disconnect.
                s->busAlive = false;
                stopTimer(&s->tBusAlive);
                events |= PS_EVENT_DISCONNECT_FAILED;
                events |= (s->battery == PS_BATT_TEMP_DISCONNECTED) ? PS_EVENT_CUTOFF_PACK_TEMP
                                                                    : PS_EVENT_CUTOFF_LOW_BATTERY;
            }

            if (s->battery == PS_BATT_TEMP_DISCONNECTED)
            {
                if (s->packTrip == PS_PACK_TEMP_OK)
                {
                    s->battery = PS_BATT_OK;
                    events |= PS_EVENT_LIPO_RECONNECTED;
                }
            }
            else
            {
                // Low voltage disconnect: only give the pack back to the bus while the DCDC is carrying everything
                bool recovered = s->dcdcPresent && (in->vLipo > PS_BATT_RECONNECT_V);
                if (heldFor(&s->tReconnect, recovered, now, PS_BATT_RECONNECT_MS))
                {
                    s->battery = PS_BATT_OK;
                    events |= PS_EVENT_LIPO_RECONNECTED;
                }
            }

            if (s->battery == PS_BATT_OK)
            {
                s->busAlive = false;
                s->packTempCutoff = false;
                stopTimer(&s->tBusAlive);
                stopTimer(&s->tReconnect);
                stopTimer(&s->tCutoff);
                stopTimer(&s->tLow);
            }
            break;
        }
    }

    /*---------------------------------------------- Load shedding -------------------------------------------------*/
    {
        // Both sources feeding the bus at once means the DCDC cannot carry the load on its own (it is in its current
        // limit and has sagged onto the LiPo). dcdcSupplying covers the DCDC having sagged below "present".
        bool dcdcThere = s->dcdcPresent || s->dcdcSupplying;

        bool dcdcOver = heldFor(&s->tDcdcOver, in->iDcdc > PS_DCDC_SHED_A, now, PS_DCDC_SHED_MS);
        bool lipoOver = heldFor(&s->tLipoOver, in->iLipo > PS_LIPO_SHED_A, now, PS_LIPO_SHED_MS);
        bool assist = heldFor(&s->tLipoAssist, dcdcThere && (in->iLipo > PS_LIPO_ASSIST_A), now, PS_LIPO_ASSIST_MS);
        bool battLow = heldFor(&s->tLowShed, onLipo && (in->vLipo < PS_BATT_LOW_V), now, PS_BATT_LOW_MS);

        // Power path FETs: hot with hysteresis, and one more level for every PS_PATH_OVERTEMP_MS they stay hot
        if (!in->pathTempValid)
        {
            s->pathOvertemp = false;
        }
        else if (in->pathTempC >= PS_PATH_OVERTEMP_C)
        {
            s->pathOvertemp = true;
        }
        else if (in->pathTempC < PS_PATH_OVERTEMP_CLEAR_C)
        {
            s->pathOvertemp = false;
        }
        bool pathHot = heldFor(&s->tPathHot, in->pathTempValid && (in->pathTempC >= PS_PATH_OVERTEMP_C), now,
                               PS_PATH_OVERTEMP_MS);

        if (dcdcOver || lipoOver || assist || battLow || pathHot)
        {
            // Restart the debounces: the next level needs the condition to persist for the full time again
            stopTimer(&s->tDcdcOver);
            stopTimer(&s->tLipoOver);
            stopTimer(&s->tLipoAssist);
            stopTimer(&s->tLowShed);
            stopTimer(&s->tPathHot);
            stopTimer(&s->tCalm);
            stopTimer(&s->tBackoffReset);

            if (s->overloadShed < PS_SHED_MAX_LEVEL)
            {
                s->overloadShed++;
                events |= PS_EVENT_SHED_CHANGED;

                // Tripped again soon after giving a level back: wait longer before the next try
                if (s->haveRestored && ((uint32_t)(now - s->lastRestoreMs) < PS_SHED_RETRIP_MS))
                {
                    s->restoreMs *= 2U;
                    if (s->restoreMs > PS_SHED_RESTORE_MAX_MS)
                    {
                        s->restoreMs = PS_SHED_RESTORE_MAX_MS;
                    }
                }
            }
        }
        else
        {
            // Calm = comfortably inside every limit above (each has hysteresis), so giving a load back has room
            bool sharing = dcdcThere && (in->iLipo >= PS_SUPPLYING_ON_A);
            bool battOk = !onLipo || (in->vLipo > PS_BATT_LOW_CLEAR_V);
            bool calm = (in->iDcdc < PS_DCDC_RESTORE_A) && (in->iLipo < PS_LIPO_RESTORE_A) && !sharing && battOk &&
                        !s->pathOvertemp;

            if (s->overloadShed > 0U)
            {
                stopTimer(&s->tBackoffReset);
                if (heldFor(&s->tCalm, calm, now, s->restoreMs))
                {
                    s->overloadShed--;
                    s->haveRestored = true;
                    s->lastRestoreMs = now;
                    stopTimer(&s->tCalm);
                    events |= PS_EVENT_SHED_CHANGED;
                }
            }
            else
            {
                stopTimer(&s->tCalm);
                if (heldFor(&s->tBackoffReset, calm, now, PS_SHED_BACKOFF_RESET_MS))
                {
                    s->restoreMs = PS_SHED_RESTORE_MS;
                    s->haveRestored = false;
                }
            }
        }
    }

    /*--------------------------------------------- Power path faults ----------------------------------------------*/
    {
        bool dcdcTrip = in->dcdcFlt && (in->vDcdc > PS_DCDC_FLT_VALID_MIN_V) && (in->vDcdc < PS_DCDC_FLT_VALID_MAX_V);
        bool fault = heldFor(&s->tDcdcFlt, dcdcTrip, now, PS_PATH_FLT_MS);
        if (fault && !s->dcdcPathFault)
        {
            events |= PS_EVENT_DCDC_PATH_FAULT;
        }
        s->dcdcPathFault = fault;

        bool lipoTrip = in->lipoFlt && (in->vLipo > PS_LIPO_FLT_VALID_MIN_V);
        fault = heldFor(&s->tLipoFlt, lipoTrip, now, PS_PATH_FLT_MS);
        if (fault && !s->lipoPathFault)
        {
            events |= PS_EVENT_LIPO_PATH_FAULT;
        }
        s->lipoPathFault = fault;

        bool over = heldFor(&s->tDcdcOv, in->vDcdc > PS_DCDC_OVERVOLTAGE_V, now, PS_DCDC_OVERVOLTAGE_MS);
        if (over && !s->dcdcOvervoltage)
        {
            events |= PS_EVENT_DCDC_OVERVOLTAGE;
        }
        s->dcdcOvervoltage = over;

        bool missing = heldFor(&s->tDcdcMissing, in->hvOn && !s->dcdcPresent, now, PS_DCDC_MISSING_MS);
        if (missing && !s->dcdcMissing)
        {
            events |= PS_EVENT_DCDC_MISSING;
        }
        s->dcdcMissing = missing;
    }

    fillOutputs(s, source, events, out);
}

const char *psBatteryName(PsBattery_t battery)
{
    switch (battery)
    {
        case PS_BATT_STARTUP:               return "startup";
        case PS_BATT_OK:                    return "ok";
        case PS_BATT_LOW:                   return "LOW";
        case PS_BATT_CUTOFF_PENDING:        return "CUTOFF PENDING";
        case PS_BATT_DISCONNECTED:          return "DISCONNECTED";
        case PS_BATT_TEMP_DISCONNECTED:     return "PACK TEMP DISCONNECTED";
        default:                            return "?";
    }
}

const char *psPackTempName(PsPackTemp_t packTrip)
{
    switch (packTrip)
    {
        case PS_PACK_TEMP_OK:           return "ok";
        case PS_PACK_TEMP_HOT:          return "TOO HOT";
        case PS_PACK_TEMP_COLD:         return "TOO COLD";
        case PS_PACK_TEMP_NO_SENSOR:    return "NO THERMISTOR";
        default:                        return "?";
    }
}

const char *psSourceName(PsSource_t source)
{
    switch (source)
    {
        case PS_SOURCE_LIPO_ONLY:       return "LiPo";
        case PS_SOURCE_DCDC:            return "DCDC";
        case PS_SOURCE_DCDC_AND_LIPO:   return "DCDC+LiPo";
        case PS_SOURCE_UNKNOWN:
        default:                        return "unknown";
    }
}
