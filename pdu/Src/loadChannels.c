/**
 *******************************************************************************
 * @file    loadChannels.c
 * @date    Dec 2026
 * @brief   Single owner of the 23 load switch inputs on the 2027 PDU. See loadChannels.h.
 *******************************************************************************
 */

#include "loadChannels.h"

#include "bsp.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "debug.h"
#include "pdu_can.h"

/*********************************************************************************************************************/
/*------------------------------------------------Channel hardware---------------------------------------------------*/
/*********************************************************************************************************************/
typedef struct {
    GPIO_TypeDef *port;
    uint16_t pin;
    uint8_t shedStage;      // 0 = never shed, 1 = shed first ... LOAD_SHED_MAX_LEVEL = shed last
    bool immediate;         // true = never waits for the turn-on spacing (see LOAD_TURN_ON_SPACING_MS)
} LoadChannelHw_t;

#define LOAD_PIN_OF(ch)     ch##_GPIO_Port, ch##_Pin
#define LOAD_PIN(ch)        LOAD_PIN_OF(ch)     // expands the *_CH alias (bsp.h) to its MCU_IN_* name before pasting

/*
 * Switch input pin and shed stage of every load.
 *
 * Shed order (first to go -> last to go): accumulator fans and spares, then radiator fans, then pumps.
 * The boards (VCU, BMU, Motec), the inverter, the brake light, the transponder, the lap beacon, the radio and the
 * DCDC fans are never shed: they only go off in the battery cut-off.
 * TODO(team): confirm this order against the cooling priorities of the car.
 *
 * The brake light is the only "immediate" load: it is a 3.5 A LED channel with no inrush to speak of, and it must
 * never wait behind another load that is being switched on.
 */
static const LoadChannelHw_t LOAD_CHANNEL_HW[NUM_PDU_CHANNELS] = {
    [Pump_1_Channel]      = { LOAD_PIN(PUMP_1_CH),       3U, false },
    [Pump_2_Channel]      = { LOAD_PIN(PUMP_2_CH),       3U, false },
    [Radiator_Channel_1]  = { LOAD_PIN(RADIATOR_1_CH),   2U, false },
    [Radiator_Channel_2]  = { LOAD_PIN(RADIATOR_2_CH),   2U, false },
    [DCDC_Fans_Channel]   = { LOAD_PIN(DCDC_FANS_CH),    0U, false },
    [ACC_Fans_Channel_1]  = { LOAD_PIN(ACC_FANS_1_CH),   1U, false },
    [ACC_Fans_Channel_2]  = { LOAD_PIN(ACC_FANS_2_CH),   1U, false },

    [VCU_Channel]         = { LOAD_PIN(VCU_CH),          0U, false },
    [BMU_Channel]         = { LOAD_PIN(BMU_CH),          0U, false },
    [INV_Channel]         = { LOAD_PIN(INVERTER_CH),     0U, false },
    [Motec_Channel]       = { LOAD_PIN(MOTEC_CH),        0U, false },
    [ACC_Fans_Channel_3]  = { LOAD_PIN(ACC_FANS_3_CH),   1U, false },
    [Spare_MC6_Channel]   = { LOAD_PIN(SPARE_MC6_CH),    1U, false },
    [Spare_MC7_Channel]   = { LOAD_PIN(SPARE_MC7_CH),    1U, false },
    [Spare_MC8_Channel]   = { LOAD_PIN(SPARE_MC8_CH),    1U, false },

    [Brake_Light_Channel] = { LOAD_PIN(BRAKE_LIGHT_CH),  0U, true  },
    [Transponder_Channel] = { LOAD_PIN(TRANSPONDER_CH),  0U, false },
    [Lap_Beacon_Channel]  = { LOAD_PIN(LAP_BEACON_CH),   0U, false },
    [Radio_Channel]       = { LOAD_PIN(RADIO_CH),        0U, false },
    [Spare_LC5_Channel]   = { LOAD_PIN(SPARE_LC5_CH),    1U, false },
    [Spare_LC6_Channel]   = { LOAD_PIN(SPARE_LC6_CH),    1U, false },
    [Spare_LC7_Channel]   = { LOAD_PIN(SPARE_LC7_CH),    1U, false },
    [Spare_LC8_Channel]   = { LOAD_PIN(SPARE_LC8_CH),    1U, false },
};

