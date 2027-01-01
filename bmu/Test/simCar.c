/* The rest of the car: shutdown loop and its latches, contactors, HV bus, IVT, IMD, and the other boards on CAN */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FreeRTOS.h"
#include "adc.h"
#include "bsp.h"
#include "can.h"
#include "coilMonitor.h"
#include "contactorControl.h"
#include "controlStateMachine.h"
#include "sim.h"
#include "simCar.h"

#define ADC1_SCAN_MS (3 * (15 + 12) / 25000.0f) // Three inputs, with a sampling time of 15 cycles at 25 MHz

Car car;
CanLog canlog;
Checks checks;

static uint32_t rng = 1;
uint32_t sim_rand(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}
void sim_seed(uint32_t s)
{
    rng = s * 2654435761u + 1;
    if (rng == 0) {
        rng = 1;
    }
}

uint32_t fsm_state(void) { return fsmHandle.state; }
const char *fsm_state_name(uint32_t s)
{
    static const char *const names[] = {"Self_Check",
                                        "Wait_System_Up",
                                        "HV_Disable",
                                        "HV_Enable",
                                        "Precharge",
                                        "Discharge",
                                        "Charging",
                                        "Failure_Fatal",
                                        "Failure_CBRB_Disabled",
                                        "Failure_CBRB_Enabled",
                                        "Balancing"};
    return s < sizeof(names) / sizeof(names[0]) ? names[s] : "?";
}

void sim_logf(const char *fmt, ...)
{
    if (!hw_verbose) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    printf("%9.3f   ", (double)sim_now_us() / 1e6);
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
}

void plant_init(void)
{
    memset(&car, 0, sizeof(car));
    car.lv_volts = 13.0f;
    car.bots = car.acc = car.bspd = car.hvd = car.tsms = true;
    car.imd_ok = false;
    car.imd_can = true;
    car.ivt_on = true;
    car.contact_open_ms = 12; // At most, for both types. A diode across the coil makes an LEV200 slower, about 40 ms
    car.ivt_i_period_ms = 10;
    car.ivt_u_period_ms = 30;
    car.inverter_obeys = true;
    car.inverter_stop_ms = 3;
    car.bus_farads = 400e-6f;
    car.pcu_stage2 = true;
#ifdef CONTACTORS_ARE_AEV250
    car.lev200 = !CONTACTORS_ARE_AEV250;
#else
    car.lev200 = true; // Firmware from before the AEV250
#endif
    // The data sheet doesn't say how fast the economizer switches, so 1 to 40 kHz. In half of the runs it's nearly in step
    // with the ADC, as that's the hardest to measure
    car.pulse_khz = expf(logf(40.0f) * (float)(sim_rand() % 1000) / 1000.0f);
    if (sim_rand() % 2 == 0) {
        car.pulse_khz = 1.0f / ADC1_SCAN_MS / (float)(8 + sim_rand() % 10);
        car.pulse_khz += (float)((int)(sim_rand() % 101) - 50) / 1000.0f;
    }
    car.pull_in_ms = 80 + (float)(sim_rand() % 51);
    for (int i = 0; i < 2; i++) {
        car.sense_offset[i] = 0.021f * ((float)(sim_rand() % 201) / 100.0f - 1.0f);
    }
    car.vcu_alive = car.pdu_alive = true;
    canlog.last_hv = -1;
}

