/*
 * On/off control of the 23 load switches, see loadChannels.h. Turning off is immediate, turning on is done one load at a time
 * by loadChannelsService().
 */
#include "loadChannels.h"
#include "bsp.h"
#include "debug.h"
#include "pdu_can.h"

#define STATUS_RETRY_CALLS 5    // service calls to wait after a failed send, each attempt can block for 10 ms

// Every StatusPower* signal uses the same values
#define CHANNEL_STATUS_OFF      StatusPowerVCU_CHANNEL_OFF
#define CHANNEL_STATUS_ON       StatusPowerVCU_CHANNEL_ON
#define CHANNEL_STATUS_TRIPPED  StatusPowerVCU_CHANNEL_OFF_FUSE_BLOWN

typedef struct {
    GPIO_TypeDef *port;
    uint16_t pin;
    uint8_t shedStage;          // 0 = never shed, 1 = shed first, 3 = shed last
    volatile int64_t *status;   // signal in PDU_ChannelStatus, NULL if the channel has none
} LoadChannel_t;

#define LOAD_PIN_OF(ch)     ch##_GPIO_Port, ch##_Pin
#define LOAD_PIN(ch)        LOAD_PIN_OF(ch)     // expands the *_CH alias to its MCU_IN_* name before pasting

static const LoadChannel_t LOAD_CHANNELS[NUM_PDU_CHANNELS] = {
    [Pump_1_Channel]      = { LOAD_PIN(PUMP_1_CH),      3, &StatusPowerCoolingPump1 },
    [Pump_2_Channel]      = { LOAD_PIN(PUMP_2_CH),      3, &StatusPowerCoolingPump2 },
    [Radiator_Channel_1]  = { LOAD_PIN(RADIATOR_1_CH),  2, &StatusPowerRadiator1 },
    [Radiator_Channel_2]  = { LOAD_PIN(RADIATOR_2_CH),  2, &StatusPowerRadiator2 },
    [DCDC_Fans_Channel]   = { LOAD_PIN(DCDC_FANS_CH),   0, NULL },
    [ACC_Fans_Channel_1]  = { LOAD_PIN(ACC_FANS_1_CH),  1, &StatusPowerAccFan1 },
    [ACC_Fans_Channel_2]  = { LOAD_PIN(ACC_FANS_2_CH),  1, &StatusPowerAccFan2 },

    [VCU_Channel]         = { LOAD_PIN(VCU_CH),         0, &StatusPowerVCU },
    [BMU_Channel]         = { LOAD_PIN(BMU_CH),         0, &StatusPowerBMU },
    [INV_Channel]         = { LOAD_PIN(INVERTER_CH),    0, &StatusPowerInverter },
    [Motec_Channel]       = { LOAD_PIN(MOTEC_CH),       0, &StatusPowerMotec },
    [ACC_Fans_Channel_3]  = { LOAD_PIN(ACC_FANS_3_CH),  1, &StatusPowerAccFan3 },
    [Spare_MC6_Channel]   = { LOAD_PIN(SPARE_MC6_CH),   1, NULL },
    [Spare_MC7_Channel]   = { LOAD_PIN(SPARE_MC7_CH),   1, NULL },
    [Spare_MC8_Channel]   = { LOAD_PIN(SPARE_MC8_CH),   1, NULL },

    [Brake_Light_Channel] = { LOAD_PIN(BRAKE_LIGHT_CH), 0, &StatusPowerBrakeLight },
    [Transponder_Channel] = { LOAD_PIN(TRANSPONDER_CH), 0, &StatusPowerTransponder },
    [Lap_Beacon_Channel]  = { LOAD_PIN(LAP_BEACON_CH),  0, &StatusPowerLapBeacon },
    [Radio_Channel]       = { LOAD_PIN(RADIO_CH),       0, NULL },
    [Spare_LC5_Channel]   = { LOAD_PIN(SPARE_LC5_CH),   1, NULL },
    [Spare_LC6_Channel]   = { LOAD_PIN(SPARE_LC6_CH),   1, NULL },
    [Spare_LC7_Channel]   = { LOAD_PIN(SPARE_LC7_CH),   1, NULL },
    [Spare_LC8_Channel]   = { LOAD_PIN(SPARE_LC8_CH),   1, NULL },
};

