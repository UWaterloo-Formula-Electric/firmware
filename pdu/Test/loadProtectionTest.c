/**
 * Host test of the load channel protection logic (pdu/Src/loadProtection.c).
 *
 * Build and run from the repository root:
 *   gcc -std=c11 -Wall -Wextra -Werror -Ipdu/Inc pdu/Test/loadProtectionTest.c pdu/Src/loadProtection.c \
 *       -o /tmp/lpTest && /tmp/lpTest
 *
 * The test models what loadSensor.c and loadChannels.c do around lpStep(): the inhibit that holds a load off, the
 * owner's request, and a simple load / switch model that turns a current into what the sense line would read.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "loadProtection.h"

#define SCAN_MS         100U
#define FULL_SCALE_A    63.0f       // HC channel
#define LIMIT_A         LOAD_WIRE_LIMIT_HC_A
#define OPEN_A          LOAD_OPEN_LOAD_HC_A

static int checks = 0;
static int failures = 0;

#define CHECK(cond, ...) \
    do { \
        checks++; \
        if (!(cond)) { \
            failures++; \
            printf("  FAIL line %d: ", __LINE__); \
            printf(__VA_ARGS__); \
            printf("\n"); \
        } \
    } while (0)

/* The world around one channel */
typedef struct {
    LpChannel_t prot;
    uint32_t nowMs;
    bool requested;         // what the owner asked for
    bool inhibit;           // LOAD_INHIBIT_TRIPPED / OVERCURRENT
    bool shed;              // held off by something else (load shedding, cut-off)
    bool trusted;
    float loadAmps;         // what the load draws when it is on
    bool switchFault;       // the switch reports a fault whenever it is on (short circuit)
    float offRaw;           // sense line reading while off
    // results
    uint32_t tripEvents;
    uint32_t lockEvents;
    uint32_t releaseEvents;
    LoadFault_t lastEventFault;
    uint32_t lastTripMs;
    uint32_t lastReleaseMs;
} World_t;

static void worldInit(World_t *w)
{
    memset(w, 0, sizeof(*w));
    lpInit(&w->prot);
    w->trusted = true;
}

static bool driven(const World_t *w)
{
    return w->requested && !w->inhibit && !w->shed;
}

/* What loadChannelSet() does */
static void ownerSet(World_t *w, bool on)
{
    w->requested = on;
    if (!on)
    {
        w->inhibit = false;
    }
}

static void step(World_t *w)
{
    LpInputs_t in;
    LpOutputs_t out;

    memset(&in, 0, sizeof(in));
    w->nowMs += SCAN_MS;
    in.nowMs = w->nowMs;
    in.dtS = (float)SCAN_MS / 1000.0f;
    in.trusted = w->trusted;
    in.driven = driven(w);
    in.requested = w->requested;
    in.heldByProtection = w->inhibit;
    in.limitAmps = LIMIT_A;
    in.openLoadAmps = OPEN_A;
    if (in.driven)
    {
        if (w->switchFault)
        {
            in.raw = 4095.0f;
            in.amps = FULL_SCALE_A;
        }
        else
        {
            in.amps = w->loadAmps;
            in.raw = w->loadAmps / FULL_SCALE_A * 4096.0f;
            if (in.raw > 4095.0f) { in.raw = 4095.0f; }
        }
    }
    else
    {
        in.raw = w->offRaw;
        in.amps = 0.0f;
    }

    lpStep(&w->prot, &in, &out);

    if (out.hold)
    {
        w->inhibit = true;
        w->lastEventFault = out.fault;
        w->lastTripMs = w->nowMs;
        if (out.lockedOut) { w->lockEvents++; } else { w->tripEvents++; }
    }
    if (out.release)
    {
        w->inhibit = false;
        w->releaseEvents++;
        w->lastReleaseMs = w->nowMs;
    }
}

static void run(World_t *w, uint32_t ms)
{
    for (uint32_t t = 0U; t < ms; t += SCAN_MS)
    {
        step(w);
    }
}

