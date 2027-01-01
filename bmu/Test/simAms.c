/*
 * Ten ADBMS6830B chips on an isoSPI ring, as far as the BMU uses them. Written from the data sheet, not from the driver:
 * PECs are bitwise CRCs over polynomials 0x4599 and 0x08F
 */
#include <math.h>
#include <string.h>
#include "sim.h"
#include "simCar.h"

float ams_cell_v[AMS_CELLS];
float ams_temp_c[AMS_CELLS];
bool ams_powered = true;
bool ams_link_broken[AMS_DEVICES + 1];
int ams_noise_one_in = 0;
uint32_t ams_bad_command_pec, ams_bad_data_pec, ams_commands, ams_lost_commands, ams_unknown_commands;

#define CELLS_PER_DEV 14
// Times from the data sheet (p. 8 and 9). Between two limits, every chip gets its own
#define T_IDLE_US()  (4300 + sim_rand() % 2401)      // Until an isoSPI port goes idle
#define T_SLEEP_US() (1800000 + sim_rand() % 400001) // The chip's watchdog
#define T_WAKE_US()  (200 + sim_rand() % 301)        // To wake up from sleep
#define T_READY_US   10                              // To wake up an idle port

typedef struct {
    uint8_t cfga[6], cfgb[6], pwma[6], pwmb[6];
    int16_t c[16], ac[16], s[16], aux[12];
    int16_t itmp;
    bool sleepFlag, thsd;
    uint16_t csflt;
    uint32_t ovuv;
    uint8_t cc; // Command counter
    bool asleep;
    uint64_t lastCommandUs;
    uint64_t cDoneUs, sDoneUs, auxDoneUs; // 0: not converting
    int sOw, auxChannel;
    bool redundant;
} Chip;

static Chip chips[AMS_DEVICES];

/* The isoSPI ports of a chip */
typedef struct {
    bool up;          // Ready, not idle
    int fromSide;     // The side it was woken from, 0 for CS1. It takes commands from there only, until it goes idle
    uint64_t lastUs;  // When it last saw a pulse
    uint64_t readyUs; // When it starts to pass pulses on
    uint32_t idleUs, sleepUs;
} Port;
static Port ports[AMS_DEVICES];

/* One of the two halves of the ADBMS6822 on the BMU */
typedef struct {
    bool low, transferred;
    bool up; // Its isoSPI port is ready, not idle
    uint64_t lastUs;
    uint32_t idleUs;
    int reach; // Chips that hear the transfer going on
} End;
static End ends[2];

int ams_link_lossy[AMS_DEVICES + 1];
bool ams_dead[AMS_DEVICES];
uint32_t ams_direction_conflicts, ams_both_cs_low, ams_side_transfers[2];

static int16_t code(float volts) { return (int16_t)lrintf((volts - 1.5f) / 150e-6f); }

static void resetRegisters(Chip *c)
{
    memset(c->cfga, 0, 6);
    c->cfga[0] = 0x01; // CTH = 001
    c->cfga[3] = 0xFF;
    c->cfga[4] = 0x03;
    memset(c->cfgb, 0, 6);
    memset(c->pwma, 0, 6);
    memset(c->pwmb, 0, 6);
    for (int i = 0; i < 16; i++) {
        c->c[i] = c->ac[i] = c->s[i] = INT16_MIN;
    }
    for (int i = 0; i < 12; i++) {
        c->aux[i] = INT16_MIN;
    }
    c->itmp = INT16_MAX;
    c->sleepFlag = true;
    c->csflt = 0xFFFF;
    c->ovuv = 0xFFFFFFFF;
    c->cc = 0;
    c->cDoneUs = c->sDoneUs = c->auxDoneUs = 0;
}

void ams_init(void)
{
    for (int i = 0; i < AMS_CELLS; i++) {
        ams_cell_v[i] = 3.90f + 0.001f * (float)(i % 7);
        ams_temp_c[i] = 28.0f + 0.37f * (float)(i % 14) + 0.05f * (float)(i / 14);
    }
    for (int d = 0; d < AMS_DEVICES; d++) {
        resetRegisters(&chips[d]);
        chips[d].asleep = true;
    }
    memset(ends, 0, sizeof(ends));
    for (int d = 0; d < AMS_DEVICES; d++) {
        ports[d] = (Port) { .idleUs = T_IDLE_US(), .sleepUs = T_SLEEP_US() };
    }
    for (int side = 0; side < 2; side++) {
        ends[side].idleUs = T_IDLE_US();
    }
}

