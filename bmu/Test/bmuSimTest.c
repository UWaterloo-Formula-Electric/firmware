/*
 * The scenarios: what happens to the car, and what the BMU has to do. run.sh builds and runs them, they aren't part of the
 * firmware. Each scenario runs beside the simulation, like a person with a watch who presses buttons and breaks things.
 * finish() and the checks at the end of simCar.c hold for all of them
 */
#define _GNU_SOURCE
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>
#include "FreeRTOS.h"
#include "task.h"
#include "bmu_can.h"
#include "can.h"
#include "controlStateMachine.h"
#include "sim.h"
#include "simCar.h"

static ucontext_t scriptCtx, tickCtx;
static uint32_t wakeMs = 0;
static bool running = false;
static int failures = 0;
static const char *scriptName = "";
static uint32_t scriptSeed = 0;

static void finish(void)
{
    if (checks.closes_after_fatal) {
        printf("  FAIL: a contactor was told to close after a fatal fault, %d times\n", checks.closes_after_fatal);
        failures++;
    }
    if (checks.closes_after_latch) {
        printf("  FAIL: HV came back after the IMD or AMS latch had opened, without a BMU reset\n");
        failures++;
    }
    if (checks.closes_onto_voltage) {
        printf("  FAIL: main contactors closed onto a voltage difference, worst %.0f V\n", checks.worst_close_volts);
        failures++;
    }
    if (checks.cmd_closed_in_hv_disable) {
        printf("  FAIL: a contactor was told to close for %d ms while the state was HV_Disable\n",
               checks.cmd_closed_in_hv_disable);
        failures++;
    }
    if (checks.dcdc_without_hv > 2) {
        printf("  FAIL: DC-DC enabled for %d ms without both main contactors\n", checks.dcdc_without_hv);
        failures++;
    }
    if (checks.max_open_after_fatal_ms > 600) {
        printf("  FAIL: contactors still told to close %u ms after the fatal state\n", checks.max_open_after_fatal_ms);
        failures++;
    }
    if (checks.balancing_loop_open_ms > 2300) {
        printf("  FAIL: cells balanced for %d ms with the shutdown loop open\n", checks.balancing_loop_open_ms);
        failures++;
    }
    printf("%s %s seed %u: %.1f s simulated, state %s, longest watchdog gap %.1f ms, worst opening current %.0f A\n",
           failures ? "FAILED" : "passed", scriptName, scriptSeed, (double)sim_now_us() / 1e6,
           fsm_state_name(fsm_state()), hw_iwdg_max_gap_us / 1000.0, checks.worst_open_amps);
    fflush(stdout);
    _exit(failures ? 1 : 0);
}

void sim_fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("  FAIL at %.3f s in state %s: ", (double)sim_now_us() / 1e6, fsm_state_name(fsm_state()));
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    failures++;
    finish();
}
void sim_assert(const char *file, int line, const char *what)
{
    const char *base = strrchr(file, '/');
    sim_fail("FreeRTOS assert at %s:%d (%s), which hangs the BMU", base ? base + 1 : file, line, what);
}

/* ---- For the scripts ---- */
static void wait_ms(uint32_t ms)
{
    wakeMs = sim_ms() + ms;
    swapcontext(&scriptCtx, &tickCtx);
}
#define WAIT_FOR(cond, ms)                                                                                             \
    ({                                                                                                                 \
        const uint32_t t0_ = sim_ms();                                                                                 \
        while (!(cond) && sim_ms() - t0_ < (ms))                                                                       \
            wait_ms(1);                                                                                                \
        (cond);                                                                                                        \
    })
static bool expect_(bool ok, const char *what, int line)
{
    if (!ok) {
        printf("  FAIL at %.3f s (line %d), state %s: %s\n", (double)sim_now_us() / 1e6, line,
               fsm_state_name(fsm_state()), what);
        failures++;
    } else {
        sim_logf("ok: %s", what);
    }
    return ok;
}
#define EXPECT(cond, what) expect_((cond), (what), __LINE__)
#define NEED(cond, what)                                                                                               \
    do {                                                                                                               \
        if (!expect_((cond), (what), __LINE__))                                                                        \
            finish();                                                                                                  \
    } while (0)

static void hv_button(void)
{
    uint8_t d[8] = {2};
    sim_logf("--- HV button");
    hw_can_rx(&hcan3, true, 0x4011007, 8, d);
}
static void cli(const char *text)
{
    sim_logf("--- CLI: %s", text);
    for (const char *p = text; *p; p++) {
        hw_uart_rx(*p);
        wait_ms(1);
    }
    hw_uart_rx('\n');
    wait_ms(1);
}
static void dtc_from(uint32_t id, uint8_t code, int8_t severity)
{
    uint8_t d[6] = {code, (uint8_t)severity};
    hw_can_rx(&hcan3, true, id, 6, d);
}
static void press_ams_reset(void)
{
    sim_logf("--- AMS reset button");
    car.ams_reset = true;
    wait_ms(300);
    car.ams_reset = false;
}
static void press_imd_reset(void)
{
    sim_logf("--- IMD reset button");
    car.imd_reset = true;
    wait_ms(300);
    car.imd_reset = false;
}
static bool all_open(void) { return !OUT(AIR_POS_CONTROL) && !OUT(AIR_NEG_CONTROL) && !OUT(PCDC_EN_MCU); }
static bool contacts_open(void) { return !car.pos_closed && !car.neg_closed; }
static bool is_green(void) { return OUT(TSSIG_EN); }
static bool red_flashes(void)
{
    int changes = 0;
    bool last = OUT(TSSIR_EN);
    for (int i = 0; i < 1000; i++) {
        wait_ms(1);
        const bool now = OUT(TSSIR_EN);
        changes += now != last;
        last = now;
    }
    return changes >= 5 && changes <= 10; // 2.5 to 5 Hz
}