/* ---- CAN from the BMU ---- */
static uint32_t inverterStopMs = 0; // When the inverters stop drawing current, 0 if they weren't told to
void plant_can_tx(CAN_HandleTypeDef *h, uint32_t id, uint8_t len, const uint8_t *d)
{
    (void)len;
    if (h != &hcan3) {
        canlog.charger_frames++;
        return;
    }
    canlog.frames++;
    if (id == 0x425ff01) {
        const int on = d[0] & 1;
        if (on != canlog.last_hv) {
            sim_logf("CAN: BMU says HV %s", on ? "on" : "off");
        }
        canlog.last_hv = on;
        if (on) {
            canlog.hv_on++;
        } else {
            canlog.hv_off++;
        }
        if (!on && car.inverter_obeys && inverterStopMs == 0) {
            inverterStopMs = sim_ms() + (uint32_t)car.inverter_stop_ms;
        }
        if (on) {
            inverterStopMs = 0;
        }
    } else if (id == 0xff01) {
        uint32_t data;
        memcpy(&data, &d[2], 4);
        if (canlog.dtc_count[d[0]] < 5) {
            sim_logf("CAN: DTC %u severity %d data %lu", d[0], (int8_t)d[1], (unsigned long)data);
        }
        canlog.dtc_count[d[0]]++;
        canlog.dtc_last_data[d[0]] = data;
        canlog.dtc_last_severity[d[0]] = (int8_t)d[1];
        if (d[0] == 7 && car.inverter_obeys && inverterStopMs == 0) {
            inverterStopMs = sim_ms() + (uint32_t)car.inverter_stop_ms;
        }
    }
}

/* ---- Contacts: close and open some ms after their coil. With power that comes and goes they do what it is on average ---- */
typedef struct {
    bool closed;
    float pull; // How hard the coil pulls, 0 to 1
} Contact;
static Contact pos, neg, pre;
static bool moveContact(Contact *c, bool coilOn, int closeMs, int openMs)
{
    // Closes at 0.7 and opens at 0.3. From the other end, both take 1.2 time constants
    c->pull += ((coilOn ? 1.0f : 0.0f) - c->pull) * 1.2f / (float)(coilOn ? closeMs : openMs);
    const bool closed = c->closed ? c->pull > 0.3f : c->pull >= 0.7f;
    const bool moved = (closed != c->closed);
    c->closed = closed;
    return moved;
}

static void sendIvt(uint32_t id, float value)
{
    static uint8_t count[8];
    uint8_t d[6];
    const int32_t raw = (int32_t)lrintf(value * 1000.0f);
    d[0] = (uint8_t)(id - 0x521);
    d[1] = count[id - 0x521]++ & 0x0F;
    memcpy(&d[2], &raw, 4);
    hw_can_rx(&hcan3, false, id, 6, d);
}

static float noise(float a) { return a * ((float)(sim_rand() % 2001) / 1000.0f - 1.0f); }

/* ---- Main contactor coils: how much current they draw. An AEV250 pulls in with all that its 3.2 ohm coil takes. Then
 * the economizer switches the coil on and off to keep 0.66 A in it, and the supply only sees the pulses. That fits its
 * data sheet: 3.8 A at first, then 0.13 A on average at 12 V and 0.07 A at 24 V ---- */
typedef struct {
    float onMs;  // How long it has had power
    float phase; // Of the pulses, 0 to 1
    float amps;
} Coil;
static float coilAmps(Coil *c, bool on, bool economizerDead, float volts, float ms)
{
    c->phase += car.pulse_khz * ms;
    c->phase -= floorf(c->phase);
    if (!on) {
        c->onMs = 0;
        c->amps = 0; // It goes round through the diode, not through the shunt
        return 0;
    }
    c->onMs += ms;
    if (car.lev200) {
        c->amps += (volts / 11.0f - c->amps) * ms / 10.0f;
    } else if (c->onMs < car.pull_in_ms || economizerDead) {
        c->amps = volts / 3.2f;
    } else {
        c->amps = 0.01f + (c->phase < 0.66f * 3.2f / volts ? 0.66f : 0);
    }
    return c->amps;
}

static uint32_t fatalSinceMs = 0;
static bool lastPosCmd, lastNegCmd, lastPreCmd;