/*********************************************************************************************************************/
/*-----------------------------------------------------State---------------------------------------------------------*/
/*********************************************************************************************************************/
static volatile bool requested[NUM_PDU_CHANNELS];
static volatile uint8_t inhibits[NUM_PDU_CHANNELS];
static volatile uint8_t shedLevel = 0U;
// Start-up hold: nothing turns on until the power supervisor has looked at the battery (lvMeasure.c releases it)
static volatile bool cutoffActive = true;
// Turn-on spacing: when the last (non immediate) load was switched on, in HAL ticks (ms)
static volatile uint32_t lastTurnOnMs = 0U;
static volatile bool turnOnSeen = false;

/*
 * The request can come from the CAN receive interrupt (brake light) while a task is half way through an update,
 * so the read-modify-write of the state and the pin write are done with interrupts masked. It is a handful of
 * instructions. PRIMASK is used directly (not a FreeRTOS critical section) so this also works from interrupts and
 * before the scheduler has started.
 */
static inline uint32_t lockChannels(void)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    return primask;
}

static inline void unlockChannels(uint32_t primask)
{
    __set_PRIMASK(primask);
}

static inline bool channelValid(PDU_Channels_t channel)
{
    return ((int)channel >= 0) && (channel < NUM_PDU_CHANNELS);
}

// What the IN pin is being driven to right now, read back from the port's output register. No range check.
static inline bool pinIsHigh(uint32_t channel)
{
    return (LOAD_CHANNEL_HW[channel].port->ODR & LOAD_CHANNEL_HW[channel].pin) != 0U;
}

// What the pin should be if the inhibit reasons in ignoreMask were not there (and ignoring the turn-on spacing)
static inline bool wantedOnIgnoring(uint32_t channel, uint8_t ignoreMask)
{
    const LoadChannelHw_t *hw = &LOAD_CHANNEL_HW[channel];
    bool shed = (hw->shedStage != 0U) && (hw->shedStage <= shedLevel);

    return requested[channel] && ((inhibits[channel] & (uint8_t)~ignoreMask) == 0U) && !shed && !cutoffActive;
}

// What the pin should be, ignoring the turn-on spacing. Call with the lock held.
static inline bool wantedOnLocked(uint32_t channel)
{
    return wantedOnIgnoring(channel, 0U);
}

/*
 * Call with the lock held.
 *
 * Off is never delayed. On is spaced out: two loads are never switched on within LOAD_TURN_ON_SPACING_MS of each
 * other, so their inrush currents do not add up on the power path (the LM74930 short circuit trip is about 150 A,
 * one switch charging a board's input capacitors can already pull tens of amps for a millisecond). A load that has to
 * wait stays off here and is switched on by loadChannelsService() a few milliseconds later.
 */
static void applyChannelLocked(uint32_t channel)
{
    const LoadChannelHw_t *hw = &LOAD_CHANNEL_HW[channel];

    if (!wantedOnLocked(channel))
    {
        HAL_GPIO_WritePin(hw->port, hw->pin, GPIO_PIN_RESET);
        return;
    }
    if (pinIsHigh(channel))
    {
        return;
    }

    if (hw->immediate)
    {
        HAL_GPIO_WritePin(hw->port, hw->pin, GPIO_PIN_SET);
        return;
    }

    uint32_t now = HAL_GetTick();
    if (!turnOnSeen || ((uint32_t)(now - lastTurnOnMs) >= LOAD_TURN_ON_SPACING_MS))
    {
        HAL_GPIO_WritePin(hw->port, hw->pin, GPIO_PIN_SET);
        lastTurnOnMs = now;
        turnOnSeen = true;
    }
}

static void applyAllLocked(void)
{
    for (uint32_t channel = 0U; channel < NUM_PDU_CHANNELS; channel++)
    {
        applyChannelLocked(channel);
    }
}