/* Power up and press the reset buttons, until HV can be switched on */
static void start_car(void)
{
    wait_ms(2000);
    car.imd_ok = true;
    NEED(WAIT_FOR(OUT(AMS_CONTROL), 6000), "the BMU closes the AMS relay");
    wait_ms(200);
    press_ams_reset();
    press_imd_reset();
    NEED(WAIT_FOR(fsm_state() == STATE_HV_Disable, 6000), "the system comes up");
    EXPECT(is_green(), "TSSI is green");
    wait_ms(500);
}
static void hv_on_within(uint32_t ms)
{
    hv_button();
    NEED(WAIT_FOR(fsm_state() == STATE_HV_Enable, ms), "precharge finishes");
    EXPECT(car.pos_closed && car.neg_closed, "both main contactors are closed");
    EXPECT(WAIT_FOR(canlog.last_hv == 1, 100), "the other boards know that HV is on");
    wait_ms(1500);
    EXPECT(OUT(MCU_EN_DC), "the DC-DC is on");
}
static void hv_on(void) { hv_on_within(14000); }
static void expect_fatal(uint32_t withinMs, const char *what)
{
    const uint32_t t0 = sim_ms();
    EXPECT(WAIT_FOR(fsm_state() == STATE_Failure_Fatal, withinMs), what);
    EXPECT(WAIT_FOR(all_open(), 600), "the contactors are told to open");
    printf("  %s: contactors told to open after %u ms\n", what, sim_ms() - t0);
    EXPECT(!OUT(MCU_EN_DC), "the DC-DC is off");
    wait_ms(50);
    EXPECT(canlog.last_hv != 1, "the other boards know that HV is off");
}
static void ams_relay_opened(uint32_t withinMs)
{
    const uint32_t t0 = sim_ms();
    const bool ok = WAIT_FOR(!OUT(AMS_CONTROL), 10000);
    if (!ok || sim_ms() - t0 > withinMs) {
        printf("  FAIL at %.3f s: the AMS relay %s, %u ms after the contactors\n", (double)sim_now_us() / 1e6,
               ok ? "opens late" : "stays closed", sim_ms() - t0);
        failures++;
    }
}
/* Everything is reset and the button pressed again. HV must stay off */
static void expect_stays_off(void)
{
    const int hvOn = canlog.hv_on;
    car.imd_ok = true;
    car.imd_faults = 0;
    car.bots = car.acc = car.bspd = car.hvd = car.tsms = true;
    car.brb_pressed = false;
    wait_ms(500);
    press_ams_reset();
    press_imd_reset();
    wait_ms(1000);
    car.brb_pressed = true;
    wait_ms(500);
    car.brb_pressed = false;
    wait_ms(500);
    hv_button();
    wait_ms(3000);
    hv_button();
    wait_ms(12000);
    EXPECT(all_open() && canlog.hv_on == hvOn, "HV stays off, whatever is pressed, until the BMU resets");
    EXPECT(fsm_state() == STATE_Failure_Fatal, "the state stays fatal");
}