/* Leaves the chips like a BMU that reset while it read the ring from both ends, with this link left out */
void ams_preset_split(int link)
{
    for (int d = 0; d < AMS_DEVICES; d++) {
        Chip *c = &chips[d];
        c->asleep = false;
        c->sleepFlag = false;
        c->lastCommandUs = 0;
        c->cfga[0] = 0x86;
        c->cfga[5] = (d == link - 1 || d == link) ? 0x08 : 0;
    }
}

/* Chips told not to pass traffic on */
int ams_comm_bk_set(void)
{
    int n = 0;
    for (int d = 0; d < AMS_DEVICES; d++) {
        n += (chips[d].cfga[5] & 0x08) != 0;
    }
    return n;
}

/* Chips whose settings aren't what the BMU wants: reference on, CTH 6, the OV and UV limits */
int ams_wrong_config(void)
{
    int n = 0;
    for (int d = 0; d < AMS_DEVICES; d++) {
        const Chip *c = &chips[d];
        const int vuv = c->cfgb[0] | (c->cfgb[1] & 0x0F) << 8, vov = c->cfgb[1] >> 4 | c->cfgb[2] << 4;
        n += c->asleep || (c->cfga[0] & 0x87) != 0x86 || vuv < 390 || vuv > 400 || vov < 1140 || vov > 1150;
    }
    return n;
}

void ams_reset_chip(int dev, bool thermal)
{
    resetRegisters(&chips[dev]);
    chips[dev].thsd = thermal;
}

/* The thermistor divider's voltage for a temperature: the inverse of the BMU's curve, 1.943 x^2 + 13.871 x - 16.994 */
static float thermistorVolts(float t)
{
    const float a = 1.943105255511f, b = 13.871206641654f, c = -16.994487328784f - t;
    const float x = (-b + sqrtf(b * b - 4 * a * c)) / (2 * a);
    return x * 3.0f / 4.64f;
}

static bool dcc(const Chip *c, int cell) { return (c->cfgb[4 + cell / 8] >> (cell % 8)) & 1; }
static int duty(const Chip *c, int cell)
{
    const uint8_t *r = cell < 12 ? c->pwma : c->pwmb;
    const int i = cell < 12 ? cell : cell - 12;
    return (r[i / 2] >> ((i % 2) * 4)) & 0xF;
}

int ams_cells_balancing(void)
{
    int n = 0;
    for (int d = 0; d < AMS_DEVICES; d++) {
        if (chips[d].asleep) {
            continue;
        }
        for (int c = 0; c < 16; c++) {
            n += dcc(&chips[d], c) && duty(&chips[d], c) > 0;
        }
    }
    return n;
}

/* Finish the conversions whose time has come, and put a chip to sleep that heard nothing for too long */
static void update(int d)
{
    Chip *c = &chips[d];
    const uint64_t now = sim_now_us();
    if (!c->asleep && now - c->lastCommandUs > ports[d].sleepUs) {
        const int timeout = c->cfgb[3] & 0x3F; // The discharge timer keeps it awake
        const bool timer = (c->cfgb[3] & 0x80) && timeout != 0;
        if (!timer || now - c->lastCommandUs > (uint64_t)timeout * 60000000u) {
            resetRegisters(c);
            c->asleep = true;
            return;
        }
    }
    if (c->cDoneUs != 0 && now >= c->cDoneUs) {
        c->cDoneUs = 0;
        for (int i = 0; i < CELLS_PER_DEV; i++) {
            c->c[i] = c->ac[i] = code(ams_cell_v[d * CELLS_PER_DEV + i]);
        }
        for (int i = CELLS_PER_DEV; i < 16; i++) {
            c->c[i] = c->ac[i] = code(0);
        }
        const int vuv = c->cfgb[0] | (c->cfgb[1] & 0x0F) << 8, vov = c->cfgb[1] >> 4 | c->cfgb[2] << 4;
        for (int i = 0; i < CELLS_PER_DEV; i++) {
            const float v = ams_cell_v[d * CELLS_PER_DEV + i];
            if (v < 1.5f + 0.0024f * (float)vuv) {
                c->ovuv |= 1u << (2 * i);
            }
            if (v > 1.5f + 0.0024f * (float)vov) {
                c->ovuv |= 2u << (2 * i);
            }
        }
    }
    if (c->sDoneUs != 0 && now >= c->sDoneUs) {
        c->sDoneUs = 0;
        for (int i = 0; i < 16; i++) {
            float v = i < CELLS_PER_DEV ? ams_cell_v[d * CELLS_PER_DEV + i] : 0;
            const bool odd = (i % 2) == 0; // Cell 1 is odd
            if ((c->sOw == 1 && !odd) || (c->sOw == 2 && odd)) {
                v *= 0.896f;
            }
            c->s[i] = code(v);
        }
    }
    if (c->auxDoneUs != 0 && now >= c->auxDoneUs) {
        c->auxDoneUs = 0;
        if (c->auxChannel == 0x13) {
            c->itmp = (int16_t)((35.0f + 73.0f) / 0.02f);
        } else if (c->auxChannel == 5) {
            const int mux = c->cfga[3] & 0x0F;
            c->aux[4] = mux < CELLS_PER_DEV ? code(thermistorVolts(ams_temp_c[d * CELLS_PER_DEV + mux])) : code(0);
        }
    }
}

