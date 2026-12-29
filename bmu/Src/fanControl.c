/**
  *****************************************************************************
  * @file    fanControl.c
  * @author  Richard Matthews
  * @brief   Module controlling battery pack fans.
  * @details The battery pack contains an array of fans to cool the battery.
  * The BMU controls the fans based on the temperature of the battery cells,
  * turning them on as the cells heat up and increasing the fan speed
  * proportional to temeprature.
  ******************************************************************************
  */

#include "bsp.h"
#include "fanControl.h"
#include "bmu_can.h"
#include "batteries.h"
#include "debug.h"
#include "controlStateMachine.h"
#include "state_machine.h"

#define FAN_OFF_TEMP 25
#define FAN_PEAK_TEMP 35
// Fans need pwm of 25 kHz, so we set timer to have 10 MHz freq, and 400 period
#define FAN_MAX_DUTY_PERCENT 1.0
#define FAN_ON_DUTY_PERCENT 0.2
#define FAN_PERIOD_COUNT 400
#define FAN_TASK_PERIOD_MS 1000

#define NUM_ACC_FANS 5
#define FAN_RPM_NOT_MEASURED (-1.0f)
#define PDU_CHANNELS_MAX_AGE_MS 3000 // The PDU sends PDU_Channel_Diag every second

// The PDU load channel that powers each fan, as its bit in PDU_Channel_On_Mask. From PDU_Channels_t in
// pdu/Inc/loadSensor.h on the PDU_2027 branch, so update this if that list changes
static const uint8_t FAN_PDU_CHANNEL[NUM_ACC_FANS] = {
  5,  // Fan 1: ACC_Fans_Channel_1 (HC6)
  5,  // Fan 2: ACC_Fans_Channel_1 (HC6)
  6,  // Fan 3: ACC_Fans_Channel_2 (HC7)
  6,  // Fan 4: ACC_Fans_Channel_2 (HC7)
  11, // Fan 5: ACC_Fans_Channel_3 (MC5)
};

static volatile uint32_t pduChannelOnMask = 0;
static volatile uint32_t pduChannelsTick = 0;
static volatile bool pduChannelsReceived = false;

// Toggled by the dash cooling button. It can only add cooling: when off, the fans follow the cell temperature as usual
static volatile bool fansForcedOn = false;

// Called from the CAN receive interrupt, fanTask applies it within FAN_TASK_PERIOD_MS
void fanToggleForcedOnISR(void)
{
  fansForcedOn = !fansForcedOn;
  DEBUG_PRINT_ISR("Cooling button: fans forced %s\n", fansForcedOn ? "on" : "off");
}

// Called from the CAN receive interrupt
void fanPduChannelsReceivedISR(uint32_t channelOnMask)
{
  pduChannelOnMask = channelOnMask;
  pduChannelsTick = xTaskGetTickCountFromISR();
  pduChannelsReceived = true;
}

/**
 * Whether the PDU is powering a fan. The PDU turns the fans off by itself (e.g. motors off or load shedding), so a
 * stopped fan is only broken if this is true
 *
 * @param[in] fan 0 to 4, for FanTach_1 to FanTach_5
 * @return false as well if the PDU hasn't told us lately
 */
static bool fanHasPower(int fan)
{
  const uint32_t lastTick = pduChannelsTick; // Read before the current tick, as the interrupt can update it
  if (!pduChannelsReceived || xTaskGetTickCount() - lastTick > pdMS_TO_TICKS(PDU_CHANNELS_MAX_AGE_MS)) {
    return false;
  }
  return (pduChannelOnMask & (1UL << FAN_PDU_CHANNEL[fan])) != 0;
}

/**
 * TODO: start the tach timers. Input capture on rising edges and the interrupts are already set up in the .ioc
 * - FanTach_1 is FAN_TACH_1_TIM_HANDLE channel 3, FanTach_2 to 5 are FAN_TACH_2_5_TIM_HANDLE channels 1 to 4 (bsp.h)
 * - Call HAL_TIM_IC_Start_IT for each one, then count the pulses in HAL_TIM_IC_CaptureCallback (the BMU has none yet)
 */