/* ------------------------------------------------------- The tests ------------------------------------------------------- */
static void t_normal(void)
{
    start_car();
    hv_on();
    car.inverter_amps = 60;
    wait_ms(3000);
    EXPECT(fsm_state() == STATE_HV_Enable, "HV stays on under load");
    hv_button();
    EXPECT(WAIT_FOR(fsm_state() == STATE_HV_Disable, 32000), "HV is off and the bus is discharged");
    EXPECT(all_open() && car.bus_volts < 5, "the bus is empty");
    EXPECT(checks.opens_under_load == 0, "the contactors didn't open under load");
    EXPECT(WAIT_FOR(canlog.last_hv == 0, 100), "the other boards know that HV is off");
    wait_ms(1000);
    car.inverter_amps = 0;
    hv_on();
    wait_ms(20000);
    EXPECT(fsm_state() == STATE_HV_Enable, "HV stays on the second time");
    EXPECT(canlog.dtc_count[24] == 0 && canlog.dtc_count[70] == 0 && canlog.dtc_count[33] == 0,
           "no fatal DTC was sent");
}
/* The IMD drops its OK output while driving, then recovers, and somebody resets the latch */
static void t_imd_trip(void)
{
    start_car();
    hv_on();
    sim_logf("--- IMD drops its OK output");
    car.imd_ok = false;
    car.imd_faults = 1 << 4;
    expect_fatal(400, "an IMD fault is fatal");
    EXPECT(!is_green() && red_flashes(), "TSSI flashes red at 2.5 to 5 Hz");
    EXPECT(canlog.dtc_count[33] > 0, "the IMD DTC was sent");
    expect_stays_off();
    EXPECT(!is_green() && red_flashes(), "TSSI still flashes red");
}
/* Only a short drop of the OK output, enough for the latch relay */
static void t_imd_blip(void)
{
    start_car();
    hv_on();
    sim_logf("--- IMD OK low for 6 ms");
    car.imd_ok = false;
    wait_ms(6);
    car.imd_ok = true;
    WAIT_FOR(fsm_state() != STATE_HV_Enable, 1000);
    wait_ms(1000);
    EXPECT(contacts_open(), "the main contactors are open");
    const int hvOn = canlog.hv_on;
    press_imd_reset();
    wait_ms(15000);
    EXPECT(canlog.hv_on == hvOn && all_open(), "resetting the IMD latch doesn't switch HV back on by itself");
}
/* The IMD trips while the cockpit BRB is pressed. The loop is open there already, only the IMD's OK pin shows it */
static void t_imd_during_brb(void)
{
    start_car();
    hv_on();
    car.brb_pressed = true;
    NEED(WAIT_FOR(contacts_open(), 700), "the button opens the contactors");
    wait_ms(20 + sim_rand() % 5000);
    sim_logf("--- IMD OK low");
    car.imd_ok = false;
    wait_ms(5 + sim_rand() % 200);
    car.imd_ok = true;
    wait_ms(sim_rand() % 2000);
    car.brb_pressed = false;
    wait_ms(1000);
    const int hvOn = canlog.hv_on;
    press_imd_reset();
    wait_ms(15000);
    EXPECT(canlog.hv_on == hvOn && all_open(), "resetting the IMD latch doesn't switch HV back on by itself");
    EXPECT(fsm_state() == STATE_Failure_Fatal, "an IMD fault is fatal");
}
static void t_brb(void)
{
    start_car();
    hv_on();
    sim_logf("--- cockpit BRB pressed");
    car.brb_pressed = true;
    EXPECT(WAIT_FOR(all_open(), 700), "the contactors are told to open");
    EXPECT(!OUT(MCU_EN_DC), "the DC-DC is off");
    wait_ms(2000);
    EXPECT(fsm_state() == STATE_Failure_CBRB_Enabled && canlog.last_hv == 0, "waits for the button");
    EXPECT(is_green(), "the button isn't an AMS or IMD fault");
    sim_logf("--- cockpit BRB released");
    car.brb_pressed = false;
    EXPECT(WAIT_FOR(fsm_state() == STATE_HV_Enable, 45000), "HV comes back after the release, as before");
    car.brb_pressed = true;
    wait_ms(300);
    car.brb_pressed = false;
    wait_ms(300); // Quickly in and out
    EXPECT(WAIT_FOR(fsm_state() == STATE_HV_Enable && car.pos_closed, 45000), "and after a quick press");
    EXPECT(checks.opens_under_load == 0, "no load in this test");
}
/* The HV disconnect is pulled at full current: the loop cuts the contactors at once */
static void t_hvd(void)
{
    start_car();
    hv_on();
    sim_logf("--- HVD pulled");
    car.hvd = false;
    expect_fatal(100, "an open HVD is fatal");
    EXPECT(is_green(), "TSSI only shows AMS and IMD faults");
    expect_stays_off();
}
static void t_tsms(void)
{
    start_car();
    hv_on();
    sim_logf("--- TSMS off");
    car.tsms = false;
    expect_fatal(100, "TSMS off is fatal, as before");
    expect_stays_off();
}
static void t_loop_dip(void)
{
    start_car();
    hv_on();
    sim_logf("--- loop breaks for 8 ms");
    car.bspd = false;
    wait_ms(8);
    car.bspd = true;
    wait_ms(3000);
    EXPECT(fsm_state() == STATE_HV_Enable, "a break of 8 ms is ignored");
    car.bspd = false;
    wait_ms(60);
    car.bspd = true;
    expect_fatal(100, "a break of 60 ms is fatal");
}
/* A break of any length up to 60 ms at full current: the contactors either stay closed, or open for good */
static void t_loop_dip_length(void)
{
    start_car();
    hv_on();
    car.inverter_amps = 100;
    wait_ms(1000 + sim_rand() % 50);
    const uint32_t ms = 1 + scriptSeed % 60;
    car.hvd = false;
    wait_ms(ms);
    car.hvd = true;
    wait_ms(3000);
    if (ms < 10) {
        EXPECT(fsm_state() == STATE_HV_Enable, "a short break is ignored");
    }
    if (ms > 11) {
        EXPECT(fsm_state() == STATE_Failure_Fatal, "a longer one is fatal");
    }
    EXPECT(fsm_state() == STATE_HV_Enable ? !contacts_open() : contacts_open(), "the contactors match the state");
}
/* The driver presses the cockpit button during precharge */
/* The 12 V sags every time a contactor closes. Every sense pin reads low, but the contactors stay closed */
static void t_inrush_dip(void)
{
    car.inrush_dip_ms = 20 + (int)(sim_rand() % 111);
    start_car();
    hv_on();
    wait_ms(2000);
    hv_button();
    EXPECT(WAIT_FOR(fsm_state() == STATE_HV_Disable, 32000), "HV goes off");
    wait_ms(500);
    hv_on();
    EXPECT(canlog.dtc_count[24] == 0 && canlog.dtc_count[31] == 0, "no fault");
}
/* The loop really breaks around the time that the last contactor closes, and the main contactors lose their power */
static void t_break_after_switch(void)
{
    car.contact_open_ms = 10 + (int)(sim_rand() % 35);
    start_car();
    hv_button();
    NEED(WAIT_FOR(OUT(AIR_POS_CONTROL), 14000), "the positive contactor closes");
    wait_ms(sim_rand() % 400);
    const uint32_t ms = 1 + sim_rand() % 200;
    sim_logf("--- loop breaks for %u ms", ms);
    car.hvd = false;
    wait_ms(ms);
    car.hvd = true;
    wait_ms(4000);
    if (ms < 10) {
        EXPECT(fsm_state() == STATE_HV_Enable, "a short break is ignored");
    }
    if (ms > 11) {
        EXPECT(fsm_state() == STATE_Failure_Fatal && contacts_open(), "a longer one is fatal");
    }
}
/* A loose connector */
static void t_loop_chatter(void)
{
    car.contact_open_ms = 10 + (int)(sim_rand() % 35);
    start_car();
    hv_on();
    for (int i = 0; i < 20; i++) {
        car.hvd = false;
        wait_ms(2);
        car.hvd = true;
        wait_ms(60 + sim_rand() % 100);
    }
    EXPECT(fsm_state() == STATE_HV_Enable && !contacts_open(), "a short break now and then is ignored");
    sim_logf("--- loop chatters");
    const uint32_t t0 = sim_ms();
    while (sim_ms() - t0 < 300) {
        car.hvd = false;
        wait_ms(5 + sim_rand() % 4);
        car.hvd = true;
        wait_ms(1 + sim_rand() % 4);
    }
    EXPECT(fsm_state() == STATE_Failure_Fatal && contacts_open(), "many of them in a row are fatal");
    wait_ms(1000);
}
static void t_brb_in_precharge(void)
{
    start_car();
    hv_button();
    wait_ms(sim_rand() % 8500);
    car.brb_pressed = true;
    EXPECT(WAIT_FOR(all_open(), 300), "the contactors are told to open");
    wait_ms(sim_rand() % 5000);
    EXPECT(contacts_open(), "and they are open");
    car.brb_pressed = false;
    EXPECT(WAIT_FOR(fsm_state() == STATE_HV_Enable && car.pos_closed && car.neg_closed, 45000),
           "HV comes back after the release");
}
/* The BMU keeps the AMS latch in, but its supply dips */
static void t_ams_latch_drop(void)
{
    start_car();
    hv_on();
    sim_logf("--- AMS latch drops out by itself");
    car.latch_drops_with_loop = 1;
    car.hvd = false;
    wait_ms(1);
    car.hvd = true; // 1 ms is enough for the relay
    expect_fatal(400, "the AMS latch opening is fatal");
    expect_stays_off();
}
static void t_cell_overvoltage(void)
{
    start_car();
    hv_on();
    sim_logf("--- cell 77 at 4.3 V");
    ams_cell_v[77] = 4.30f;
    expect_fatal(3000, "an overvoltage cell is fatal");
    ams_relay_opened(100);
    EXPECT(!is_green() && red_flashes(), "TSSI flashes red");
    EXPECT(canlog.dtc_count[70] > 0, "the AMS DTC was sent");
    ams_cell_v[77] = 3.9f;
    expect_stays_off();
}
static void t_cell_undervoltage(void)
{
    start_car();
    hv_on();
    ams_cell_v[3] = 2.3f;
    expect_fatal(8000, "an undervoltage cell is fatal");
    ams_relay_opened(6000); // The IR compensated voltage is filtered, so it takes a while to get below the limit
}
static void t_hot_cell(void)
{
    start_car();
    hv_on();
    ams_temp_c[100] = 75;
    expect_fatal(5000, "a hot cell is fatal");
    ams_relay_opened(100);
}
static void t_thermistor_short(void)
{
    start_car();
    hv_on();
    ams_temp_c[42] = -16.99f; // Reads about 0 V
    expect_fatal(5000, "a shorted thermistor is fatal");
    ams_relay_opened(100);
}
static void t_ams_dies(void)
{
    start_car();
    hv_on();
    sim_logf("--- the AMS boards stop answering");
    ams_powered = false;
    expect_fatal(3000, "no answer from the AMS is fatal");
    ams_relay_opened(100);
    ams_powered = true;
    expect_stays_off();
}
/* The AMS boards never answer from power up. Nothing may turn HV on, and the relay stays open */
static void t_ams_never(void)
{
    ams_powered = false;
    wait_ms(2000);
    car.imd_ok = true;
    for (int i = 0; i < 20; i++) {
        wait_ms(1000);
        if (OUT(AMS_CONTROL)) {
            EXPECT(false, "the AMS relay stays open");
            break;
        }
        if (i == 6) {
            press_ams_reset();
        }
    }
    EXPECT(fsm_state() == STATE_Failure_Fatal, "the state is fatal");
    EXPECT(!is_green() && red_flashes(), "TSSI flashes red");
    hv_button();
    wait_ms(10000);
    EXPECT(all_open(), "HV stays off");
}
/* The AMS boards power up a second after the BMU */
static void t_ams_late(void)
{
    ams_powered = false;
    wait_ms(1200);
    ams_powered = true;
    start_car();
    hv_on();
}
static void t_broken_link(void)
{
    start_car();
    hv_on();
    sim_logf("--- isoSPI link between chip 3 and 4 breaks");
    ams_link_broken[4] = true;
    wait_ms(8000);
    EXPECT(fsm_state() == STATE_HV_Enable, "one broken link isn't a fault");
    EXPECT(canlog.dtc_count[98] > 0, "it sends the warning");
    ams_link_broken[8] = true;
    expect_fatal(3000, "two broken links are fatal");
}
static void t_ams_noise(void)
{
    start_car();
    hv_on();
    ams_noise_one_in = 400;
    wait_ms(60000);
    EXPECT(fsm_state() == STATE_HV_Enable, "bit errors now and then are ridden through");
}
static void t_chip_reset(void)
{
    start_car();
    hv_on();
    ams_reset_chip(4, false);
    wait_ms(3000);
    EXPECT(fsm_state() == STATE_HV_Enable && canlog.dtc_count[73] > 0,
           "a chip that reset is set up again, with a warning");
}
/* A fault before the system is up */
static void t_fault_at_boot(void)
{
    wait_ms(2000);
    car.imd_ok = true;
    WAIT_FOR(OUT(AMS_CONTROL), 6000);
    dtc_from(0xff03, 22, 1); // Fatal from the PDU
    wait_ms(500);
    press_ams_reset();
    press_imd_reset();
    wait_ms(3000);
    hv_button();
    wait_ms(14000);
    EXPECT(fsm_state() == STATE_Failure_Fatal && all_open(), "a fatal DTC during the start keeps HV off");
}
static void t_dtc_in_drive(void)
{
    start_car();
    hv_on();
    dtc_from(0xff02, 23, 1);
    expect_fatal(100, "a fatal DTC of another board takes HV down");
    expect_stays_off();
}
static void t_dtc_in_precharge(void)
{
    start_car();
    hv_button();
    wait_ms(2000 + sim_rand() % 6000);
    dtc_from(0xff02, 23, 1);
    expect_fatal(100, "a fatal DTC during precharge");
    expect_stays_off();
}
static void t_heartbeat_lost(void)
{
    start_car();
    hv_on();
    car.vcu_alive = false;
    expect_fatal(16500, "a silent VCU is fatal");
}
/* HV button at a bad moment: any time in and around precharge */
static void t_button_spam(void)
{
    start_car();
    for (int i = 0; i < 25; i++) {
        hv_button();
        wait_ms(1 + sim_rand() % (sim_rand() % 3 ? 9500 : 60));
    }
    wait_ms(32000);
    const uint32_t s = fsm_state();
    EXPECT(s == STATE_HV_Disable || s == STATE_HV_Enable, "it ends up either on or off");
    EXPECT(s == STATE_HV_Disable ? all_open() : (car.pos_closed && car.neg_closed), "and the contactors match that");
}
/* Aim for the moment when precharge finishes */
static void t_button_at_finish(void)
{
    start_car();
    hv_button();
    WAIT_FOR(OUT(AIR_POS_CONTROL), 14000);
    const uint32_t extra = scriptSeed % 60;
    wait_ms(extra);
    hv_button();
    wait_ms(500);
    WAIT_FOR(fsm_state() == STATE_HV_Disable, 32000);
    wait_ms(1000);
    const uint32_t s = fsm_state();
    EXPECT(s == STATE_HV_Disable && all_open(), "HV is off, with the contactors open");
    hv_on_within(45000); // The bus may still be discharging
}
static void t_ivt_dies(void)
{
    start_car();
    hv_on();
    car.ivt_on = false;
    wait_ms(5000);
    hv_button();
    EXPECT(WAIT_FOR(all_open(), 700), "the contactors open without the IVT too");
    wait_ms(35000);
    EXPECT(all_open(), "and stay open");
}
static void t_ivt_never(void)
{
    car.ivt_on = false;
    start_car();
    hv_button();
    wait_ms(20000);
    EXPECT(fsm_state() == STATE_Failure_Fatal && all_open(), "precharge fails without the IVT");
}
/* The driver steps on the throttle right after the warning, before the VCU has acted on it */
static void t_throttle_step(void)
{
    start_car();
    hv_on();
    car.inverter_amps = 0;
    car.inverter_stop_ms = 4;
    wait_ms(scriptSeed % 10);
    const int before = canlog.dtc_count[7];
    hv_button();
    WAIT_FOR(canlog.dtc_count[7] != before, 100);
    car.inverter_amps = 120; // Now, while the last reading still says 0 A
    wait_ms(500);
    EXPECT(checks.opens_under_load == 0, "the contactors open after the current has stopped");
}
static void t_regen_stop(void)
{
    start_car();
    hv_on();
    car.inverter_amps = -40; // Regen
    wait_ms(1000);
    hv_button();
    wait_ms(1000);
    EXPECT(checks.opens_under_load == 0, "the contactors open after regen has stopped");
}
static void t_inverter_ignores(void)
{
    start_car();
    hv_on();
    car.inverter_obeys = false;
    car.inverter_amps = 30;
    wait_ms(500);
    hv_button();
    EXPECT(WAIT_FOR(all_open(), 200), "the contactors open even if the current doesn't stop");
}
static void t_precharge_stuck(void)
{
    car.pre_stuck_open = true;
    start_car();
    hv_button();
    expect_fatal(16000, "a precharge relay that doesn't close is fatal");
    EXPECT(!car.pos_closed, "the positive contactor never closed");
}
static void t_neg_stuck(void)
{
    car.neg_stuck_open = true;
    start_car();
    hv_button();
    expect_fatal(16000, "a negative contactor that doesn't close is fatal");
}
static void t_coil_dead(void)
{
    car.pos_coil_dead = true;
    start_car();
    hv_button();
    expect_fatal(16000, "a coil without current is fatal");
}
/* Its coil keeps the pull-in current, and would get very hot */
static void t_economizer_dead(void)
{
    car.lev200 = false;
    car.pos_economizer_dead = true;
    start_car();
    hv_button();
    expect_fatal(16000, "an AEV250 without its economizer is fatal");
}
/* The transistor of the positive contactor fails short while HV is on, so it can't open it any more */
static void t_driver_shorted(void)
{
    start_car();
    hv_on();
    car.pos_driver_shorted = true;
    hv_button();
    expect_fatal(32000, "a coil that stays on is fatal");
    EXPECT(!OUT(AMS_CONTROL) && !car.pos_closed, "the AMS relay cuts its power");
}
/* However fast the economizer of an AEV250 switches */
static void t_coil_current(void)
{
    start_car();
    hv_on();
    wait_ms(1000);
    const float average = car.lev200 ? car.lv_volts / 11.0f : 0.01f + 0.66f * 0.66f * 3.2f / car.lv_volts;
    float low = 9.0f, high = 0.0f;
    for (int i = 0; i < 200; i++) {
        wait_ms(50);
        low = fminf(low, fminf(posContCurrent, negContCurrent));
        high = fmaxf(high, fmaxf(posContCurrent, negContCurrent));
    }
    sim_logf("coil currents %.3f to %.3f A, really %.3f A, pulses at %.2f kHz", low, high, average, car.pulse_khz);
    EXPECT(low > 0.5f * average && high < 2.0f * average, "the coil currents are about right");
    EXPECT(fsm_state() == STATE_HV_Enable, "HV stays on");
    for (int code = 102; code <= 109; code++) {
        EXPECT(canlog.dtc_count[code] == 0, "no coil warning");
    }
}
/* The other type of main contactor than the firmware is set for */
static void t_other_contactor(void)
{
    car.lev200 = !car.lev200;
    start_car();
    hv_on();
    wait_ms(5000);
    EXPECT(fsm_state() == STATE_HV_Enable && !contacts_open(), "HV works");
    const int first = car.lev200 ? 104 : 102;
    EXPECT(canlog.dtc_count[first] > 0 && canlog.dtc_count[first + 1] > 0, "with a warning for both coils");
    hv_button();
    EXPECT(WAIT_FOR(fsm_state() == STATE_HV_Disable, 32000), "HV goes off");
}
static void t_discharge_open(void)
{
    start_car();
    hv_on();
    car.discharge_open = true;
    hv_button();
    EXPECT(WAIT_FOR(all_open(), 700), "the contactors open");
    EXPECT(WAIT_FOR(fsm_state() == STATE_Failure_Fatal, 40000), "a bus that doesn't discharge is reported");
    wait_ms(50);
    EXPECT(canlog.dtc_count[32] > 0, "with its DTC");
}
static void t_low_glv(void)
{
    start_car();
    car.lv_volts = 9.8f;
    wait_ms(1000);
    hv_button();
    wait_ms(3000);
    EXPECT(fsm_state() == STATE_HV_Disable && all_open(), "no precharge with GLV at 9.8 V, and no fault");
    car.lv_volts = 13.0f;
    wait_ms(1000);
    hv_on();
}
/* The watchdog reset the BMU while HV was on. The other parts of the car are still on */
static void t_watchdog_reset(void)
{
    car.imd_ok = true;
    wait_ms(4000);
    EXPECT(fsm_state() == STATE_Failure_Fatal, "starts in the fatal state after a watchdog reset");
    EXPECT(!OUT(AMS_CONTROL), "the AMS relay stays open");
    EXPECT(!is_green() && red_flashes(), "TSSI flashes red");
    EXPECT(canlog.dtc_count[35] >= 2 && canlog.last_hv == 0, "it keeps telling the other boards");
    expect_stays_off();
}
static void t_balance_stop(void)
{
    ams_cell_v[5] = 4.05f;
    ams_cell_v[90] = 4.02f;
    start_car();
    cli("balanceCell start");
    cli("startBalance");
    wait_ms(1);
    if (fsm_state() != STATE_Balancing) {
        uint32_t e = EV_Balance_Start;
        xQueueSendFromISR(fsmHandle.eventQueue, &e, NULL);
    }
    NEED(WAIT_FOR(fsm_state() == STATE_Balancing, 1000), "balancing starts");
    EXPECT(WAIT_FOR(ams_cells_balancing() > 0, 8000), "cells are being balanced");
    wait_ms(5000);
    {
        uint32_t e = EV_Balance_Stop;
        xQueueSendFromISR(fsmHandle.eventQueue, &e, NULL);
    }
    EXPECT(WAIT_FOR(fsm_state() == STATE_HV_Disable, 8000), "stopping it goes back to HV_Disable");
    wait_ms(500);
    EXPECT(ams_cells_balancing() == 0, "no cell is balanced anymore");
    hv_on();
}
static void t_balance_loop_opens(void)
{
    ams_cell_v[5] = 4.05f;
    ams_cell_v[90] = 4.02f;
    start_car();
    {
        uint32_t e = EV_Balance_Start;
        xQueueSendFromISR(fsmHandle.eventQueue, &e, NULL);
    }
    NEED(WAIT_FOR(ams_cells_balancing() > 0, 8000), "cells are being balanced");
    wait_ms(1000);
    car.hvd = false;
    expect_fatal(100, "an open HVD is fatal");
    wait_ms(6000);
    EXPECT(ams_cells_balancing() == 0, "balancing stops with the loop open");
}
static void t_can_dead(void)
{
    // A bare BMU on the bench: no other board acknowledges anything, heartbeats off
    hw_can_dead = true;
    car.vcu_alive = car.pdu_alive = false;
    car.ivt_on = false;
    car.imd_can = false;
    wait_ms(3000);
    cli("heartbeat off");
    car.imd_ok = true;
    wait_ms(40000);
    EXPECT(true, "no watchdog trouble with a dead CAN bus");
}
static void t_can_back(void)
{
    start_car();
    hv_on();
    hw_can_dead = true;
    wait_ms(3000);
    hw_can_dead = false;
    wait_ms(200);
    const uint32_t frames = canlog.frames;
    wait_ms(1000);
    EXPECT(canlog.frames > frames + 50, "CAN messages go out again once the bus is back");
    EXPECT(fsm_state() == STATE_HV_Enable, "without a fault");
}
/* Anything at any time, with only the rules in finish() to follow */
static void t_random(void)
{
    car.contact_open_ms = 10 + (int)(sim_rand() % 35);
    car.inrush_dip_ms = (sim_rand() % 3 == 0) ? (int)(sim_rand() % 130) : 0;
    if (sim_rand() % 4 == 0) {
        car.lev200 = !car.lev200;
    }
    start_car();
    const int n = 12 + (int)(sim_rand() % 20);
    for (int i = 0; i < n; i++) {
        switch (sim_rand() % 14) {
            case 0:
            case 1:
            case 2:
            case 3: hv_button(); break;
            case 4:
                car.brb_pressed = !car.brb_pressed;
                sim_logf("--- BRB %d", car.brb_pressed);
                break;
            case 5:
                sim_logf("--- loop dip");
                for (int dips = 1 + (int)(sim_rand() % 4); dips > 0; dips--) {
                    car.bspd = false;
                    wait_ms(1 + sim_rand() % 30);
                    car.bspd = true;
                    wait_ms(1 + sim_rand() % 20);
                }
                break;
            case 6:
                sim_logf("--- IMD blip");
                car.imd_ok = false;
                wait_ms(1 + sim_rand() % 12);
                car.imd_ok = true;
                break;
            case 7:
                wait_ms(250); // Nobody gets to the button sooner than that after a latch opens
                press_imd_reset();
                break;
            case 8:
                wait_ms(250);
                press_ams_reset();
                break;
            case 9: car.inverter_amps = (float)(sim_rand() % 200) - 50; break;
            case 10:
                if (sim_rand() % 4 == 0) {
                    sim_logf("--- fatal DTC");
                    dtc_from(0xff02, 23, 1);
                }
                break;
            case 11: ams_noise_one_in = (sim_rand() % 2) ? 300 : 0; break;
            case 12: ams_reset_chip((int)(sim_rand() % 10), sim_rand() % 2); break;
            case 13: car.lv_volts = 9.0f + (float)(sim_rand() % 50) / 10.0f; break;
        }
        wait_ms(1 + sim_rand() % (sim_rand() % 2 ? 12000 : 200));
    }
    wait_ms(33000);
    const uint32_t s = fsm_state();
    if (s != STATE_HV_Enable && s != STATE_Precharge && s != STATE_Discharge && s != STATE_Failure_CBRB_Enabled) {
        EXPECT(all_open(), "the contactors are open");
    }
    if (s == STATE_HV_Enable) {
        EXPECT(OUT(AIR_POS_CONTROL) && OUT(AIR_NEG_CONTROL), "the contactors are closed");
    }
}