void ams_1ms(void)
{
    for (int d = 0; d < AMS_DEVICES; d++) {
        update(d);
    }
}

/* ---- The two ends of the ring ---- */
static int deviceAt(int side, int position) { return side == 0 ? position : AMS_DEVICES - 1 - position; }
static bool linkBroken(int side, int position)
{
    return ams_link_broken[side == 0 ? position : AMS_DEVICES - position];
}

/* Whether a lossy link misses something this time */
static bool linkLoses(int side, int position)
{
    const int chance = ams_link_lossy[side == 0 ? position : AMS_DEVICES - position];
    return chance > 0 && (int)(sim_rand() % 100000) < chance;
}

/* A pair of CS edges from one end. Returns how many chips hear a transfer that starts with it. A chip whose ports are
 * idle wakes up from it, but only passes the next one on */
static int pulse(int side)
{
    const uint64_t now = sim_now_us();
    End *e = &ends[side];
    const bool wasUp = e->up && now - e->lastUs <= e->idleUs;
    e->up = true;
    e->lastUs = now;
    if (!wasUp || !ams_powered) {
        return 0;
    }
    int heard = 0;
    for (int p = 0; p < AMS_DEVICES; p++) {
        const int d = deviceAt(side, p);
        Port *port = &ports[d];
        Chip *c = &chips[d];
        if (linkBroken(side, p) || linkLoses(side, p) || ams_dead[d]) {
            break;
        }
        update(d);
        if (!port->up || now - port->lastUs > port->idleUs) {
            port->up = true;
            port->fromSide = side;
            port->lastUs = now;
            port->readyUs = now + (c->asleep ? T_WAKE_US() : T_READY_US);
            if (c->asleep) {
                c->asleep = false;
                c->lastCommandUs = now;
            }
            break;
        }
        port->lastUs = now;
        if (port->fromSide != side) {
            // It's an output at the moment. The data sheet doesn't say what happens then, so take it as lost
            ams_direction_conflicts++;
            break;
        }
        if (now < port->readyUs) {
            break;
        }
        heard++;
        if (c->cfga[5] & 0x08) {
            break; // COMM_BK: it hears this, but doesn't pass it on
        }
    }
    return heard;
}

void ams_cs(int side, bool low)
{
    End *e = &ends[side];
    if (low == e->low) {
        return;
    }
    e->low = low;
    if (low) {
        ams_both_cs_low += ends[1 - side].low;
        e->transferred = false;
    } else if (!e->transferred) {
        (void)pulse(side); // Nothing was sent, so this was to wake the chips
    }
}

static uint16_t pec15(const uint8_t *d, int n)
{
    uint16_t r = 0x0010;
    for (int i = 0; i < n; i++) {
        for (int b = 7; b >= 0; b--) {
            const int in = ((d[i] >> b) & 1) ^ (r >> 14 & 1);
            r = (uint16_t)((r << 1) & 0x7FFF);
            if (in) {
                r ^= 0x4599;
            }
        }
    }
    return (uint16_t)(r << 1);
}
static uint16_t pec10(const uint8_t *d, int n, uint8_t cc)
{
    uint16_t r = 0x0010;
    for (int i = 0; i < n; i++) {
        for (int b = 7; b >= 0; b--) {
            const int in = ((d[i] >> b) & 1) ^ (r >> 9 & 1);
            r = (uint16_t)((r << 1) & 0x3FF);
            if (in) {
                r ^= 0x08F;
            }
        }
    }
    for (int b = 5; b >= 0; b--) {
        const int in = ((cc >> b) & 1) ^ (r >> 9 & 1);
        r = (uint16_t)((r << 1) & 0x3FF);
        if (in) {
            r ^= 0x08F;
        }
    }
    return r;
}

