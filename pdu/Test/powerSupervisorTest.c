/*
 * PC test of the PDU power supervisor logic (pdu/Src/powerSupervisor.c). Not part of the firmware build.
 *
 * Build and run from the repo root:
 *     gcc -std=c11 -Wall -Wextra -Werror -Ipdu/Inc pdu/Test/powerSupervisorTest.c pdu/Src/powerSupervisor.c \
 *         -o /tmp/psTest && /tmp/psTest
 *
 * Each scenario feeds psStep() the measurements a real situation would give, one 20 ms step at a time, and checks
 * what it decides and when.
 */
#include <stdio.h>
#include <stdlib.h>

#include "powerSupervisor.h"

static PsState_t st;
static PsInputs_t in;
static PsOutputs_t out;
static uint32_t eventsSeen;
static int failures;
static int checks;
static const char *scenario = "";

#define CHECK(cond) do { \
        checks++; \
        if (!(cond)) { \
            failures++; \
            printf("  FAIL [%s] line %d: %s (t=%lu ms, batt=%s, src=%s, shed=%u)\n", scenario, __LINE__, #cond, \
                   (unsigned long)(in.nowMs - t0), psBatteryName(out.battery), psSourceName(out.source), out.shedLevel); \
        } \
    } while (0)

static uint32_t t0;

static void begin(const char *name, uint32_t startMs)
{
    scenario = name;
    psInit(&st);
    in = (PsInputs_t){0};
    in.nowMs = startMs;
    in.valid = true;
    t0 = startMs;
    eventsSeen = 0U;
    out = (PsOutputs_t){0};
    printf("%s\n", name);
}

// Run the supervisor for ms with the inputs as they are now
static void run(uint32_t ms)
{
    for (uint32_t t = 0U; t < ms; t += PS_STEP_PERIOD_MS)
    {
        psStep(&st, &in, &out);
        eventsSeen |= out.events;
        in.nowMs += PS_STEP_PERIOD_MS;
    }
}

static bool saw(uint32_t event)
{
    return (eventsSeen & event) != 0U;
}

// LiPo alone at the given voltage and load
static void onLipo(float volts, float amps)
{
    in.vLipo = volts;
    in.vBus = volts - (amps * 0.004f);
    in.vDcdc = 0.0f;
    in.iLipo = amps;
    in.iDcdc = 0.0f;
}

// Healthy DCDC carrying the load, LiPo resting at lipoVolts
static void onDcdc(float lipoVolts, float amps)
{
    in.vDcdc = 13.79f;
    in.vBus = 13.79f - (amps * 0.004f);
    in.vLipo = lipoVolts;
    in.iDcdc = amps;
    in.iLipo = 0.0f;
}