/* ----------------------------------------- The isoSPI ring, link by link ----------------------------------------- */
/* Each seed is another link, and for a loose one also another speed: run.sh -n 55 ring_loose does them all */
extern int chain_get_break(void);
extern void chain_format_status(char *buf, size_t len);
#define RING_LINKS (AMS_DEVICES + 1)

static void send_event(uint32_t event) { xQueueSendFromISR(fsmHandle.eventQueue, &event, NULL); }

/* Gives every cell and thermistor a new value, so that an old one or one of another chip shows, and checks that the BMU
 * has them all after a while, and that every chip has the right settings */
static void ring_check(const char *when)
{
    static int step = 0;
    step++;
    for (int i = 0; i < AMS_CELLS; i++) {
        ams_cell_v[i] = 3.90f + 0.0004f * (float)((i * 37 + step * 53) % AMS_CELLS);
        ams_temp_c[i] = 24.0f + 0.09f * (float)((i * 53 + step * 31) % AMS_CELLS);
    }
    wait_ms(7000); // Two sweeps of the thermistors
    int wrongCells = 0, wrongTemps = 0;
    for (int i = 0; i < AMS_CELLS; i++) {
        wrongCells += fabsf(VoltageCell[i] - ams_cell_v[i]) > 0.0002f;
        wrongTemps += fabsf(TempChannel[i] - ams_temp_c[i]) > 0.05f;
    }
    char ring[128];
    chain_format_status(ring, sizeof(ring));
    sim_logf("%s: ring %s", when, ring);
    if (wrongCells || wrongTemps || ams_wrong_config() || ams_both_cs_low) {
        printf("  FAIL %s: %d wrong cell voltages, %d wrong temperatures, %d chips with wrong settings, both chip "
               "selects low %u times. Ring: %s\n", when, wrongCells, wrongTemps, ams_wrong_config(), ams_both_cs_low,
               ring);
        failures++;
    }
}
static void ring_check_warning(int link)
{
    EXPECT(canlog.dtc_count[98] > 0 && canlog.dtc_last_data[98] == (uint32_t)link, "the warning names the right link");
    EXPECT(chain_get_break() == link, "so does the status command");
}
static void ring_check_clean(void)
{
    EXPECT(ams_direction_conflicts == 0, "nothing is sent into a port that is set up for the other direction");
}
/* A link that makes contact and loses it again all the time */
static void ring_wiggle(int link, int longestMs, uint32_t forMs)
{
    for (const uint32_t t0 = sim_ms(); sim_ms() - t0 < forMs && fsm_state() != STATE_Failure_Fatal;) {
        ams_link_broken[link] = !ams_link_broken[link];
        wait_ms(1 + sim_rand() % (uint32_t)longestMs);
    }
}
static int ring_longest_ms(void)
{
    static const int longest[] = {3, 20, 100, 400, 2500};
    return longest[(scriptSeed / RING_LINKS) % 5];
}