/*********************************************************************************************************************/
/*---------------------------------------------------CAN status------------------------------------------------------*/
/*********************************************************************************************************************/
// Every StatusPower* signal uses the same value table (see the VAL_ lines in the DBC)
#define CH_STATUS_OFF           1
#define CH_STATUS_ON            2
#define CH_STATUS_OFF_TRIPPED   3   // "CHANNEL_OFF_FUSE_BLOWN": requested, but held off after the switch tripped
_Static_assert((StatusPowerVCU_CHANNEL_OFF == CH_STATUS_OFF) && (StatusPowerVCU_CHANNEL_ON == CH_STATUS_ON) &&
               (StatusPowerVCU_CHANNEL_OFF_FUSE_BLOWN == CH_STATUS_OFF_TRIPPED),
               "PDU_ChannelStatus value table changed in the DBC, update CH_STATUS_*");

#define STATUS_MUTEX_TIMEOUT_MS 20U
#define STATUS_RETRY_GAP_MS     100U    // after the CAN queue refused the message, for the periodic caller

static SemaphoreHandle_t statusMutex = NULL;
static bool statusEverSent = false;
static bool statusLastSentInverterOn = false;
static bool statusDirty = false;
static bool statusSendFailed = false;
static TickType_t statusSendFailTick = 0U;

// Only 14 of the 23 channels have a status signal in PDU_ChannelStatus. All 23 are in PDU_Channel_Diag as bitmasks.
// Returns true if the signal changed.
static bool setStatusSignal(PDU_Channels_t channel, int64_t value)
{
    volatile int64_t *signal = NULL;

    switch (channel)
    {
        case Pump_1_Channel:      signal = &StatusPowerCoolingPump1; break;
        case Pump_2_Channel:      signal = &StatusPowerCoolingPump2; break;
        case Radiator_Channel_1:  signal = &StatusPowerRadiator1; break;
        case Radiator_Channel_2:  signal = &StatusPowerRadiator2; break;
        case ACC_Fans_Channel_1:  signal = &StatusPowerAccFan1; break;
        case ACC_Fans_Channel_2:  signal = &StatusPowerAccFan2; break;
        case ACC_Fans_Channel_3:  signal = &StatusPowerAccFan3; break;
        case VCU_Channel:         signal = &StatusPowerVCU; break;
        case BMU_Channel:         signal = &StatusPowerBMU; break;
        case INV_Channel:         signal = &StatusPowerInverter; break;
        case Motec_Channel:       signal = &StatusPowerMotec; break;
        case Brake_Light_Channel: signal = &StatusPowerBrakeLight; break;
        case Transponder_Channel: signal = &StatusPowerTransponder; break;
        case Lap_Beacon_Channel:  signal = &StatusPowerLapBeacon; break;
        default: break;
    }

    if ((signal == NULL) || (*signal == value))
    {
        return false;
    }
    *signal = value;
    return true;
}

// channel must be valid
static int64_t channelStatus(uint32_t channel)
{
    if (!requested[channel])
    {
        return CH_STATUS_OFF;
    }
    // A load that is only off for a deliberate short power cycle (the inverter fault reset) is reported as on,
    // as it always has been: the VCU must not see that as the motor controllers being switched off.
    if (pinIsHigh(channel) || wantedOnIgnoring(channel, LOAD_INHIBIT_CYCLING))
    {
        return CH_STATUS_ON;
    }
    if ((inhibits[channel] & (LOAD_INHIBIT_TRIPPED | LOAD_INHIBIT_OVERCURRENT)) != 0U)
    {
        return CH_STATUS_OFF_TRIPPED;
    }
    return CH_STATUS_OFF;   // shed, battery cut-off, or not allowed
}