static volatile bool requested[NUM_PDU_CHANNELS];    // what the rest of the firmware asked for
static volatile uint8_t inhibits[NUM_PDU_CHANNELS];    // LoadInhibit_t bits, any bit set holds the load off
static volatile uint8_t shedLevel = 0;    // 0 = nothing shed, set by powerSupervisor.c through lvMeasure.c
static volatile bool inverterOnSent = false;  // the VCU was told the inverter is on since it was last turned off
static volatile bool cutoffActive = true;   // held at boot until lvMeasure.c has checked the battery

// The brake light is set from the CAN ISR, so a state change and its pin write can't be interrupted.
// PRIMASK is used because this also has to work inside an ISR and before the scheduler starts
static uint32_t lockChannels(void)
{
    uint32_t primask = __get_PRIMASK();    // remember if interrupts were already off
    __disable_irq();
    return primask;
}

static void unlockChannels(uint32_t primask)
{
    __set_PRIMASK(primask);    // only turns interrupts back on if they were on before
}

static void writePin(PDU_Channels_t channel, GPIO_PinState state)
{
    HAL_GPIO_WritePin(LOAD_CHANNELS[channel].port, LOAD_CHANNELS[channel].pin, state);
}

bool loadChannelIsAllowed(PDU_Channels_t channel)
{
    if (channel >= NUM_PDU_CHANNELS) {
        return false;
    }

    uint8_t stage = LOAD_CHANNELS[channel].shedStage;
    bool shed = (stage != 0) && (stage <= shedLevel);    // level 2 sheds stages 1 and 2, stage 0 is never shed
    bool inhibited = (inhibits[channel] & ~LOAD_INHIBIT_CYCLING) != 0;    // any reason except a power cycle, that still counts as on

    return requested[channel] && !inhibited && !shed && !cutoffActive;    // someone wants it on and nothing is holding it off
}

static bool shouldPinBeHigh(PDU_Channels_t channel)
{
    return loadChannelIsAllowed(channel) && !(inhibits[channel] & LOAD_INHIBIT_CYCLING);    // low for a moment during a power cycle
}

// Call with the lock held. Off is immediate, on waits for loadChannelsService() except for the brake light
static void updateChannel(PDU_Channels_t channel)
{
    if (!shouldPinBeHigh(channel)) {    // not requested, or something is holding it off
        writePin(channel, GPIO_PIN_RESET);
    } else if (channel == Brake_Light_Channel) {    // has to light up right away, so it skips the queue
        writePin(channel, GPIO_PIN_SET);
    }
}

static void updateAllChannels(void)
{
    for (int channel = 0; channel < NUM_PDU_CHANNELS; channel++) {
        updateChannel(channel);
    }
}

void loadChannelsInit(void)
{
    uint32_t primask = lockChannels();
    for (int channel = 0; channel < NUM_PDU_CHANNELS; channel++) {
        requested[channel] = false;    // every load is off until something asks for it
        inhibits[channel] = 0;
    }
#if !ACC_FANS_ALLOWED
    inhibits[ACC_Fans_Channel_1] = LOAD_INHIBIT_NOT_ALLOWED;
    inhibits[ACC_Fans_Channel_2] = LOAD_INHIBIT_NOT_ALLOWED;
    inhibits[ACC_Fans_Channel_3] = LOAD_INHIBIT_NOT_ALLOWED;
#endif
    shedLevel = 0;
    cutoffActive = true;
    inverterOnSent = false;
    updateAllChannels();
    unlockChannels(primask);
}

void loadChannelSet(PDU_Channels_t channel, bool on)
{
    if (channel >= NUM_PDU_CHANNELS) {
        return;
    }

    uint32_t primask = lockChannels();
    requested[channel] = on;
    if (!on) {    // turning a load off also resets what happened while it was on
        inhibits[channel] &= ~LOAD_INHIBIT_CLEARED_BY_OFF;    // clear old trips so the next on can work
        if (channel == INV_Channel) {    // the VCU has to be told again next time it turns on
            inverterOnSent = false;
        }
    }
    updateChannel(channel);
    unlockChannels(primask);
}

void loadChannelSetInhibit(PDU_Channels_t channel, uint8_t reasons, bool active)
{
    if (channel >= NUM_PDU_CHANNELS) {
        return;
    }

    uint32_t primask = lockChannels();
    if (active) {
        inhibits[channel] |= reasons;    // add these reasons, the others stay
    } else {
        inhibits[channel] &= ~reasons;    // clear these reasons, any others still hold it off
    }
    updateChannel(channel);
    unlockChannels(primask);
}