static void t_ring_break(void)
{
    const int link = (int)(scriptSeed % RING_LINKS);
    start_car();
    hv_on();
    car.inverter_amps = 30;
    ring_check("whole");
    EXPECT(canlog.dtc_count[98] == 0, "no warning while the ring is whole");
    wait_ms(sim_rand() % 400);
    sim_logf("--- isoSPI link %d breaks", link);
    ams_link_broken[link] = true;
    wait_ms(link == AMS_DEVICES ? 11000 : 1000); // The return link only gets checked every 10 s
    ring_check_warning(link);
    ring_check("with a broken link");
    wait_ms(20000);
    ams_link_broken[link] = false;
    ring_check("with the link back");
    EXPECT(fsm_state() == STATE_HV_Enable, "HV stays on");
    ring_check_clean();
}
static void t_ring_broken_at_boot(void)
{
    const int link = (int)(scriptSeed % RING_LINKS);
    ams_link_broken[link] = true;
    start_car();
    hv_on();
    ring_check_warning(link);
    ring_check("broken from the start");
    EXPECT(fsm_state() == STATE_HV_Enable, "HV stays on");
    ring_check_clean();
}
/* Seeds 0 to 54 are all the pairs, 55 to 109 the same in the other order */
static void t_ring_two_breaks(void)
{
    int a = 0, b = 1;
    for (uint32_t i = 0; i < scriptSeed % 55; i++) {
        if (++b == RING_LINKS) {
            b = ++a + 1;
        }
    }
    const bool swap = (scriptSeed / 55) % 2;
    start_car();
    hv_on();
    ams_link_broken[swap ? b : a] = true;
    wait_ms(3000 + sim_rand() % 300);
    EXPECT(fsm_state() == STATE_HV_Enable, "one broken link isn't a fault");
    ams_link_broken[swap ? a : b] = true;
    expect_fatal(1100, "two broken links are fatal");
}
static void t_ring_dead_chip(void)
{
    start_car();
    hv_on();
    wait_ms(sim_rand() % 400);
    ams_dead[scriptSeed % AMS_DEVICES] = true;
    expect_fatal(1100, "a dead chip is fatal");
}
/* The BMU resets while it read the ring from both ends, and the link is repaired or not */
static void t_ring_bmu_reset(void)
{
    const int link = 1 + (int)(scriptSeed % (AMS_DEVICES - 1));
    const bool stillBroken = (scriptSeed / (AMS_DEVICES - 1)) % 2;
    ams_preset_split(link);
    ams_link_broken[link] = stillBroken;
    start_car();
    hv_on();
    ring_check("after the reset");
    EXPECT((chain_get_break() == link) == stillBroken, "the status command is right");
    EXPECT(ams_comm_bk_set() == (stillBroken ? 2 : 0), "the right chips stop passing traffic on");
    ring_check_clean();
}
static void t_ring_loose(void)
{
    const int link = (int)(scriptSeed % RING_LINKS);
    start_car();
    hv_on();
    ring_wiggle(link, ring_longest_ms(), 30000);
    EXPECT(fsm_state() == STATE_HV_Enable, "a loose link isn't a fault");
    if (link != AMS_DEVICES) { // The return link isn't in use, and may work each time it gets checked
        ring_check_warning(link);
    }
    ams_link_broken[link] = scriptSeed % 2;
    ring_check("with a loose link");
}
/* A link that loses 0.2, 1, 5 or 30 % of the messages */
static void t_ring_lossy(void)
{
    const int link = (int)(scriptSeed % RING_LINKS);
    static const int lossy[] = {200, 1000, 5000, 30000};
    start_car();
    hv_on();
    ams_link_lossy[link] = lossy[(scriptSeed / RING_LINKS) % 4];
    wait_ms(40000);
    EXPECT(fsm_state() == STATE_HV_Enable, "a lossy link isn't a fault");
    ring_check("with a lossy link");
}
static void t_ring_loose_at_boot(void)
{
    const int link = (int)(scriptSeed % RING_LINKS);
    ring_wiggle(link, ring_longest_ms(), 2000);
    car.imd_ok = true;
    ring_wiggle(link, ring_longest_ms(), 2000);
    EXPECT(OUT(AMS_CONTROL), "the BMU closes the AMS relay");
    press_ams_reset();
    press_imd_reset();
    ring_wiggle(link, ring_longest_ms(), 6000);
    EXPECT(fsm_state() == STATE_HV_Disable, "the system comes up");
    ams_link_broken[link] = scriptSeed % 2;
    ring_check("after starting with a loose link");
}
/* While cells are balanced: every chip has to get the message to stop */
static void t_ring_loose_balance(void)
{
    const int link = (int)(scriptSeed % RING_LINKS);
    start_car();
    ams_cell_v[5] = 4.05f;
    ams_cell_v[135] = 4.02f;
    wait_ms(2000);
    send_event(EV_Balance_Start);
    NEED(WAIT_FOR(ams_cells_balancing() > 0, 8000), "cells are being balanced");
    ring_wiggle(link, ring_longest_ms(), 20000);
    EXPECT(fsm_state() == STATE_Balancing, "balancing goes on");
    send_event(EV_Balance_Stop);
    ring_wiggle(link, ring_longest_ms(), 10000);
    EXPECT(fsm_state() == STATE_HV_Disable, "stopping it goes back to HV_Disable");
    EXPECT(ams_cells_balancing() == 0, "no cell is balanced anymore, on either side of the loose link");
    ring_check("after balancing");
}
/* A link lets go for a moment, now and then */
static void t_ring_glitches(void)
{
    const int link = (int)(scriptSeed % RING_LINKS);
    start_car();
    hv_on();
    for (int i = 0; i < 6; i++) {
        wait_ms(2000 + sim_rand() % 20000);
        ams_link_broken[link] = true;
        wait_ms(1 + sim_rand() % 80);
        ams_link_broken[link] = false;
    }
    EXPECT(fsm_state() == STATE_HV_Enable, "short interruptions aren't a fault");
    ring_check("after them");
}
static void t_ring_loose_and_broken(void)
{
    const int loose = (int)(scriptSeed % RING_LINKS);
    const int broken = (loose + 1 + (int)(scriptSeed / RING_LINKS) % AMS_DEVICES) % RING_LINKS;
    start_car();
    hv_on();
    ams_link_lossy[loose] = 5000;
    wait_ms(10000);
    EXPECT(fsm_state() == STATE_HV_Enable, "one loose link isn't a fault");
    ams_link_lossy[loose] = 30000;
    ams_link_broken[broken] = true;
    EXPECT(WAIT_FOR(fsm_state() == STATE_Failure_Fatal, 10000), "a loose link and a broken one are fatal");
}
/* Every link loses a message now and then, 1 or 2 a second in total. That's noise, not a loose link */
static void t_ring_noise(void)
{
    start_car();
    hv_on();
    for (int link = 0; link < RING_LINKS; link++) {
        ams_link_lossy[link] = 10;
    }
    wait_ms(60000);
    EXPECT(fsm_state() == STATE_HV_Enable, "a bit of noise isn't a fault");
    EXPECT(chain_get_break() == -1, "nor a loose link");
    ring_check("with noise");
}