static void startFanTachs(void)
{
}

/**
 * TODO: turn a fan's tach pulses into RPM: pulses per second * 60 / pulses per revolution
 * - Confirm the fan model with Tractive first. Notion lists the Sanyo Denki 9HVA0612P1J001 (24800 RPM at full speed).
 *   Sanyo fans normally give 2 pulses per revolution
 * - Count pulses over a second instead of timing one: the timers are 16 bit at 1 MHz, so they wrap every 65.5 ms
 *
 * @param[in] fan 0 to 4, for FanTach_1 to FanTach_5
 */
static float getFanRpm(int fan)
{
  (void)fan;
  return FAN_RPM_NOT_MEASURED;
}

/**
 * TODO: the RPM a healthy fan runs at for a PWM duty, from the datasheet or a test. All 5 fans share one PWM signal
 *
 * @param[in] dutyPercent 0 to 100
 */
static float getExpectedFanRpm(float dutyPercent)
{
  (void)dutyPercent;
  return FAN_RPM_NOT_MEASURED;
}

/**
 * Check that each powered fan runs at the speed we command. Called every FAN_TASK_PERIOD_MS
 */
static void checkFanSpeeds(float dutyPercent)
{
  const float expectedRpm = getExpectedFanRpm(dutyPercent);

  for (int fan = 0; fan < NUM_ACC_FANS; fan++) {
    const float rpm = getFanRpm(fan);
    if (!fanHasPower(fan) || rpm == FAN_RPM_NOT_MEASURED || expectedRpm == FAN_RPM_NOT_MEASURED) {
      continue;
    }

    // TODO: warn if rpm is too far from expectedRpm. Only a warning DTC, never a fault
    // - Fans take a few seconds to change speed, so wait after the duty changes or the fan gets power
    // - Send it once, not every second. Pick a DTC number that no other branch uses
  }
}

uint32_t calculateFanPeriod()
{
  // Full fan while charging
  if (fsmGetState(&fsmHandle) == STATE_Charging || fsmGetState(&fsmHandle) == STATE_Balancing) {
    /*DEBUG_PRINT("Charging fans\n");*/
    return FAN_PERIOD_COUNT*FAN_MAX_DUTY_PERCENT;
  }

  if (fansForcedOn) {
    return FAN_PERIOD_COUNT*FAN_MAX_DUTY_PERCENT;
  }

  if (TempCellMax < FAN_OFF_TEMP) {
    return 0;
  }

  return map_range_float(TempCellMax, FAN_OFF_TEMP, FAN_PEAK_TEMP,
                      FAN_PERIOD_COUNT*FAN_ON_DUTY_PERCENT,
                      FAN_PERIOD_COUNT*FAN_MAX_DUTY_PERCENT);
}

HAL_StatusTypeDef fanInit()
{
  __HAL_TIM_SET_COMPARE(&FAN_HANDLE, TIM_CHANNEL_1, 0);

  if (HAL_TIM_PWM_Start(&FAN_HANDLE, TIM_CHANNEL_1) != HAL_OK)
  {
     ERROR_PRINT("Failed to start fan pwm timer\n");
     return HAL_ERROR;
  }

  startFanTachs();
  return HAL_OK;
}

HAL_StatusTypeDef setFan()
{
  uint32_t duty = calculateFanPeriod();

  __HAL_TIM_SET_COMPARE(&FAN_HANDLE, TIM_CHANNEL_1, duty);
  
  FanPeriod = duty * 100 / FAN_PERIOD_COUNT; // Percent, the CAN signal is only 8 bits
  sendCAN_BMU_FanPeriod();
  return HAL_OK;
}

/**
 * Task to control the battery box fans.
 */
void fanTask()
{
  if (fanInit() != HAL_OK) {
    ERROR_PRINT("Failed to init fans\n");
    Error_Handler();
  }

  TickType_t xLastWakeTime = xTaskGetTickCount();
  while (1) {
    setFan();
    checkFanSpeeds(FanPeriod);
    vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(FAN_TASK_PERIOD_MS));
  }
}