/*
 * PDU_ChannelStatus is sent on change, and it has to stay that way.
 *
 * The VCU (CAN_Msg_PDU_ChannelStatus_Callback in vcu/Src/canReceive.c) takes the first PDU_ChannelStatus with the
 * inverter on as "motor controllers are on", and after that takes EVERY PDU_ChannelStatus it receives as "motor
 * controllers are off" without looking at the inverter signal. So:
 *   - exactly one message when the inverter goes on, exactly one when it goes off,
 *   - nothing in between. Changes of other channels while the inverter is on are not sent until the inverter goes
 *     off (they are all in PDU_Channel_Diag, which is periodic).
 * With the inverter off, every change is sent.
 *
 * The StatusPower* signals are only written here, under the mutex, so what is sent is exactly what was decided on.
 */
static bool publishStatus(bool periodic)
{
    if ((statusMutex == NULL) || (xSemaphoreTake(statusMutex, pdMS_TO_TICKS(STATUS_MUTEX_TIMEOUT_MS)) != pdTRUE))
    {
        return false;   // another task is in the middle of it, the periodic call picks up anything left
    }

    for (uint32_t channel = 0U; channel < NUM_PDU_CHANNELS; channel++)
    {
        if (setStatusSignal((PDU_Channels_t)channel, channelStatus(channel)))
        {
            statusDirty = true;
        }
    }

    bool inverterOn = (StatusPowerInverter == CH_STATUS_ON);
    bool inverterChanged = !statusEverSent || (inverterOn != statusLastSentInverterOn);
    bool owed = false;

    if (inverterChanged || (statusDirty && !inverterOn))
    {
        TickType_t now = xTaskGetTickCount();

        if (periodic && statusSendFailed && ((now - statusSendFailTick) < pdMS_TO_TICKS(STATUS_RETRY_GAP_MS)))
        {
            // The queue refused it a moment ago (bus down or flooded). Every attempt blocks for 10 ms and prints an
            // error, so the 20 ms loop does not hammer it.
            owed = true;
        }
        else if (sendCAN_PDU_ChannelStatus() == HAL_OK)
        {
            statusEverSent = true;
            statusLastSentInverterOn = inverterOn;
            statusDirty = false;
            statusSendFailed = false;
        }
        else
        {
            statusSendFailed = true;
            statusSendFailTick = now;
            owed = true;    // still due, sent by a later call
        }
    }

    (void)xSemaphoreGive(statusMutex);
    return !owed;
}

bool loadChannelsPublishStatus(void)
{
    return publishStatus(false);
}

/*********************************************************************************************************************/
/*------------------------------------------------------API----------------------------------------------------------*/
/*********************************************************************************************************************/
void loadChannelsInit(void)
{
    uint32_t primask = lockChannels();
    for (uint32_t channel = 0U; channel < NUM_PDU_CHANNELS; channel++)
    {
        requested[channel] = false;
        inhibits[channel] = 0U;
    }
#if !ACC_FANS_ALLOWED
    inhibits[ACC_Fans_Channel_1] = LOAD_INHIBIT_NOT_ALLOWED;
    inhibits[ACC_Fans_Channel_2] = LOAD_INHIBIT_NOT_ALLOWED;
    inhibits[ACC_Fans_Channel_3] = LOAD_INHIBIT_NOT_ALLOWED;
#endif
    shedLevel = 0U;
    cutoffActive = true;
    turnOnSeen = false;
    applyAllLocked();
    unlockChannels(primask);

    if (statusMutex == NULL)
    {
        statusMutex = xSemaphoreCreateMutex();  // NULL only if the heap is gone: status is then just not published
    }
}

void loadChannelsService(void)
{
    uint32_t primask = lockChannels();
    uint32_t now = HAL_GetTick();
    if (!turnOnSeen || ((uint32_t)(now - lastTurnOnMs) >= LOAD_TURN_ON_SPACING_MS))
    {
        for (uint32_t channel = 0U; channel < NUM_PDU_CHANNELS; channel++)
        {
            if (wantedOnLocked(channel) && !pinIsHigh(channel))
            {
                HAL_GPIO_WritePin(LOAD_CHANNEL_HW[channel].port, LOAD_CHANNEL_HW[channel].pin, GPIO_PIN_SET);
                lastTurnOnMs = now;
                turnOnSeen = true;
                break;      // one load per call
            }
        }
    }
    unlockChannels(primask);

    (void)publishStatus(true);
}