static const struct {
    const char *name;
    void (*fn)(void);
    bool watchdogBoot;
} TESTS[] = {
#define T(x)                                                                                                           \
    {                                                                                                                  \
        #x, t_##x, false                                                                                               \
    }
    T(normal),
    T(imd_trip),
    T(imd_blip),
    T(imd_during_brb),
    T(brb),
    T(hvd),
    T(tsms),
    T(loop_dip),
    T(loop_dip_length),
    T(inrush_dip),
    T(break_after_switch),
    T(loop_chatter),
    T(brb_in_precharge),
    T(ams_latch_drop),
    T(cell_overvoltage),
    T(cell_undervoltage),
    T(hot_cell),
    T(thermistor_short),
    T(ams_dies),
    T(ams_never),
    T(ams_late),
    T(broken_link),
    T(ams_noise),
    T(chip_reset),
    T(fault_at_boot),
    T(dtc_in_drive),
    T(dtc_in_precharge),
    T(heartbeat_lost),
    T(button_spam),
    T(button_at_finish),
    T(ivt_dies),
    T(ivt_never),
    T(throttle_step),
    T(regen_stop),
    T(inverter_ignores),
    T(precharge_stuck),
    T(neg_stuck),
    T(coil_dead),
    T(economizer_dead),
    T(driver_shorted),
    T(coil_current),
    T(other_contactor),
    T(discharge_open),
    T(low_glv),
    {"watchdog_reset", t_watchdog_reset, true},
    T(balance_stop),
    T(balance_loop_opens),
    T(can_dead),
    T(can_back),
    T(random),
    T(ring_break),
    T(ring_broken_at_boot),
    T(ring_two_breaks),
    T(ring_dead_chip),
    T(ring_bmu_reset),
    T(ring_loose),
    T(ring_lossy),
    T(ring_loose_at_boot),
    T(ring_loose_balance),
    T(ring_glitches),
    T(ring_loose_and_broken),
    T(ring_noise),
};
#define NUM_TESTS (sizeof(TESTS) / sizeof(TESTS[0]))