/* Runs until the load has been tripped (or timeoutMs has passed). Returns the time it took. */
static uint32_t runUntilHeld(World_t *w, uint32_t timeoutMs)
{
    uint32_t start = w->nowMs;
    while (!w->inhibit && ((w->nowMs - start) < timeoutMs))
    {
        step(w);
    }
    return w->nowMs - start;
}

static uint32_t runUntilReleased(World_t *w, uint32_t timeoutMs)
{
    uint32_t start = w->nowMs;
    while (w->inhibit && ((w->nowMs - start) < timeoutMs))
    {
        step(w);
    }
    return w->nowMs - start;
}

static void scenario(const char *name)
{
    printf("%s\n", name);
}

int main(void)
{
    World_t w;

    scenario("1. Normal load never trips, model settles at (I/limit)^2");
    worldInit(&w);
    w.loadAmps = 10.0f;
    ownerSet(&w, true);
    run(&w, 600000U);
    CHECK(w.tripEvents == 0U && w.lockEvents == 0U && !w.inhibit, "tripped a healthy load");
    CHECK(fabsf(w.prot.heat - (10.0f / 15.0f) * (10.0f / 15.0f)) < 0.01f, "heat %.3f", w.prot.heat);
    CHECK(!w.prot.openLoad && !w.prot.offStateHigh, "diagnostic flag on a healthy load");

    scenario("2. Load exactly at the limit never trips");
    worldInit(&w);
    w.loadAmps = LIMIT_A;
    ownerSet(&w, true);
    run(&w, 3600000U);
    CHECK(w.tripEvents == 0U && !w.inhibit, "tripped at the limit (heat %.3f)", w.prot.heat);

    scenario("3. Short circuit: trip after 0.5 s, three retries 1 s apart, then locked out");
    worldInit(&w);
    w.switchFault = true;
    ownerSet(&w, true);
    uint32_t t = runUntilHeld(&w, 5000U);
    CHECK(w.inhibit && t == LOAD_TRIP_DEBOUNCE_SCANS * SCAN_MS, "first trip after %u ms", (unsigned)t);
    CHECK(w.lastEventFault == LOAD_FAULT_TRIPPED && w.tripEvents == 1U, "wrong fault or count");
    CHECK(w.prot.state == LOAD_PROT_COOLDOWN, "state %d", (int)w.prot.state);
    t = runUntilReleased(&w, 20000U);
    CHECK(!w.inhibit && t >= LOAD_TRIP_OFF_TIME_MS && t <= LOAD_TRIP_OFF_TIME_MS + SCAN_MS,
          "retry after %u ms", (unsigned)t);
    (void)runUntilHeld(&w, 5000U);      // trip 2
    (void)runUntilReleased(&w, 20000U);
    (void)runUntilHeld(&w, 5000U);      // trip 3
    (void)runUntilReleased(&w, 20000U);
    CHECK(w.tripEvents == 3U && w.releaseEvents == 3U && w.lockEvents == 0U, "trips %u releases %u locks %u",
          (unsigned)w.tripEvents, (unsigned)w.releaseEvents, (unsigned)w.lockEvents);
    (void)runUntilHeld(&w, 5000U);      // trip 4: retries used up
    CHECK(w.lockEvents == 1U && w.prot.state == LOAD_PROT_LOCKED_OUT, "not locked out after the third retry");
    run(&w, 600000U);
    CHECK(w.inhibit && w.releaseEvents == 3U, "a locked out load came back by itself");

    scenario("3b. Locked out load: off then on re-arms it, and the fault is found again");
    ownerSet(&w, false);
    run(&w, 500U);
    CHECK(w.prot.state == LOAD_PROT_OK && w.prot.trips == 0U, "off did not re-arm (state %d)", (int)w.prot.state);
    ownerSet(&w, true);
    t = runUntilHeld(&w, 5000U);
    CHECK(w.inhibit && w.tripEvents == 4U && w.prot.state == LOAD_PROT_COOLDOWN,
          "after re-arming the short was not handled as a first trip again");

    scenario("3c. Off then on between two scans also re-arms it");
    worldInit(&w);
    w.switchFault = true;
    ownerSet(&w, true);
    for (int i = 0; i < 4; i++)
    {
        (void)runUntilHeld(&w, 5000U);
        (void)runUntilReleased(&w, 2000U);
    }
    CHECK(w.prot.state == LOAD_PROT_LOCKED_OUT, "setup: not locked out");
    w.switchFault = false;
    w.loadAmps = 5.0f;
    ownerSet(&w, false);
    ownerSet(&w, true);     // no scan in between
    run(&w, 2000U);
    CHECK(!w.inhibit && w.prot.state == LOAD_PROT_OK && w.prot.trips == 0U, "quick off/on did not re-arm");

    scenario("4. Fault level for four scans then a normal current is not a trip (switch restarted by itself)");
    worldInit(&w);
    w.loadAmps = 5.0f;
    ownerSet(&w, true);
    for (int cycle = 0; cycle < 20; cycle++)
    {
        w.switchFault = true;
        run(&w, (LOAD_TRIP_DEBOUNCE_SCANS - 1U) * SCAN_MS);
        w.switchFault = false;
        run(&w, 2U * SCAN_MS);
    }
    CHECK(w.tripEvents == 0U && !w.inhibit, "tripped on a switch that recovered by itself");
    CHECK(w.prot.heat < 0.2f, "fault readings were counted as current (heat %.3f)", w.prot.heat);

    scenario("5. Over current: trip time follows the model");
    static const struct { float factor; float expectS; } OVERLOAD[] = {
        { 1.1f, 23.98f }, { 1.5f, 6.71f }, { 2.0f, 3.22f }, { 3.0f, 1.30f }, { 3.5f, 0.94f },
    };
    for (unsigned i = 0U; i < sizeof(OVERLOAD) / sizeof(OVERLOAD[0]); i++)
    {
        worldInit(&w);
        w.loadAmps = LIMIT_A * OVERLOAD[i].factor;
        ownerSet(&w, true);
        t = runUntilHeld(&w, 120000U);
        float seconds = (float)t / 1000.0f;
        CHECK(w.inhibit && w.lastEventFault == LOAD_FAULT_OVERCURRENT, "%.1fx: no over current trip",
              (double)OVERLOAD[i].factor);
        CHECK(fabsf(seconds - OVERLOAD[i].expectS) <= (0.05f * OVERLOAD[i].expectS) + 0.2f,
              "%.1fx: tripped after %.2f s, expected about %.2f s", (double)OVERLOAD[i].factor, (double)seconds,
              (double)OVERLOAD[i].expectS);
    }

    scenario("5a. A current at the top of the ADC range is handled as a tripped switch (0.5 s), whatever it really is");
    worldInit(&w);
    w.loadAmps = LIMIT_A * 4.0f;        // 60 A on an HC channel: 3901 counts
    ownerSet(&w, true);
    t = runUntilHeld(&w, 5000U);
    CHECK(w.inhibit && w.lastEventFault == LOAD_FAULT_TRIPPED && t == LOAD_TRIP_DEBOUNCE_SCANS * SCAN_MS,
          "fault %d after %u ms", (int)w.lastEventFault, (unsigned)t);

    scenario("5b. After an over current trip the load stays off until the model has cooled, then it is retried");
    worldInit(&w);
    w.loadAmps = LIMIT_A * 2.0f;
    ownerSet(&w, true);
    (void)runUntilHeld(&w, 60000U);
    t = runUntilReleased(&w, 60000U);
    CHECK(!w.inhibit && t >= 7000U && t <= 9000U, "released after %u ms, expected about 7.9 s", (unsigned)t);
    CHECK(w.prot.heat < LOAD_I2T_RETRY_LEVEL, "released hot (heat %.3f)", w.prot.heat);
    // still overloaded: trips again and again, then locks out
    for (int i = 0; i < 3; i++)
    {
        (void)runUntilHeld(&w, 60000U);
        (void)runUntilReleased(&w, 60000U);
    }
    CHECK(w.lockEvents == 1U && w.prot.state == LOAD_PROT_LOCKED_OUT && w.tripEvents == 3U,
          "trips %u locks %u state %d", (unsigned)w.tripEvents, (unsigned)w.lockEvents, (int)w.prot.state);

    scenario("6. A short inrush does not trip, and a motor start every few seconds does not add up to one");
    worldInit(&w);
    ownerSet(&w, true);
    for (int cycle = 0; cycle < 50; cycle++)
    {
        w.loadAmps = 45.0f;     // three times the limit
        run(&w, 300U);
        w.loadAmps = 10.0f;
        run(&w, 9700U);
    }
    CHECK(w.tripEvents == 0U && !w.inhibit, "tripped on inrush (heat %.3f)", w.prot.heat);

    scenario("7. Trips more than 30 s of healthy running apart never lock a load out");
    worldInit(&w);
    w.loadAmps = 5.0f;
    ownerSet(&w, true);
    for (int cycle = 0; cycle < 10; cycle++)
    {
        w.switchFault = true;
        (void)runUntilHeld(&w, 5000U);
        w.switchFault = false;
        (void)runUntilReleased(&w, 5000U);
        run(&w, (LOAD_TRIP_FORGET_SCANS + 5U) * SCAN_MS);
        CHECK(w.prot.trips == 0U, "cycle %d: trip count %u not forgotten", cycle, (unsigned)w.prot.trips);
    }
    CHECK(w.tripEvents == 10U && w.lockEvents == 0U && !w.inhibit, "trips %u locks %u", (unsigned)w.tripEvents,
          (unsigned)w.lockEvents);

    scenario("7b. Trips less than 30 s apart do add up");
    worldInit(&w);
    w.loadAmps = 5.0f;
    ownerSet(&w, true);
    for (int cycle = 0; cycle < 4; cycle++)
    {
        w.switchFault = true;
        (void)runUntilHeld(&w, 5000U);
        w.switchFault = false;
        (void)runUntilReleased(&w, 5000U);
        run(&w, 20000U);
    }
    CHECK(w.lockEvents == 1U && w.prot.state == LOAD_PROT_LOCKED_OUT, "four trips 20 s apart did not lock out");

    scenario("8. Readings that cannot be trusted switch nothing");
    worldInit(&w);
    w.switchFault = true;
    w.trusted = false;
    ownerSet(&w, true);
    run(&w, 60000U);
    CHECK(w.tripEvents == 0U && !w.inhibit && w.prot.heat == 0.0f, "acted on untrusted readings");
    w.trusted = true;
    t = runUntilHeld(&w, 5000U);
    CHECK(w.inhibit && t == LOAD_TRIP_DEBOUNCE_SCANS * SCAN_MS, "did not resume when trusted again (%u ms)",
          (unsigned)t);

    scenario("8b. Untrusted readings hold the model, they do not cool it");
    worldInit(&w);
    w.loadAmps = 14.0f;
    ownerSet(&w, true);
    run(&w, 120000U);
    float heatBefore = w.prot.heat;
    w.trusted = false;
    run(&w, 60000U);
    CHECK(w.prot.heat == heatBefore, "heat moved from %.3f to %.3f without a reading", heatBefore, w.prot.heat);

    scenario("9. Commanded off during the cool down: re-armed, comes on at once when commanded on");
    worldInit(&w);
    w.switchFault = true;
    ownerSet(&w, true);
    (void)runUntilHeld(&w, 5000U);
    ownerSet(&w, false);
    run(&w, 200U);
    CHECK(w.prot.state == LOAD_PROT_OK && w.prot.trips == 0U && !w.inhibit, "not re-armed");
    w.switchFault = false;
    w.loadAmps = 5.0f;
    ownerSet(&w, true);
    run(&w, 5000U);
    CHECK(driven(&w) && w.tripEvents == 1U, "did not come back cleanly");

    scenario("9b. Tripped in the same instant as it was commanded off: the inhibit is not left behind");
    worldInit(&w);
    w.switchFault = true;
    ownerSet(&w, true);
    run(&w, (LOAD_TRIP_DEBOUNCE_SCANS - 1U) * SCAN_MS);
    step(&w);                   // this scan trips it...
    CHECK(w.inhibit, "setup: no trip");
    w.requested = false;        // ...and the owner's off command landed just before the inhibit was set
    run(&w, 200U);
    CHECK(!w.inhibit && w.prot.state == LOAD_PROT_OK, "inhibit left on a load that is commanded off");

    scenario("9c. Same race on the trip that locks out");
    worldInit(&w);
    w.switchFault = true;
    ownerSet(&w, true);
    for (int i = 0; i < 3; i++)
    {
        (void)runUntilHeld(&w, 5000U);
        (void)runUntilReleased(&w, 5000U);
    }
    (void)runUntilHeld(&w, 5000U);
    CHECK(w.prot.state == LOAD_PROT_LOCKED_OUT, "setup: not locked out");
    w.requested = false;
    run(&w, 200U);
    w.switchFault = false;
    w.loadAmps = 5.0f;
    ownerSet(&w, true);
    run(&w, 1000U);
    CHECK(driven(&w) && w.prot.state == LOAD_PROT_OK, "lockout survived an off command");

    scenario("10. Shed while running: nothing counts, the model cools, protection resumes afterwards");
    worldInit(&w);
    w.loadAmps = 14.0f;
    ownerSet(&w, true);
    run(&w, 60000U);
    w.shed = true;
    w.offRaw = 0.0f;
    run(&w, 60000U);
    CHECK(w.prot.heat < 0.01f && w.tripEvents == 0U, "heat %.3f after 60 s off", w.prot.heat);
    w.shed = false;
    w.switchFault = true;
    t = runUntilHeld(&w, 5000U);
    CHECK(w.inhibit && t == LOAD_TRIP_DEBOUNCE_SCANS * SCAN_MS, "no trip after the shed ended");

    scenario("10b. Released from a trip while shed: stays off, no trips counted, handled normally afterwards");
    worldInit(&w);
    w.switchFault = true;
    ownerSet(&w, true);
    (void)runUntilHeld(&w, 5000U);
    w.shed = true;
    run(&w, 30000U);
    CHECK(!w.inhibit && !driven(&w) && w.tripEvents == 1U, "wrong state while shed");
    w.shed = false;
    (void)runUntilHeld(&w, 5000U);
    CHECK(w.tripEvents == 2U, "fault not found again after the shed");

    scenario("11. Open load is flagged after three scans and cleared when the current is back");
    worldInit(&w);
    w.loadAmps = 0.0f;
    ownerSet(&w, true);
    run(&w, 200U);
    CHECK(!w.prot.openLoad, "flagged too early");
    run(&w, 200U);
    CHECK(w.prot.openLoad && !w.inhibit, "open load not flagged");
    w.loadAmps = 2.0f;
    run(&w, 100U);
    CHECK(!w.prot.openLoad, "open load flag stuck");
    ownerSet(&w, false);
    w.loadAmps = 0.0f;
    run(&w, 1000U);
    CHECK(!w.prot.openLoad, "open load flagged on a load that is off");

    scenario("12. Output held high while off is flagged, and switches nothing");
    worldInit(&w);
    w.offRaw = 3000.0f;
    run(&w, 1000U);
    CHECK(w.prot.offStateHigh && !w.inhibit && w.tripEvents == 0U, "off state high not flagged");
    w.offRaw = 4095.0f;
    run(&w, 5000U);
    CHECK(w.prot.offStateHigh && !w.inhibit && w.tripEvents == 0U, "an off load was tripped");
    w.offRaw = 10.0f;
    run(&w, 100U);
    CHECK(!w.prot.offStateHigh, "off state high flag stuck");

    scenario("13. The millisecond counter wrapping does not shorten or stretch the off time");
    worldInit(&w);
    w.nowMs = 0xFFFFFFFFU - 700U;
    w.switchFault = true;
    ownerSet(&w, true);
    (void)runUntilHeld(&w, 5000U);
    t = runUntilReleased(&w, 20000U);
    CHECK(t >= LOAD_TRIP_OFF_TIME_MS && t <= LOAD_TRIP_OFF_TIME_MS + SCAN_MS, "off time %u ms across the wrap",
          (unsigned)t);

    scenario("14. A reading that is not a number is ignored");
    worldInit(&w);
    w.loadAmps = NAN;
    ownerSet(&w, true);
    run(&w, 10000U);
    CHECK(w.prot.heat == 0.0f && !w.inhibit, "NaN reached the model (heat %f)", w.prot.heat);

    printf("\n%d checks, %d failed\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}