static void put16(uint8_t *p, int16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)((uint16_t)v >> 8);
}

static bool readRegister(const Chip *c, uint16_t cmd, uint8_t out[6])
{
    memset(out, 0, 6);
    static const uint16_t cv[6] = {0x04, 0x06, 0x08, 0x0A, 0x09, 0x0B}, ac[6] = {0x44, 0x46, 0x48, 0x4A, 0x49, 0x4B},
                          sv[6] = {0x03, 0x05, 0x07, 0x0D, 0x0E, 0x0F}, aux[4] = {0x19, 0x1A, 0x1B, 0x1F};
    for (int g = 0; g < 6; g++) {
        const int16_t *src = cmd == cv[g] ? c->c : cmd == ac[g] ? c->ac : cmd == sv[g] ? c->s : NULL;
        if (src == NULL) {
            continue;
        }
        for (int i = 0; i < 3; i++) {
            put16(&out[2 * i], g * 3 + i < 16 ? src[g * 3 + i] : 0);
        }
        return true;
    }
    for (int g = 0; g < 4; g++) {
        if (cmd != aux[g]) {
            continue;
        }
        for (int i = 0; i < 3; i++) {
            put16(&out[2 * i], g * 3 + i < 12 ? c->aux[g * 3 + i] : 0);
        }
        return true;
    }
    switch (cmd) {
        case 0x02: memcpy(out, c->cfga, 6); return true;
        case 0x26: memcpy(out, c->cfgb, 6); return true;
        case 0x22: memcpy(out, c->pwma, 6); return true;
        case 0x23: memcpy(out, c->pwmb, 2); return true;
        case 0x30:
            put16(&out[0], code(3.0f));
            put16(&out[2], c->itmp);
            return true;
        case 0x31:
            put16(&out[0], code(3.3f));
            put16(&out[2], code(5.0f));
            return true;
        case 0x32:
            out[0] = (uint8_t)c->csflt;
            out[1] = (uint8_t)(c->csflt >> 8);
            out[5] = (uint8_t)((c->sleepFlag ? 8 : 0) | (c->thsd ? 4 : 0));
            return true;
        case 0x33:
            for (int i = 0; i < 4; i++) {
                out[i] = (uint8_t)(c->ovuv >> (8 * i));
            }
            return true;
        case 0x34: out[4] = c->cfga[3]; return true;
        default: return false;
    }
}

static void command(Chip *c, uint16_t cmd, const uint8_t *d)
{
    const uint64_t now = sim_now_us();
    c->cc = (uint8_t)(c->cc >= 63 ? 1 : c->cc + 1);
    if ((cmd & 0x668) == 0x260) { // ADCV
        for (int i = 0; i < 16; i++) {
            c->c[i] = c->ac[i] = INT16_MIN;
        }
        c->cDoneUs = now + 1100;
        if (cmd & 0x100) { // RD
            for (int i = 0; i < 16; i++) {
                c->s[i] = INT16_MIN;
            }
            c->cDoneUs = c->sDoneUs = now + 9100;
            c->sOw = 0;
        }
        return;
    }
    if ((cmd & 0x76C) == 0x168) { // ADSV
        for (int i = 0; i < 16; i++) {
            c->s[i] = INT16_MIN;
        }
        c->sDoneUs = now + 9100;
        c->sOw = cmd & 3;
        return;
    }
    if ((cmd & 0x630) == 0x410) { // ADAX
        c->auxChannel = (cmd & 0xF) | (cmd >> 2 & 0x10);
        c->auxDoneUs = now + 1100;
        return;
    }
    switch (cmd) {
        case 0x001: memcpy(c->cfga, d, 6); break;
        case 0x024: memcpy(c->cfgb, d, 6); break;
        case 0x020: memcpy(c->pwma, d, 6); break;
        case 0x021: memcpy(c->pwmb, d, 2); break;
        case 0x711:
            for (int i = 0; i < 16; i++) {
                c->c[i] = c->ac[i] = INT16_MIN;
            }
            break;
        case 0x716:
            for (int i = 0; i < 16; i++) {
                c->s[i] = INT16_MIN;
            }
            break;
        case 0x712:
            for (int i = 0; i < 12; i++) {
                c->aux[i] = INT16_MIN;
            }
            c->itmp = INT16_MIN;
            break;
        case 0x717: // CLRFLAG
            c->csflt &= (uint16_t) ~(d[0] | d[1] << 8);
            if (d[5] & 8) {
                c->sleepFlag = false;
            }
            if (d[5] & 4) {
                c->thsd = false;
            }
            break;
        case 0x715:
            for (int i = 0; i < 4; i++) {
                c->ovuv &= ~((uint32_t)d[i] << (8 * i));
            }
            break;
        default:
            ams_unknown_commands++;
            sim_logf("unknown AMS command 0x%03X", cmd);
            break;
    }
}