int main(void)
{
    /*---------------------------------------------------------------------------------------------------------*/
    begin("1. Normal boot on a healthy LiPo", 0U);
    onLipo(12.0f, 0.1f);
    run(PS_STARTUP_SETTLE_MS - 20U);
    CHECK(out.battery == PS_BATT_STARTUP && out.cutoffLoads && !out.openLipoPath);  // still holding the loads off
    run(80U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath);
    CHECK(saw(PS_EVENT_STARTUP_DONE) && !saw(PS_EVENT_CUTOFF_LOW_BATTERY));
    onLipo(11.8f, 8.0f);
    run(60000U);
    CHECK(out.battery == PS_BATT_OK && out.source == PS_SOURCE_LIPO_ONLY && out.shedLevel == 0U);
    CHECK(out.lipoSupplying && !out.dcdcPresent && !out.dcdcMissing);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("2. Boot on a flat LiPo (9.8 V, no DCDC): nothing turns on, path opened at once", 1000U);
    onLipo(9.8f, 0.1f);
    run(PS_STARTUP_SETTLE_MS - 20U);
    CHECK(out.battery == PS_BATT_STARTUP && out.cutoffLoads && !out.openLipoPath);
    run(60U);
    CHECK(out.battery == PS_BATT_DISCONNECTED && out.cutoffLoads && out.openLipoPath);
    CHECK(saw(PS_EVENT_CUTOFF_LOW_BATTERY) && saw(PS_EVENT_STARTUP_DONE));
    // Disconnect did not work (bus still at the LiPo voltage): loads stay off for good, path stays commanded open
    onLipo(10.9f, 0.1f);
    run(120000U);
    CHECK(out.battery == PS_BATT_DISCONNECTED && out.cutoffLoads && out.openLipoPath);

    begin("2b. Boot at 10.0 V (just above the boot minimum): comes up", 0U);
    onLipo(10.0f, 0.1f);
    run(PS_STARTUP_SETTLE_MS + 60U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("3. Bench supply (12.0 V) on the DCDC input, no LiPo fitted: runs normally", 0U);
    in.vDcdc = 12.0f; in.vBus = 11.95f; in.vLipo = 0.02f; in.iDcdc = 0.1f; in.iLipo = 0.0f;
    run(1000U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath);
    in.iDcdc = 12.0f;
    run(60000U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath && out.shedLevel == 0U);
    CHECK(out.source == PS_SOURCE_DCDC && !out.dcdcPresent);    // supplying, but not at the 13 V "healthy" level
    // Same supply sagging to 9.0 V: still not a battery, so no cut-off
    in.vDcdc = 9.0f; in.vBus = 8.95f;
    run(10000U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("4. Low voltage cut-off: 2 s below 9.6 V on the LiPo, dips shorter than that are ignored", 5000U);
    onLipo(11.0f, 20.0f);
    run(2000U);
    CHECK(out.battery == PS_BATT_OK);
    onLipo(9.5f, 40.0f);
    run(PS_BATT_CUTOFF_MS - 100U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads);
    onLipo(10.5f, 20.0f);       // recovered before the 2 s were up
    run(1000U);
    CHECK(out.battery == PS_BATT_OK && !saw(PS_EVENT_CUTOFF_LOW_BATTERY));
    onLipo(9.5f, 40.0f);
    run(PS_BATT_CUTOFF_MS - 100U);
    CHECK(out.battery == PS_BATT_OK);                       // the earlier dip must not count towards this one
    run(140U);
    CHECK(out.battery == PS_BATT_CUTOFF_PENDING && out.cutoffLoads && !out.openLipoPath);
    CHECK(saw(PS_EVENT_CUTOFF_LOW_BATTERY));
    onLipo(10.4f, 0.1f);        // loads are off now, the pack rebounds: must not cancel the cut-off
    run(PS_CUTOFF_LOADS_OFF_MS + 20U);
    CHECK(out.battery == PS_BATT_DISCONNECTED && out.openLipoPath && out.cutoffLoads);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("5. Low battery on the LiPo alone: warns, sheds a level every 5 s it stays low, gives back slowly", 0U);
    onLipo(11.5f, 30.0f);
    run(1000U);
    onLipo(10.1f, 30.0f);
    run(PS_BATT_LOW_MS - 100U);
    CHECK(out.battery == PS_BATT_OK && out.shedLevel == 0U);
    run(200U);
    CHECK(out.battery == PS_BATT_LOW && out.shedLevel == 1U && saw(PS_EVENT_BATTERY_LOW) && saw(PS_EVENT_SHED_CHANGED));
    CHECK(!out.cutoffLoads && !out.openLipoPath);
    run(PS_BATT_LOW_MS);
    CHECK(out.shedLevel == 2U);
    onLipo(10.4f, 15.0f);       // enough has been shed: back between the low and clear levels, so it holds there
    run(60000U);
    CHECK(out.battery == PS_BATT_LOW && out.shedLevel == 2U);
    onLipo(10.7f, 15.0f);
    run(PS_BATT_LOW_CLEAR_MS + 100U);
    CHECK(out.battery == PS_BATT_OK && out.shedLevel == 2U);    // the warning clears first
    run(PS_SHED_RESTORE_MS - PS_BATT_LOW_CLEAR_MS);
    CHECK(out.shedLevel == 1U);                                 // one level back after 10 s of calm
    onLipo(10.1f, 22.0f);       // giving it back pulls the pack under 10.2 V again
    run(PS_BATT_LOW_MS + 100U);
    CHECK(out.shedLevel == 2U && out.battery == PS_BATT_LOW);
    onLipo(10.7f, 15.0f);
    run(PS_SHED_RESTORE_MS + 200U);
    CHECK(out.shedLevel == 2U);                                 // 10 s is no longer enough (back-off)
    run(PS_SHED_RESTORE_MS);
    CHECK(out.shedLevel == 1U);                                 // 20 s is
    // The cut-off does not care about any of this
    onLipo(9.4f, 25.0f);
    run(PS_BATT_CUTOFF_MS + 100U);
    CHECK(out.battery == PS_BATT_CUTOFF_PENDING && out.cutoffLoads);

    begin("5b. Everything shed for low battery, then the DCDC arrives: it all comes back", 0U);
    onLipo(10.0f, 20.0f);
    run(1000U);
    CHECK(out.battery == PS_BATT_OK);
    run((3U * PS_BATT_LOW_MS) + 200U);
    CHECK(out.shedLevel == 3U && out.battery == PS_BATT_LOW);
    run(30000U);
    CHECK(out.shedLevel == 3U && !out.cutoffLoads);             // capped, and 10.0 V is not a cut-off
    onDcdc(10.3f, 20.0f);
    run(PS_BATT_LOW_CLEAR_MS + 200U);
    CHECK(out.battery == PS_BATT_OK);
    run((3U * PS_SHED_RESTORE_MS) + 200U);
    CHECK(out.shedLevel == 0U);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("6. HV comes up, DCDC appears after 1 s: source switches, no 'DCDC missing'", 0U);
    onLipo(11.6f, 12.0f);
    run(3000U);
    in.hvOn = true;
    run(1000U);
    CHECK(!out.dcdcPresent && !out.dcdcMissing);
    onDcdc(11.9f, 12.0f);
    run(PS_DCDC_PRESENT_ON_MS + 60U);
    CHECK(out.dcdcPresent && out.source == PS_SOURCE_DCDC && saw(PS_EVENT_DCDC_PRESENT));
    run(30000U);
    CHECK(!saw(PS_EVENT_DCDC_MISSING) && out.shedLevel == 0U && out.battery == PS_BATT_OK);
    // DCDC with a flat LiPo sitting behind its (blocking) ideal diode: the LiPo limits must not act
    onDcdc(9.0f, 30.0f);
    run(30000U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath && out.shedLevel == 0U);
    // HV drops: back on the LiPo within the 40 ms debounce
    in.hvOn = false;
    onLipo(11.5f, 12.0f);
    run(PS_DCDC_PRESENT_OFF_MS + 40U);
    CHECK(!out.dcdcPresent && out.source == PS_SOURCE_LIPO_ONLY && saw(PS_EVENT_DCDC_LOST));

    begin("6a. DCDC at its slowest, 1.9 s after HV on: still no 'DCDC missing'", 0U);
    onLipo(11.6f, 12.0f);
    run(3000U);
    in.hvOn = true;
    run(1900U);
    CHECK(!out.dcdcPresent && !out.dcdcMissing);
    onDcdc(11.9f, 12.0f);
    run(30000U);
    CHECK(out.dcdcPresent && !out.dcdcMissing && !saw(PS_EVENT_DCDC_MISSING));

    begin("6b. HV on but the DCDC never shows up: flagged after 3 s, once", 0U);
    onLipo(11.6f, 12.0f);
    run(1000U);
    in.hvOn = true;
    run(PS_DCDC_MISSING_MS - 100U);
    CHECK(!out.dcdcMissing && !saw(PS_EVENT_DCDC_MISSING));
    run(200U);
    CHECK(out.dcdcMissing && saw(PS_EVENT_DCDC_MISSING));
    eventsSeen = 0U;
    run(10000U);
    CHECK(out.dcdcMissing && !saw(PS_EVENT_DCDC_MISSING));  // the event is a one shot

    /*---------------------------------------------------------------------------------------------------------*/
    begin("7. DCDC overload sheds one level per second, gives back one level per 10 s", 0U);
    onDcdc(12.0f, 30.0f);
    run(2000U);
    CHECK(out.shedLevel == 0U);
    onDcdc(12.0f, 50.0f);
    run(PS_DCDC_SHED_MS - 100U);
    CHECK(out.shedLevel == 0U);
    run(200U);
    CHECK(out.shedLevel == 1U && saw(PS_EVENT_SHED_CHANGED));
    run(PS_DCDC_SHED_MS);
    CHECK(out.shedLevel == 2U);
    run(PS_DCDC_SHED_MS);
    CHECK(out.shedLevel == 3U);
    run(5000U);
    CHECK(out.shedLevel == 3U);                             // capped
    onDcdc(12.0f, 30.0f);
    run(PS_SHED_RESTORE_MS - 100U);
    CHECK(out.shedLevel == 3U);
    run(200U);
    CHECK(out.shedLevel == 2U);
    run(PS_SHED_RESTORE_MS + 20U);
    CHECK(out.shedLevel == 1U);
    run(PS_SHED_RESTORE_MS + 20U);
    CHECK(out.shedLevel == 0U);
    // Between the shed and restore currents: holds whatever level it is at
    onDcdc(12.0f, 50.0f);
    run(PS_DCDC_SHED_MS + 100U);
    CHECK(out.shedLevel == 1U);
    onDcdc(12.0f, 40.0f);
    run(60000U);
    CHECK(out.shedLevel == 1U);

    begin("7b. Restoring a load that trips it again: the wait doubles each time", 0U);
    onDcdc(12.0f, 50.0f);
    run(PS_DCDC_SHED_MS + 600U);
    CHECK(out.shedLevel == 1U);
    onDcdc(12.0f, 30.0f);
    run(PS_SHED_RESTORE_MS + 100U);
    CHECK(out.shedLevel == 0U);
    onDcdc(12.0f, 50.0f);                                   // the restored load overloads it again
    run(PS_DCDC_SHED_MS + 100U);
    CHECK(out.shedLevel == 1U);
    onDcdc(12.0f, 30.0f);
    run(PS_SHED_RESTORE_MS + 100U);
    CHECK(out.shedLevel == 1U);                             // 10 s is no longer enough
    run(PS_SHED_RESTORE_MS + 100U);
    CHECK(out.shedLevel == 0U);                             // 20 s is

    /*---------------------------------------------------------------------------------------------------------*/
    begin("8. LiPo helping a sagging DCDC for 2 s sheds a level", 0U);
    onDcdc(12.6f, 40.0f);
    run(2000U);
    in.vDcdc = 12.7f; in.vBus = 12.5f; in.iLipo = 6.0f;     // DCDC pulled down onto a full LiPo
    run(PS_LIPO_ASSIST_MS - 100U);
    CHECK(out.shedLevel == 0U && out.source == PS_SOURCE_DCDC_AND_LIPO);
    run(200U);
    CHECK(out.shedLevel == 1U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath);

    begin("8b. LiPo alone above 60 A for 0.5 s sheds a level (breaker is 70.5 A)", 0U);
    onLipo(11.5f, 30.0f);
    run(2000U);
    onLipo(10.9f, 62.0f);
    run(PS_LIPO_SHED_MS + 60U);
    CHECK(out.shedLevel == 1U);

    begin("8c. DCDC in its current limit, sagged onto the LiPo (no longer 'present'): still sheds", 0U);
    onDcdc(11.8f, 40.0f);
    run(2000U);
    in.vDcdc = 11.7f; in.vBus = 11.5f; in.vLipo = 11.7f; in.iDcdc = 45.0f; in.iLipo = 20.0f;
    run(PS_DCDC_PRESENT_OFF_MS + 40U);
    CHECK(!out.dcdcPresent && out.source == PS_SOURCE_DCDC_AND_LIPO);
    run(PS_LIPO_ASSIST_MS);
    CHECK(out.shedLevel == 1U);
    run(PS_LIPO_ASSIST_MS + 40U);
    CHECK(out.shedLevel == 2U);
    onDcdc(11.6f, 30.0f);       // shedding was enough: the DCDC recovers and carries it alone
    run(PS_SHED_RESTORE_MS + 200U);
    CHECK(out.shedLevel == 1U && out.dcdcPresent && out.source == PS_SOURCE_DCDC);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("9. DCDC path breaker trips (FLT low with the input in range)", 0U);
    onDcdc(12.0f, 40.0f);
    run(2000U);
    CHECK(out.dcdcPresent);
    in.dcdcFlt = true; in.iDcdc = 0.0f; in.iLipo = 40.0f; in.vBus = 11.8f;
    run(PS_PATH_FLT_MS + 60U);
    CHECK(out.dcdcPathFault && saw(PS_EVENT_DCDC_PATH_FAULT) && !out.dcdcPresent);
    CHECK(out.source == PS_SOURCE_LIPO_ONLY);
    in.dcdcFlt = false; onDcdc(12.0f, 40.0f);               // LM74930 retries after 10.7 s
    run(1000U);
    CHECK(!out.dcdcPathFault && out.dcdcPresent && out.source == PS_SOURCE_DCDC);

    begin("9b. FLT low only because the input is in UVLO or absent is not a fault", 0U);
    onLipo(11.8f, 5.0f);
    in.vDcdc = 6.0f; in.dcdcFlt = true;                     // DCDC ramping through the UVLO region
    run(5000U);
    CHECK(!out.dcdcPathFault && !saw(PS_EVENT_DCDC_PATH_FAULT));
    in.vDcdc = 16.0f;                                       // over voltage: path open, reported as OV not as a trip
    run(PS_DCDC_OVERVOLTAGE_MS + 60U);
    CHECK(out.dcdcOvervoltage && saw(PS_EVENT_DCDC_OVERVOLTAGE) && !out.dcdcPathFault && !out.dcdcPresent);

    begin("9c. LiPo path breaker trips while the DCDC carries the bus", 0U);
    onDcdc(11.9f, 20.0f);
    run(2000U);
    in.lipoFlt = true;
    run(PS_PATH_FLT_MS + 60U);
    CHECK(out.lipoPathFault && saw(PS_EVENT_LIPO_PATH_FAULT));

    /*---------------------------------------------------------------------------------------------------------*/
    begin("10. Pack over temperature with the DCDC up: pack taken off the bus, loads carry on", 0U);
    onDcdc(12.2f, 25.0f);
    in.packTempValid = true; in.packTempC = 40.0f;
    run(2000U);
    in.packTempC = 61.0f;
    run(PS_PACK_TEMP_TRIP_MS - 100U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath);
    run(200U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);
    CHECK(saw(PS_EVENT_CUTOFF_PACK_TEMP) && out.packTrip == PS_PACK_TEMP_HOT);
    in.packTempC = 57.0f;                                   // not under the clear level yet
    run(60000U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);
    in.packTempC = 54.0f;
    run(PS_PACK_TEMP_CLEAR_MS + 100U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath && saw(PS_EVENT_LIPO_RECONNECTED));

    begin("10b. Same with a full LiPo only 0.7 V under a loaded DCDC bus: still only the pack is taken off", 0U);
    in.vDcdc = 13.5f; in.vBus = 13.3f; in.vLipo = 12.6f; in.iDcdc = 50.0f; in.iLipo = 0.0f;
    in.packTempValid = true; in.packTempC = 61.0f;
    run(PS_PACK_TEMP_TRIP_MS + 1000U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);

    begin("10c. Pack taken off for temperature, then the DCDC goes and the path did NOT open: loads off", 0U);
    onDcdc(12.2f, 25.0f);
    in.packTempValid = true; in.packTempC = 61.0f;
    run(PS_PACK_TEMP_TRIP_MS + 1000U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);
    eventsSeen = 0U;
    onLipo(12.0f, 25.0f);                                   // still running, and the pack is carrying the loads
    run(PS_BUS_ALIVE_MS - 100U);
    CHECK(!out.cutoffLoads);
    run(200U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && out.cutoffLoads);
    CHECK(saw(PS_EVENT_CUTOFF_PACK_TEMP));              // so the "boards off" DTC goes out before the loads go
    CHECK(saw(PS_EVENT_DISCONNECT_FAILED));
    onLipo(12.1f, 0.15f);                                   // loads are off, only the PDU itself is left
    run(60000U);
    CHECK(out.cutoffLoads && out.openLipoPath);
    onDcdc(12.1f, 0.2f);                                    // DCDC back: the loads may run on it again
    run(PS_BUS_ALIVE_MS + 100U);
    CHECK(!out.cutoffLoads && out.openLipoPath);

    begin("10d. Pack taken off for temperature, DCDC sags under overload (path open, no pack current): loads stay", 0U);
    onDcdc(12.4f, 25.0f);
    in.packTempValid = true; in.packTempC = 61.0f;
    run(PS_PACK_TEMP_TRIP_MS + 1000U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && !out.cutoffLoads);
    in.vDcdc = 12.0f; in.vBus = 11.8f; in.iDcdc = 40.0f; in.iLipo = 0.0f;   // no longer "present", LiPo input above the bus
    run(30000U);
    CHECK(!out.dcdcPresent && out.battery == PS_BATT_TEMP_DISCONNECTED && !out.cutoffLoads);
    CHECK(!saw(PS_EVENT_DISCONNECT_FAILED));

    begin("11. Boot on the LiPo alone with the pack already too hot: nothing turns on, path opened", 0U);
    onLipo(11.5f, 0.1f);
    in.packTempValid = true; in.packTempC = 62.0f;
    run(PS_STARTUP_SETTLE_MS + 60U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && out.cutoffLoads);
    CHECK(saw(PS_EVENT_CUTOFF_PACK_TEMP));

    begin("11b. Same, but it gets hot while running", 0U);
    onLipo(11.5f, 20.0f);
    in.packTempValid = true; in.packTempC = 45.0f;
    run(2000U);
    CHECK(out.battery == PS_BATT_OK);
    in.packTempC = 60.5f;
    run(PS_PACK_TEMP_TRIP_MS + 60U);
    CHECK(out.battery == PS_BATT_CUTOFF_PENDING && out.cutoffLoads && !out.openLipoPath);
    run(PS_CUTOFF_LOADS_OFF_MS + 20U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath);

    begin("11c. No pack thermistor fitted (reading invalid): never acts on temperature", 0U);
    onLipo(11.5f, 20.0f);
    in.packTempValid = false; in.packTempC = 150.0f;
    run(120000U);
    CHECK(out.battery == PS_BATT_OK && out.packTrip == PS_PACK_TEMP_OK && !out.openLipoPath);

    begin("11d. Thermistor breaks while disconnected for temperature: released after 10 s", 0U);
    onDcdc(12.2f, 25.0f);
    in.packTempValid = true; in.packTempC = 65.0f;
    run(1000U);
    run(PS_PACK_TEMP_TRIP_MS + 100U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED);
    in.packTempValid = false;
    run(PS_PACK_SENSOR_LOST_MS + 100U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath);

    begin("11e. Pack below -20 C with the DCDC up: pack taken off the bus, loads carry on, back above -15 C", 0U);
    onDcdc(11.8f, 25.0f);
    in.packTempValid = true; in.packTempC = -10.0f;
    run(2000U);
    in.packTempC = -21.0f;
    run(PS_PACK_TEMP_TRIP_MS - 100U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath && out.packTrip == PS_PACK_TEMP_OK);
    run(200U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);
    CHECK(saw(PS_EVENT_CUTOFF_PACK_TEMP) && out.packTrip == PS_PACK_TEMP_COLD);
    in.packTempC = -16.0f;                                  // not above the clear level yet
    run(60000U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);
    in.packTempC = -14.0f;
    run(PS_PACK_TEMP_CLEAR_MS + 100U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath && out.packTrip == PS_PACK_TEMP_OK);
    CHECK(saw(PS_EVENT_LIPO_RECONNECTED));

    begin("11f. Boot on the LiPo alone with the pack below -20 C: nothing turns on, path opened", 0U);
    onLipo(11.0f, 0.1f);
    in.packTempValid = true; in.packTempC = -25.0f;
    run(PS_STARTUP_SETTLE_MS + 60U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && out.cutoffLoads);
    CHECK(saw(PS_EVENT_CUTOFF_PACK_TEMP) && out.packTrip == PS_PACK_TEMP_COLD);

    begin("11g. Reaches -20 C while running on the LiPo alone: loads off first, then the path", 0U);
    onLipo(11.5f, 20.0f);
    in.packTempValid = true; in.packTempC = -5.0f;
    run(2000U);
    CHECK(out.battery == PS_BATT_OK);
    in.packTempC = -20.0f;
    run(PS_PACK_TEMP_TRIP_MS + 60U);
    CHECK(out.battery == PS_BATT_CUTOFF_PENDING && out.cutoffLoads && !out.openLipoPath);
    run(PS_CUTOFF_LOADS_OFF_MS + 20U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && out.packTrip == PS_PACK_TEMP_COLD);

    begin("11h. A pack just inside the limits (-19 C, then 59 C) never trips", 0U);
    onLipo(11.5f, 20.0f);
    in.packTempValid = true; in.packTempC = -19.0f;
    run(120000U);
    CHECK(out.battery == PS_BATT_OK && out.packTrip == PS_PACK_TEMP_OK && !out.openLipoPath);
    in.packTempC = 59.0f;
    run(120000U);
    CHECK(out.battery == PS_BATT_OK && out.packTrip == PS_PACK_TEMP_OK && !out.openLipoPath);

    begin("11i. Optional thermistor (the default) stops reading while running: nothing is switched", 0U);
    onLipo(11.5f, 20.0f);
    in.packTempValid = true; in.packTempC = 30.0f;
    run(2000U);
    in.packTempValid = false;
    run(120000U);
    CHECK(out.battery == PS_BATT_OK && out.packTrip == PS_PACK_TEMP_OK && !out.openLipoPath && !out.cutoffLoads);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("11j. Thermistor REQUIRED and missing at boot on the LiPo: loads never come on, path opened", 0U);
    onLipo(11.8f, 0.1f);
    in.packSensorRequired = true; in.packTempValid = false;
    run(PS_PACK_SENSOR_FAULT_MS - 100U);
    CHECK(out.battery == PS_BATT_STARTUP && out.cutoffLoads && !out.openLipoPath);     // waiting, loads held off
    run(200U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && out.cutoffLoads);
    CHECK(saw(PS_EVENT_CUTOFF_PACK_TEMP) && saw(PS_EVENT_STARTUP_DONE) && out.packTrip == PS_PACK_TEMP_NO_SENSOR);

    begin("11k. Required thermistor gives its first reading 0.4 s into the boot: normal start", 0U);
    onLipo(11.8f, 0.1f);
    in.packSensorRequired = true; in.packTempValid = false;
    run(400U);
    CHECK(out.battery == PS_BATT_STARTUP && out.cutoffLoads && !out.openLipoPath);
    in.packTempValid = true; in.packTempC = 22.0f;
    run(60U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath && out.packTrip == PS_PACK_TEMP_OK);
    run(60000U);
    CHECK(out.battery == PS_BATT_OK && !saw(PS_EVENT_CUTOFF_PACK_TEMP));

    begin("11l. Required thermistor lost on the DCDC: pack off the bus, loads carry on, back when it reads", 0U);
    onDcdc(12.0f, 25.0f);
    in.packSensorRequired = true; in.packTempValid = true; in.packTempC = 30.0f;
    run(2000U);
    in.packTempValid = false;
    run(PS_PACK_SENSOR_FAULT_MS - 100U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath);
    run(200U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);
    CHECK(saw(PS_EVENT_CUTOFF_PACK_TEMP) && out.packTrip == PS_PACK_TEMP_NO_SENSOR);
    run(120000U);                                           // for as long as there is no reading
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);
    in.packTempValid = true; in.packTempC = 30.0f;
    run(PS_PACK_TEMP_CLEAR_MS + 100U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath && out.packTrip == PS_PACK_TEMP_OK);

    begin("11m. Required thermistor lost on the LiPo alone: loads off first, then the path", 0U);
    onLipo(11.5f, 20.0f);
    in.packSensorRequired = true; in.packTempValid = true; in.packTempC = 30.0f;
    run(2000U);
    in.packTempValid = false;
    run(PS_PACK_SENSOR_FAULT_MS + 60U);
    CHECK(out.battery == PS_BATT_CUTOFF_PENDING && out.cutoffLoads && !out.openLipoPath);
    run(PS_CUTOFF_LOADS_OFF_MS + 20U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && out.packTrip == PS_PACK_TEMP_NO_SENSOR);

    begin("11n. Required thermistor breaks while the pack is off the bus for heat: it stays off", 0U);
    onDcdc(12.2f, 25.0f);
    in.packSensorRequired = true; in.packTempValid = true; in.packTempC = 65.0f;
    run(PS_PACK_TEMP_TRIP_MS + 1000U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.packTrip == PS_PACK_TEMP_HOT);
    eventsSeen = 0U;
    in.packTempValid = false;
    run(PS_PACK_SENSOR_LOST_MS + 5000U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath);
    CHECK(!saw(PS_EVENT_LIPO_RECONNECTED));                 // not even for a moment

    begin("11o. Required thermistor missing, bench supply on the DCDC input, no LiPo: loads run", 0U);
    in.vDcdc = 13.8f; in.vBus = 13.7f; in.vLipo = 0.02f; in.iDcdc = 0.2f; in.iLipo = 0.0f;
    in.packSensorRequired = true; in.packTempValid = false;
    run(PS_PACK_SENSOR_FAULT_MS - 100U);
    CHECK(out.battery == PS_BATT_STARTUP && out.cutoffLoads);
    run(300U);
    CHECK(out.battery == PS_BATT_TEMP_DISCONNECTED && out.openLipoPath && !out.cutoffLoads);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("12. ADC never gives valid data: start-up hold released at 1.5 s, flagged", 0U);
    in.valid = false;
    run(PS_STARTUP_NO_ADC_MS - 100U);
    CHECK(out.battery == PS_BATT_STARTUP && out.cutoffLoads);
    run(200U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath && saw(PS_EVENT_STARTUP_UNCHECKED));

    begin("12b. Measurements drop out mid run: nothing changes, debounces restart", 0U);
    onLipo(11.5f, 20.0f);
    run(2000U);
    onLipo(9.5f, 40.0f);
    run(1500U);
    in.valid = false;
    run(5000U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath);
    in.valid = true;
    run(1500U);
    CHECK(out.battery == PS_BATT_OK);                       // needs a fresh, unbroken 2 s
    run(600U);
    CHECK(out.battery == PS_BATT_CUTOFF_PENDING);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("13. Flat LiPo disconnected, then the DCDC comes up: loads return, pack reconnects once recovered", 0U);
    onLipo(11.0f, 20.0f);
    run(1000U);
    onLipo(9.5f, 30.0f);
    run(PS_BATT_CUTOFF_MS + PS_CUTOFF_LOADS_OFF_MS + 200U);
    CHECK(out.battery == PS_BATT_DISCONNECTED && out.cutoffLoads && out.openLipoPath);
    onDcdc(10.3f, 0.2f);        // HV came up just in time, pack resting at 10.3 V behind the open path
    run(PS_BUS_ALIVE_MS - 100U);
    CHECK(out.cutoffLoads);
    run(200U);
    CHECK(out.battery == PS_BATT_DISCONNECTED && !out.cutoffLoads && out.openLipoPath);
    onDcdc(10.3f, 25.0f);
    run(60000U);
    CHECK(out.battery == PS_BATT_DISCONNECTED && out.openLipoPath);     // 10.3 V is not recovered
    onDcdc(10.8f, 25.0f);
    run(PS_BATT_RECONNECT_MS + 100U);
    CHECK(out.battery == PS_BATT_OK && !out.openLipoPath && !out.cutoffLoads);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("14. Millisecond counter wraps in the middle of everything", 0xFFFFFFFFU - 1500U);
    onLipo(11.0f, 20.0f);
    run(1000U);
    CHECK(out.battery == PS_BATT_OK);
    onLipo(9.5f, 30.0f);
    run(PS_BATT_CUTOFF_MS + 60U);                           // crosses the wrap
    CHECK(out.battery == PS_BATT_CUTOFF_PENDING);
    run(PS_CUTOFF_LOADS_OFF_MS + 20U);
    CHECK(out.battery == PS_BATT_DISCONNECTED && out.openLipoPath);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("15. Boot with the DCDC already up (MCU reset while driving) and a flat LiPo: runs on the DCDC", 0U);
    onDcdc(9.2f, 30.0f);
    run(1000U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath && out.dcdcPresent);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("16. LiPo reading 3 V low (bad divider) while the bus reads normal: no cut-off on one bad reading", 0U);
    in.vLipo = 9.0f; in.vBus = 12.0f; in.vDcdc = 0.0f; in.iLipo = 10.0f; in.iDcdc = 0.0f;
    run(30000U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath && out.shedLevel == 0U);

    begin("17. Stuck-low DCDC fault pin with a healthy DCDC: reported, nothing switched off", 0U);
    onDcdc(11.9f, 25.0f);
    in.dcdcFlt = true; in.hvOn = true;
    run(30000U);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath && out.shedLevel == 0U);
    CHECK(out.source == PS_SOURCE_DCDC && out.dcdcPathFault && out.dcdcMissing);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("18. Power path FETs over temperature: loads shed one level at a time, given back once cooled", 0U);
    onDcdc(12.0f, 30.0f);
    in.pathTempValid = true; in.pathTempC = 80.0f;
    run(30000U);
    CHECK(out.shedLevel == 0U && !out.pathOvertemp);
    in.pathTempC = 106.0f;
    run(PS_PATH_OVERTEMP_MS - 100U);
    CHECK(out.shedLevel == 0U && out.pathOvertemp);         // flagged at once, shed only after it has stayed hot
    run(200U);
    CHECK(out.shedLevel == 1U && saw(PS_EVENT_SHED_CHANGED));
    run(PS_PATH_OVERTEMP_MS);
    CHECK(out.shedLevel == 2U);
    run(4U * PS_PATH_OVERTEMP_MS);
    CHECK(out.shedLevel == PS_SHED_MAX_LEVEL);
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath);  // only sheds, never cuts the car off
    // Cooled a little, but still above the clear level: nothing comes back
    in.pathTempC = 98.0f;
    run(60000U);
    CHECK(out.shedLevel == PS_SHED_MAX_LEVEL && out.pathOvertemp);
    // Properly cool: one level per PS_SHED_RESTORE_MS
    in.pathTempC = 90.0f;
    run(PS_SHED_RESTORE_MS - 100U);
    CHECK(out.shedLevel == PS_SHED_MAX_LEVEL && !out.pathOvertemp);
    run(200U);
    CHECK(out.shedLevel == PS_SHED_MAX_LEVEL - 1U);
    run(3U * PS_SHED_RESTORE_MS);
    CHECK(out.shedLevel == 0U);

    begin("18b. Power path thermistor missing or broken: never sheds on it", 0U);
    onDcdc(12.0f, 30.0f);
    in.pathTempValid = false; in.pathTempC = 150.0f;
    run(60000U);
    CHECK(out.shedLevel == 0U && !out.pathOvertemp);
    // Goes invalid while hot: the flag drops, and what was shed comes back after the normal wait
    in.pathTempValid = true; in.pathTempC = 110.0f;
    run(PS_PATH_OVERTEMP_MS + 100U);
    CHECK(out.shedLevel == 1U && out.pathOvertemp);
    in.pathTempValid = false;
    run(PS_SHED_RESTORE_MS + 100U);
    CHECK(out.shedLevel == 0U && !out.pathOvertemp);

    /*---------------------------------------------------------------------------------------------------------*/
    begin("19. LiPo voltage reading breaks while running on it: reported, loads stay on", 0U);
    onLipo(11.8f, 8.0f);
    run(5000U);
    CHECK(!saw(PS_EVENT_SOURCE_FAULT));
    in.vLipo = 0.0f;
    run(PS_SOURCE_FAULT_MS - 100U);
    CHECK(!saw(PS_EVENT_SOURCE_FAULT));
    run(200U);
    CHECK(saw(PS_EVENT_SOURCE_FAULT) && out.source == PS_SOURCE_LIPO_ONLY);
    eventsSeen = 0U;
    run(60000U);
    CHECK(!saw(PS_EVENT_SOURCE_FAULT));         // sent once, not every step
    CHECK(out.battery == PS_BATT_OK && !out.cutoffLoads && !out.openLipoPath && out.shedLevel == 0U);
    in.vLipo = 11.8f;
    run(1000U);
    in.vLipo = 0.0f;
    run(2000U);
    CHECK(saw(PS_EVENT_SOURCE_FAULT));          // sent again if it comes back

    begin("19b. Bus is up with nothing feeding it: reported. Bus is down: not a fault", 0U);
    in.vBus = 12.0f;
    run(2000U);
    CHECK(saw(PS_EVENT_SOURCE_FAULT) && out.source == PS_SOURCE_UNKNOWN && !out.cutoffLoads);
    begin("19c. Bus is down (MCU powered by the debugger)", 0U);
    run(5000U);
    CHECK(!saw(PS_EVENT_SOURCE_FAULT) && out.source == PS_SOURCE_UNKNOWN);

    begin("19d. Normal running on the DCDC, then on the LiPo when it drops out", 0U);
    onDcdc(12.0f, 30.0f);
    run(10000U);
    onLipo(11.8f, 30.0f);
    run(10000U);
    CHECK(!saw(PS_EVENT_SOURCE_FAULT));

    printf("\n%d checks, %d failed\n", checks, failures);
    return (failures == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