// Level 1: acc fans and spares off, level 2: radiator fans off too, level 3: pumps off too
void loadChannelsSetShedLevel(uint8_t level)
{
    uint32_t primask = lockChannels();
    shedLevel = (level > LOAD_SHED_MAX_LEVEL) ? LOAD_SHED_MAX_LEVEL : level;    // limit to level 3
    updateAllChannels();    // newly shed loads turn off now, returning ones wait for the service
    unlockChannels(primask);

    // TODO: level 2 should limit torque. The VCU has to receive PDU_Load_Shed_Level (PDU_Power_Status) and act on it

    // TODO: level 3 should be a controlled shutoff: VCU brings torque to 0, then the PDU turns the inverter off, with
    // a timeout if the VCU doesn't respond. Once that works the pumps should not be shed (stage 0 in LOAD_CHANNELS)
}

void loadChannelsSetCutoff(bool active)
{
    uint32_t primask = lockChannels();
    cutoffActive = active;
    updateAllChannels();    // everything turns off now, or comes back one by one
    unlockChannels(primask);
}

static int64_t getChannelStatus(PDU_Channels_t channel)
{
    if (loadChannelIsAllowed(channel)) {
        return CHANNEL_STATUS_ON;
    }
    if (requested[channel] && (inhibits[channel] & (LOAD_INHIBIT_TRIPPED | LOAD_INHIBIT_OVERCURRENT))) {    // should be on, but protection has it off
        return CHANNEL_STATUS_TRIPPED;
    }
    return CHANNEL_STATUS_OFF;    // not requested, shed, cut off or not allowed
}

// Send PDU_ChannelStatus when a signal has changed. Needs the VCU to check StatusPowerInverter in its callback (on
// 2027_VCU): older VCU firmware takes any message sent while the inverter is on as "motor controllers off"
static void publishStatus(void)
{
    static bool sendPending = false;
    static uint8_t retryDelay = 0;

    for (int channel = 0; channel < NUM_PDU_CHANNELS; channel++) {
        volatile int64_t *signal = LOAD_CHANNELS[channel].status;
        int64_t status = getChannelStatus(channel);

        if ((signal != NULL) && (*signal != status)) {    // has a CAN signal, and it changed since the last call
            *signal = status;
            sendPending = true;
        }
    }

    if (retryDelay > 0) {    // the last send failed, wait a bit before trying again
        retryDelay--;
        return;
    }

    if (sendPending) {    // something changed and it hasn't been sent yet
        if (sendCAN_PDU_ChannelStatus() != HAL_OK) {    // sendPending stays set, so it is tried again
            ERROR_PRINT("Failed to send pdu channel status CAN message\n");
            retryDelay = STATUS_RETRY_CALLS;
        } else {
            sendPending = false;
            if (StatusPowerInverter == CHANNEL_STATUS_ON) {    // this message told the VCU the inverter is on
                inverterOnSent = true;
            }
        }
    }
}

// Turning on one load per call keeps the inrush currents from adding up
void loadChannelsService(void)
{
    uint32_t primask = lockChannels();
    for (int channel = 0; channel < NUM_PDU_CHANNELS; channel++) {
        if (shouldPinBeHigh(channel) && !loadChannelIsDriven(channel)) {    // should be on but its pin is still low
            writePin(channel, GPIO_PIN_SET);
            break;    // the next one waits for the next call, 20 ms later
        }
    }
    unlockChannels(primask);

    publishStatus();
}

bool loadChannelIsRequested(PDU_Channels_t channel)
{
    return (channel < NUM_PDU_CHANNELS) && requested[channel];
}

bool loadChannelIsDriven(PDU_Channels_t channel)
{
    return (channel < NUM_PDU_CHANNELS) && (LOAD_CHANNELS[channel].port->ODR & LOAD_CHANNELS[channel].pin);    // what the pin is set to
}

uint8_t loadChannelGetInhibits(PDU_Channels_t channel)
{
    return (channel < NUM_PDU_CHANNELS) ? inhibits[channel] : 0;
}

uint8_t loadChannelsGetShedLevel(void)
{
    return shedLevel;
}

bool loadChannelsGetCutoff(void)
{
    return cutoffActive;
}

bool loadChannelsInverterOnSent(void)
{
    return inverterOnSent;
}

uint32_t loadChannelsDrivenMask(void)
{
    uint32_t mask = 0;
    for (int channel = 0; channel < NUM_PDU_CHANNELS; channel++) {
        if (loadChannelIsDriven(channel)) {
            mask |= (1UL << channel);    // bit number = channel number
        }
    }
    return mask;
}