static bool hasData(uint16_t cmd)
{
    return cmd == 0x001 || cmd == 0x024 || cmd == 0x020 || cmd == 0x021 || cmd == 0x717 || cmd == 0x715;
}

/* CS is low and the first byte follows. ams_transfer comes when they have all been sent */
void ams_transfer_start(int side)
{
    if (side >= 0) {
        ends[side].reach = pulse(side);
    }
}

void ams_transfer(int side, const uint8_t *tx, uint8_t *rx, int len)
{
    if (rx != NULL) {
        memset(rx, 0xFF, (size_t)len);
    }
    if (side < 0) {
        return;
    }
    End *e = &ends[side];
    const uint64_t now = sim_now_us();
    const uint16_t cmd = (uint16_t)((tx[0] << 8 | tx[1]) & 0x7FF);
    e->transferred = true;
    ams_commands++;
    ams_side_transfers[side]++;
    const int reach = e->reach;
    if (pec15(tx, 2) != (tx[2] << 8 | tx[3])) {
        ams_bad_command_pec++;
        return;
    }
    if (reach < AMS_DEVICES && ams_powered) {
        ams_lost_commands++;
    }
    // If a link lets go halfway, the chips past it miss the rest, and the BMU misses the rest of their answers
    int cutAt = len, firstCut = AMS_DEVICES;
    for (int p = 0; p < reach && firstCut == AMS_DEVICES; p++) {
        if (linkBroken(side, p) || linkLoses(side, p)) {
            cutAt = (int)(sim_rand() % (uint32_t)len);
            firstCut = p;
        }
    }
    e->lastUs = now;
    for (int p = 0; p < reach; p++) {
        ports[deviceAt(side, p)].lastUs = now;
    }
    for (int p = 0; p < reach; p++) {
        const int d = deviceAt(side, p);
        Chip *c = &chips[d];
        update(d);
        if (c->asleep) {
            continue;
        }
        if (p >= firstCut && (cutAt < 4 || rx == NULL || hasData(cmd))) {
            continue; // Missed the command, or some of its data
        }
        c->lastCommandUs = now;
        uint8_t out[6];
        if (readRegister(c, cmd, out)) {
            uint8_t *r = rx != NULL ? &rx[4 + 8 * p] : NULL;
            if (r == NULL || 4 + 8 * (p + 1) > len) {
                continue;
            }
            memcpy(r, out, 6);
            const uint16_t pec = pec10(out, 6, c->cc);
            r[6] = (uint8_t)(c->cc << 2 | pec >> 8);
            r[7] = (uint8_t)pec;
            for (int i = 0; i < 8; i++) {
                if (p >= firstCut && 4 + 8 * p + i >= cutAt) {
                    r[i] = 0xFF;
                }
            }
            if (ams_noise_one_in > 0 && sim_rand() % (uint32_t)ams_noise_one_in == 0) {
                r[sim_rand() % 8] ^= (uint8_t)(1u << (sim_rand() % 8));
            }
        } else if (hasData(cmd)) {
            // The first data on the wire ends up in the chip farthest away
            const uint8_t *w = &tx[4 + 8 * (AMS_DEVICES - 1 - p)];
            if (4 + 8 * (AMS_DEVICES - p) > len) {
                ams_unknown_commands++;
                continue;
            }
            if (pec10(w, 6, 0) != ((w[6] & 3) << 8 | w[7])) {
                ams_bad_data_pec++;
                continue;
            }
            command(c, cmd, w);
        } else {
            command(c, cmd, NULL);
        }
    }
}