static void entry(void)
{
    for (size_t i = 0; i < NUM_TESTS; i++) {
        if (strcmp(TESTS[i].name, scriptName) == 0) {
            TESTS[i].fn();
        }
    }
    finish();
}

void script_1ms(void)
{
    if (!running || sim_ms() < wakeMs) {
        return;
    }
    swapcontext(&tickCtx, &scriptCtx);
}

int firmware_main(void);
void sim_map_registers(void);
void sim_seed(uint32_t s);

int main(int argc, char **argv)
{
    if (argc < 2) {
        for (size_t i = 0; i < NUM_TESTS; i++) {
            printf("%s\n", TESTS[i].name);
        }
        return 0;
    }
    scriptName = argv[1];
    scriptSeed = argc > 2 ? (uint32_t)atoi(argv[2]) : 0;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            hw_verbose = true;
        }
        if (strcmp(argv[i], "-u") == 0) {
            hw_echo_uart = true;
        }
        if (strncmp(argv[i], "-p", 2) == 0) {
            hw_preempt_one_in = atoi(argv[i] + 2);
        }
    }
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    bool found = false, watchdogBoot = false;
    for (size_t i = 0; i < NUM_TESTS; i++) {
        if (strcmp(TESTS[i].name, scriptName) == 0) {
            found = true;
            watchdogBoot = TESTS[i].watchdogBoot;
        }
    }
    if (!found) {
        printf("no test called %s\n", scriptName);
        return 2;
    }
    sim_seed(scriptSeed + 1);
    sim_map_registers();
    RCC->CSR = watchdogBoot ? RCC_CSR_IWDGRSTF | RCC_CSR_PINRSTF : RCC_CSR_PORRSTF | RCC_CSR_PINRSTF | RCC_CSR_BORRSTF;
    plant_init();
    ams_init();
    static char stack[256 * 1024];
    getcontext(&scriptCtx);
    scriptCtx.uc_stack.ss_sp = stack;
    scriptCtx.uc_stack.ss_size = sizeof(stack);
    makecontext(&scriptCtx, entry, 0);
    running = true;
    firmware_main();
    printf("  FAIL: main returned\n");
    return 1;
}