bool loadChannelIsWaiting(PDU_Channels_t channel)
{
    if (!channelValid(channel))
    {
        return false;
    }

    uint32_t primask = lockChannels();
    bool waiting = wantedOnLocked((uint32_t)channel) && !pinIsHigh((uint32_t)channel);
    unlockChannels(primask);
    return waiting;
}

bool loadChannelReportsOn(PDU_Channels_t channel)
{
    if (!channelValid(channel))
    {
        return false;
    }

    uint32_t primask = lockChannels();
    bool reportsOn = (channelStatus((uint32_t)channel) == CH_STATUS_ON);
    unlockChannels(primask);
    return reportsOn;
}

void loadChannelSet(PDU_Channels_t channel, bool on)
{
    if (!channelValid(channel))
    {
        return;
    }

    uint32_t primask = lockChannels();
    requested[channel] = on;
    if (!on)
    {
        // Commanding a load off re-arms it after a trip (the switch latch itself resets once IN has been low
        // for 100 ms, tDELAY(LR/CR) in the BTS70xx datasheets)
        inhibits[channel] &= (uint8_t)~LOAD_INHIBIT_CLEARED_BY_OFF;
    }
    applyChannelLocked(channel);
    unlockChannels(primask);
}

bool loadChannelIsRequested(PDU_Channels_t channel)
{
    return channelValid(channel) && requested[channel];
}

bool loadChannelIsDriven(PDU_Channels_t channel)
{
    return channelValid(channel) && pinIsHigh(channel);
}

uint8_t loadChannelGetInhibits(PDU_Channels_t channel)
{
    return channelValid(channel) ? inhibits[channel] : 0U;
}

uint8_t loadChannelShedStage(PDU_Channels_t channel)
{
    return channelValid(channel) ? LOAD_CHANNEL_HW[channel].shedStage : 0U;
}

bool loadChannelIsShed(PDU_Channels_t channel)
{
    if (!channelValid(channel) || !requested[channel])
    {
        return false;
    }
    uint8_t stage = LOAD_CHANNEL_HW[channel].shedStage;
    return (stage != 0U) && (stage <= shedLevel);
}

void loadChannelSetInhibit(PDU_Channels_t channel, uint8_t reasons, bool active)
{
    if (!channelValid(channel))
    {
        return;
    }

    uint32_t primask = lockChannels();
    if (active)
    {
        inhibits[channel] |= reasons;
    }
    else
    {
        inhibits[channel] &= (uint8_t)~reasons;
    }
    applyChannelLocked(channel);
    unlockChannels(primask);
}

void loadChannelsSetShedLevel(uint8_t level)
{
    if (level > LOAD_SHED_MAX_LEVEL)
    {
        level = LOAD_SHED_MAX_LEVEL;
    }

    uint32_t primask = lockChannels();
    bool changed = (shedLevel != level);
    shedLevel = level;
    if (changed)
    {
        applyAllLocked();
    }
    unlockChannels(primask);
}

uint8_t loadChannelsGetShedLevel(void)
{
    return shedLevel;
}

void loadChannelsSetCutoff(bool active)
{
    uint32_t primask = lockChannels();
    bool changed = (cutoffActive != active);
    cutoffActive = active;
    if (changed)
    {
        applyAllLocked();
    }
    unlockChannels(primask);
}

bool loadChannelsGetCutoff(void)
{
    return cutoffActive;
}

uint32_t loadChannelsDrivenMask(void)
{
    uint32_t mask = 0U;
    for (uint32_t channel = 0U; channel < NUM_PDU_CHANNELS; channel++)
    {
        if (pinIsHigh(channel))
        {
            mask |= (1UL << channel);
        }
    }
    return mask;
}

uint32_t loadChannelsRequestedMask(void)
{
    uint32_t mask = 0U;
    for (uint32_t channel = 0U; channel < NUM_PDU_CHANNELS; channel++)
    {
        if (requested[channel])
        {
            mask |= (1UL << channel);
        }
    }
    return mask;
}