void plant_1ms(void)
{
    const uint32_t ms = sim_ms();

    /* Shutdown loop. The latch relays hold themselves in, and a button closes them */
    const bool afterBots = car.bots, afterAcc = afterBots && car.acc, afterBspd = afterAcc && car.bspd,
               afterHvd = afterBspd && car.hvd;
    static int imdLowMs = 0;
    imdLowMs = car.imd_ok ? 0 : imdLowMs + 1;
    const bool amsWas = car.ams_latch, imdWas = car.imd_latch;
    if (!OUT(AMS_CONTROL) || (car.latch_drops_with_loop && !afterHvd)) {
        car.ams_latch = false;
    } else if (car.ams_reset) {
        car.ams_latch = true;
    }
    const bool afterAms = afterHvd && car.ams_latch;
    if (imdLowMs >= 3 || (car.latch_drops_with_loop && !afterAms)) {
        car.imd_latch = false;
    } else if (car.imd_reset) {
        car.imd_latch = true;
    }
    const bool afterImd = afterAms && car.imd_latch;
    const bool afterBrb = afterImd && !car.brb_pressed;
    car.il_power = afterBrb && car.tsms;
    if (amsWas != car.ams_latch) {
        sim_logf("AMS latch %s", car.ams_latch ? "closed" : "opened");
    }
    if (imdWas != car.imd_latch) {
        sim_logf("IMD latch %s", car.imd_latch ? "closed" : "opened");
    }
    static int inrushMs = 0, sagMs = 0;
    const bool sag = inrushMs > 0;
    inrushMs -= sag;
    sagMs = sag ? sagMs + 1 : 0;
    IN_SET(BOTS_SENSE, afterBots && !sag);
    IN_SET(ACC_SENSE, afterAcc && !sag);
    IN_SET(BSPD_SENSE, afterBspd && !sag);
    IN_SET(HVD_SENSE, afterHvd && !sag);
    IN_SET(AMS_SENSE, afterAms && !sag);
    IN_SET(IMD_SENSE, car.imd_ok && (!sag || sagMs > 90)); // The IMD isn't fed through the loop, so it recovers sooner
    IN_SET(CBRB_SENSE, afterBrb && !sag);
    IN_SET(TSMS_SENSE, car.il_power && !sag);

    /* Contactors */
    const bool posCmd = OUT(AIR_POS_CONTROL), negCmd = OUT(AIR_NEG_CONTROL), preCmd = OUT(PCDC_EN_MCU);
    const bool posCoil = (posCmd || car.pos_driver_shorted) && car.il_power, negCoil = negCmd && car.il_power,
               preCoil = preCmd && car.il_power;
    static bool posCoilWas = false, negCoilWas = false, preCoilWas = false;
    if ((posCoil && !posCoilWas) || (negCoil && !negCoilWas) || (preCoil && !preCoilWas)) {
        inrushMs = car.inrush_dip_ms;
        if (!car.lev200 && !(preCoil && !preCoilWas) && inrushMs > (int)car.pull_in_ms) {
            inrushMs = (int)car.pull_in_ms; // An AEV250 takes little current after that
        }
    }
    posCoilWas = posCoil;
    negCoilWas = negCoil;
    preCoilWas = preCoil;
    car.pack_volts = 0;
    for (int i = 0; i < AMS_CELLS; i++) {
        car.pack_volts += ams_cell_v[i];
    }
    const float across = fabsf(car.pack_volts - car.bus_volts);
    const float ampsBefore = car.pack_amps;
    const bool posMoved = moveContact(&pos, posCoil && !car.pos_stuck_open, 20, car.contact_open_ms);
    const bool negMoved = moveContact(&neg, negCoil && !car.neg_stuck_open, 20, car.contact_open_ms);
    moveContact(&pre, preCoil && !car.pre_stuck_open, 8, 6);
    if ((posMoved && pos.closed && neg.closed) || (negMoved && neg.closed && pos.closed)) {
        if (across > 60.0f) {
            checks.closes_onto_voltage++;
            sim_logf("CHECK: main contactors closed with %.0f V across them", across);
        }
        if (across > checks.worst_close_volts) {
            checks.worst_close_volts = across;
        }
    }
    if ((posMoved && !pos.closed && neg.closed) || (negMoved && !neg.closed && pos.closed) ||
        (posMoved && negMoved && !pos.closed && !neg.closed)) {
        if (fabsf(ampsBefore) > 5.0f) {
            checks.opens_under_load++;
            sim_logf("CHECK: contactors opened under %.0f A", ampsBefore);
        }
        if (fabsf(ampsBefore) > checks.worst_open_amps) {
            checks.worst_open_amps = fabsf(ampsBefore);
        }
    }
    car.pos_closed = pos.closed;
    car.neg_closed = neg.closed;
    car.pre_closed = pre.closed;

    /* HV bus */
    const bool stopped = inverterStopMs != 0 && ms >= inverterStopMs;
    float load = 0;
    if (pos.closed && neg.closed) {
        load = stopped ? 0 : car.inverter_amps;
        car.bus_volts = car.pack_volts - 0.68f * load;
        car.pack_amps = load;
    } else {
        float amps = 0;
        if (neg.closed && pre.closed) {
            const float r = car.pcu_stage2 && car.bus_volts > 302.5f ? 1137.0f : 4700.0f;
            amps = (car.pack_volts - car.bus_volts) / r;
        }
        float discharge = 0;
        if (!pre.closed && !car.discharge_open) {
            discharge = car.bus_volts / 4700.0f;
        }
        const float inv =
            !stopped && car.bus_volts > 60.0f && canlog.last_hv == 1 ? car.inverter_amps : 0; // Runs the bus down
        car.bus_volts += (amps - discharge - inv) * 0.001f / car.bus_farads;
        if (car.bus_volts < 0) {
            car.bus_volts = 0;
        }
        car.pack_amps = amps;
    }

    /* Coil currents and the 12 V, for every scan of the ADC in this ms. The sense amplifiers give 2 V per A, up to 3.27 V */
    static Coil posC, negC;
    static float scanAt = 0; // In ms from now
    const float volts = car.lv_volts * (sag ? 0.5f : 1.0f);
    for (; scanAt < 1.0f; scanAt += ADC1_SCAN_MS) {
        const bool posOn = posCoil && !car.pos_coil_dead;
        const float negAmps = coilAmps(&negC, negCoil, false, volts, ADC1_SCAN_MS);
        const float posAmps = coilAmps(&posC, posOn, car.pos_economizer_dead, volts, ADC1_SCAN_MS);
        const float posVolts = fmaxf(fminf((posAmps + car.sense_offset[1]) * 2.0f, 3.27f), 0);
        float lvVolts = car.lv_volts / 6.0f;
        // The ADC's 4 pF still has the voltage of the input before, and gets the rest through 16.7 k
        lvVolts -= (lvVolts - posVolts) * 16.7e3f * 4e-12f / (ADC1_SCAN_MS * 1e-3f);
        hw_adc1_scan((float[3]){fminf((negAmps + car.sense_offset[0]) * 2.0f, 3.27f), posVolts, lvVolts});
    }
    scanAt -= 1.0f;
    hw_adc_set(&hadc2, 0,
               (uint32_t)(fmaxf(car.pack_amps, 0) * 0.008f * 50.0f * 2.0f / 3.0f / 3.3f * 4095.0f)); // Hall sensor
    hw_adc_set(&hadc2, 1, 620); // Brake, 0.5 V / 2...

    /* IVT: the shunt is mounted in reverse */
    static float stuckAmps = 0;
    if (!car.ivt_i_stuck) {
        stuckAmps = car.pack_amps;
    }
    if (car.ivt_on) {
        if (ms % (uint32_t)car.ivt_i_period_ms == 0) {
            sendIvt(0x521, -stuckAmps + noise(0.02f));
        }
        if (ms % (uint32_t)car.ivt_u_period_ms == 3) {
            sendIvt(0x522, car.bus_volts + noise(0.05f));
        }
        if (ms % (uint32_t)car.ivt_u_period_ms == 5) {
            sendIvt(0x523, (neg.closed   ? car.pack_volts
                            : pre.closed ? 0.02f * car.pack_volts
                                         : 0.3f * car.pack_volts) +
                               noise(0.1f));
        }
        if (ms % (uint32_t)car.ivt_u_period_ms == 7) {
            sendIvt(0x524, 0);
        }
        if (ms % 100 == 9) {
            sendIvt(0x525, 30.0f);
        }
    }

    /* IMD */
    if (car.imd_can && ms % 100 == 40) {
        static uint8_t counter = 0;
        const uint16_t iso = car.imd_faults ? 100 : 50000;
        uint8_t d[7] = {(uint8_t)iso,
                        (uint8_t)(iso >> 8),
                        0xFC,
                        ++counter,
                        (uint8_t)car.imd_faults,
                        (uint8_t)(car.imd_faults >> 8),
                        (uint8_t)(ms < 2000 ? 0 : 1)};
        hw_can_rx(&hcan3, true, 0x18ff01f4, 7, d);
    }

    /* The other boards */
    const uint8_t zero[8] = {0};
    if (car.vcu_alive && ms % 1000 == 600) {
        hw_can_rx(&hcan3, true, 0x404ff02, 1, zero);
    }
    if (car.pdu_alive && ms % 1000 == 700) {
        hw_can_rx(&hcan3, true, 0x404ff03, 1, zero);
    }

    /* ---- Checks ---- */
    const uint32_t state = fsm_state();
    if (state == STATE_Failure_Fatal) {
        if (fatalSinceMs == 0) {
            fatalSinceMs = ms;
        }
        if ((posCmd && !lastPosCmd) || (negCmd && !lastNegCmd) || (preCmd && !lastPreCmd)) {
            checks.closes_after_fatal++;
            sim_logf("CHECK: a contactor was told to close in the fatal state");
        }
        if ((posCmd || negCmd || preCmd) && ms - fatalSinceMs > checks.max_open_after_fatal_ms) {
            checks.max_open_after_fatal_ms = ms - fatalSinceMs;
        }
    }
    if (posCmd != lastPosCmd || negCmd != lastNegCmd || preCmd != lastPreCmd) {
        sim_logf("commands: AIR+ %d  AIR- %d  precharge %d   (bus %.0f V, %.2f A)", posCmd, negCmd, preCmd,
                 car.bus_volts, car.pack_amps);
    }
    lastPosCmd = posCmd;
    lastNegCmd = negCmd;
    lastPreCmd = preCmd;

    static bool lastDc = false;
    const bool dc = OUT(MCU_EN_DC);
    if (dc != lastDc) {
        sim_logf("DC-DC %s", dc ? "on" : "off");
        lastDc = dc;
    }
    if (dc && !(posCmd && negCmd)) {
        checks.dcdc_without_hv++;
        if (checks.dcdc_without_hv == 1) {
            sim_logf("CHECK: DC-DC on without both main contactors");
        }
    }
    static int disabledMs = 0;
    disabledMs = (state == STATE_HV_Disable) ? disabledMs + 1 : 0;
    if (disabledMs > 100 && (posCmd || negCmd || preCmd)) {
        checks.cmd_closed_in_hv_disable++;
        if (checks.cmd_closed_in_hv_disable == 1) {
            sim_logf("CHECK: contactor told to close while the state is HV_Disable");
        }
    }
    // Once the IMD or AMS latch has opened, only a BMU reset may bring HV back
    static bool latchWasLost = false;
    if (state > 1 && ((imdWas && !car.imd_latch) || (amsWas && !car.ams_latch))) {
        latchWasLost = true;
    }
    static bool wasClosing = false;
    const bool closing = posCmd || negCmd || preCmd;
    if (latchWasLost && closing && !wasClosing) {
        checks.closes_after_latch++;
        if (checks.closes_after_latch == 1) {
            sim_logf("CHECK: a contactor closes again after the IMD or AMS latch opened");
        }
    }
    wasClosing = closing;
    static int balancingOpenMs = 0;
    balancingOpenMs = (!car.il_power && ms % 10 == 0 && ams_cells_balancing() > 0)
                          ? balancingOpenMs + 10
                          : (ms % 10 == 0 ? 0 : balancingOpenMs);
    if (balancingOpenMs > checks.balancing_loop_open_ms) {
        checks.balancing_loop_open_ms = balancingOpenMs;
    }

    static uint32_t lastState = 99;
    if (state != lastState) {
        sim_logf("state: %s", fsm_state_name(state));
        lastState = state;
    }
}

/* Once per simulated ms, in the tick interrupt */
void sim_ms_interrupts(void)
{
    hw_1ms();
    ams_1ms();
    script_1ms();
    plant_1ms();
    if (sim_now_us() - hw_last_iwdg_us > 20000) {
        sim_fail("the independent watchdog would have reset the BMU: no refresh for %u ms",
                 (unsigned)((sim_now_us() - hw_last_iwdg_us) / 1000));
    }
}
