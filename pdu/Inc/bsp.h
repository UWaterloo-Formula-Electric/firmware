#ifndef __BSP_H
#define __BSP_H

#include "boardTypes.h"
#include "main.h"
#include "can.h"
#include "tim.h"
#include "adc.h"
#include "usart.h"
#include "iwdg.h"
#include "stdbool.h"

#if IS_BOARD_F7
#include "stm32f7xx_hal.h"
#include "loadChannels.h"

#define STATS_TIM_HANDLE htim3      // For FreeRTOS
#define ADC_TIM_HANDLE htim6        // For ADC1 & ADC3 (acts as trigger source)
#define DEBUG_UART_HANDLE huart4
#define CAN_HANDLE hcan3
#define ADC1_HANDLE hadc1
#define ADC3_HANDLE hadc3
#define I2C_HANDLE hi2c1
#define IWDG_HANDLE hiwdg
#define DELAY_TIMER htim9
#define DELAY_TIMER_INSTANCE TIM9

#define DEBUG_BLUE_LED_PIN LED_B_Pin
#define DEBUG_BLUE_LED_PORT LED_B_GPIO_Port
#define DEBUG_YELLOW_LED_PIN LED_Y_Pin
#define DEBUG_YELLOW_LED_PORT LED_Y_GPIO_Port
#define ERROR_LED_PIN LED_R_Pin
#define ERROR_LED_PORT LED_R_GPIO_Port

#define CAN_ENABLED

/*
 * 2027 PDU load channel -> load assignment (from the load notes on the 2027 PDU schematic, LoadChannels.SchDoc)
 *
 * The 2027 board drives every load through a generic high-side switch input (MCU_IN_HCx / MCU_IN_MCx / MCU_IN_LCx).
 * Each load is assigned to a channel here, and the enable macros below are built on these.
 * Every channel is listed, including spares and loads the firmware does not switch yet.
 * If a load moves, update it here AND the channel order in loadSensor.h.
 *
 * The PWM column is the timer channel the pin can be muxed to. All of these pins are currently plain
 * GPIO outputs in CubeMX (on/off only); using PWM needs the pin reassigned to the timer in the .ioc.
 */
// High current: BTS7002-1EPP, single channel
#define PUMP_1_CH               MCU_IN_HC1      // HC1: Pump 1             PWM TIM3_CH1   -> J1-1
#define PUMP_2_CH               MCU_IN_HC2      // HC2: Pump 2             PWM TIM3_CH2   -> J1-2
#define RADIATOR_1_CH           MCU_IN_HC3      // HC3: Rad fan 1          PWM TIM3_CH3   -> J1-3
#define RADIATOR_2_CH           MCU_IN_HC4      // HC4: Rad fan 2          PWM TIM3_CH4   -> J1-4
#define DCDC_FANS_CH            MCU_IN_HC5      // HC5: DCDC stage 1+2 fans PWM TIM4_CH1  -> J1-5, J1-6
#define ACC_FANS_1_CH           MCU_IN_HC6      // HC6: Acc fans 1+2       PWM TIM4_CH2   -> J1-7, J1-8
#define ACC_FANS_2_CH           MCU_IN_HC7      // HC7: Acc fans 3+4       PWM TIM12_CH2  -> J1-9, J1-10
// Medium current: BTS7008-2EPA, dual channel
#define VCU_CH                  MCU_IN_MC1      // MC1: VCU                               -> J2-1
#define BMU_CH                  MCU_IN_MC2      // MC2: BMU + HVB                         -> J2-2
#define INVERTER_CH             MCU_IN_MC3      // MC3: Inverter                          -> J2-3
#define MOTEC_CH                MCU_IN_MC4      // MC4: Motec                             -> J2-4
#define ACC_FANS_3_CH           MCU_IN_MC5      // MC5: Acc fan 5          PWM TIM4_CH3   -> J2-5
#define SPARE_MC6_CH            MCU_IN_MC6      // MC6: Spare              PWM TIM4_CH4   -> J2-6
#define SPARE_MC7_CH            MCU_IN_MC7      // MC7: Spare              PWM TIM1_CH2   -> J2-7
#define SPARE_MC8_CH            MCU_IN_MC8      // MC8: Spare                             -> J2-8
// Low current: BTS7040-2EPA, dual channel
#define BRAKE_LIGHT_CH          MCU_IN_LC1      // LC1: Brake light                       -> J3-1
#define TRANSPONDER_CH          MCU_IN_LC2      // LC2: Transponder                       -> J3-2
#define LAP_BEACON_CH           MCU_IN_LC3      // LC3: Lap beacon                        -> J3-3
#define RADIO_CH                MCU_IN_LC4      // LC4: Radio board                       -> J3-4
#define SPARE_LC5_CH            MCU_IN_LC5      // LC5: Spare                             -> J3-5
#define SPARE_LC6_CH            MCU_IN_LC6      // LC6: Spare              PWM TIM9_CH1   -> J3-6
#define SPARE_LC7_CH            MCU_IN_LC7      // LC7: Spare              PWM TIM9_CH2   -> J3-7
#define SPARE_LC8_CH            MCU_IN_LC8      // LC8: Spare                             -> J3-8

// Loads are switched through the load channel manager (loadChannels.c), the only code that writes the MCU_IN_* pins
// (BTS70xx IN pin: high = output on). *_EN / *_DISABLE are REQUESTS: a load that is being shed, has tripped or is
// in the battery cut-off stays off until that is released, then it comes back by itself.
#define LOAD_ON(channel)        loadChannelSet((channel), true)
#define LOAD_OFF(channel)       loadChannelSet((channel), false)

#define PUMP_1_EN               LOAD_ON(Pump_1_Channel)         // enabled in cooling.c coolingOn()
#define PUMP_1_DISABLE          LOAD_OFF(Pump_1_Channel)
#define PUMP_2_EN               LOAD_ON(Pump_2_Channel)         // enabled in cooling.c coolingOn()
#define PUMP_2_DISABLE          LOAD_OFF(Pump_2_Channel)
#define RADIATOR_1_EN           LOAD_ON(Radiator_Channel_1)     // enabled in cooling.c coolingOn()
#define RADIATOR_1_DISABLE      LOAD_OFF(Radiator_Channel_1)
#define RADIATOR_2_EN           LOAD_ON(Radiator_Channel_2)     // enabled in cooling.c coolingOn()
#define RADIATOR_2_DISABLE      LOAD_OFF(Radiator_Channel_2)
#define DCDC_FANS_EN            LOAD_ON(DCDC_Fans_Channel)      // enabled in canReceive.c when the BMU says HV is on
#define DCDC_FANS_DISABLE       LOAD_OFF(DCDC_Fans_Channel)
#define ACC_FANS_1_EN           LOAD_ON(ACC_Fans_Channel_1)     // enabled in cooling.c coolingOn()
#define ACC_FANS_1_DISABLE      LOAD_OFF(ACC_Fans_Channel_1)
#define ACC_FANS_2_EN           LOAD_ON(ACC_Fans_Channel_2)     // enabled in cooling.c coolingOn()
#define ACC_FANS_2_DISABLE      LOAD_OFF(ACC_Fans_Channel_2)
#define ACC_FANS_3_EN           LOAD_ON(ACC_Fans_Channel_3)     // enabled in cooling.c coolingOn()
#define ACC_FANS_3_DISABLE      LOAD_OFF(ACC_Fans_Channel_3)
#define VCU_EN                  LOAD_ON(VCU_Channel)            // enabled in controlStateMachine.c turnBoardsOn()
#define VCU_DISABLE             LOAD_OFF(VCU_Channel)
#define BMU_EN                  LOAD_ON(BMU_Channel)            // enabled in controlStateMachine.c turnBoardsOn()
#define BMU_DISABLE             LOAD_OFF(BMU_Channel)
#define INVERTER_EN             LOAD_ON(INV_Channel)            // enabled in controlStateMachine.c motorsOn()
#define INVERTER_DISABLE        LOAD_OFF(INV_Channel)
#define MOTEC_EN                LOAD_ON(Motec_Channel)          // enabled in controlStateMachine.c turnBoardsOn()
#define MOTEC_DISABLE           LOAD_OFF(Motec_Channel)
#define BRAKE_LIGHT_ENABLE      LOAD_ON(Brake_Light_Channel)    // enabled in brakeLight.c on brake pressure
#define BRAKE_LIGHT_DISABLE     LOAD_OFF(Brake_Light_Channel)
#define TRANSPONDER_EN          LOAD_ON(Transponder_Channel)    // enabled in controlStateMachine.c turnBoardsOn()
#define TRANSPONDER_DISABLE     LOAD_OFF(Transponder_Channel)
#define LAP_BEACON_EN           LOAD_ON(Lap_Beacon_Channel)     // enabled in controlStateMachine.c turnBoardsOn()
#define LAP_BEACON_DISABLE      LOAD_OFF(Lap_Beacon_Channel)
#define RADIO_EN                LOAD_ON(Radio_Channel)          // enabled in controlStateMachine.c turnBoardsOn()
#define RADIO_DISABLE           LOAD_OFF(Radio_Channel)
#define SPARE_MC6_EN            LOAD_ON(Spare_MC6_Channel)      // spare, not used by firmware
#define SPARE_MC6_DISABLE       LOAD_OFF(Spare_MC6_Channel)
#define SPARE_MC7_EN            LOAD_ON(Spare_MC7_Channel)      // spare, not used by firmware
#define SPARE_MC7_DISABLE       LOAD_OFF(Spare_MC7_Channel)
#define SPARE_MC8_EN            LOAD_ON(Spare_MC8_Channel)      // spare, not used by firmware
#define SPARE_MC8_DISABLE       LOAD_OFF(Spare_MC8_Channel)
#define SPARE_LC5_EN            LOAD_ON(Spare_LC5_Channel)      // spare, not used by firmware
#define SPARE_LC5_DISABLE       LOAD_OFF(Spare_LC5_Channel)
#define SPARE_LC6_EN            LOAD_ON(Spare_LC6_Channel)      // spare, not used by firmware
#define SPARE_LC6_DISABLE       LOAD_OFF(Spare_LC6_Channel)
#define SPARE_LC7_EN            LOAD_ON(Spare_LC7_Channel)      // spare, not used by firmware
#define SPARE_LC7_DISABLE       LOAD_OFF(Spare_LC7_Channel)
#define SPARE_LC8_EN            LOAD_ON(Spare_LC8_Channel)      // spare, not used by firmware
#define SPARE_LC8_DISABLE       LOAD_OFF(Spare_LC8_Channel)

// Set to 0 to keep the accumulator fans off: the load channel manager then refuses to turn them on, whoever asks
// (automatic cooling, CLI, anything else). Radiators and pumps are unaffected
#define ACC_FANS_ALLOWED (1)

// BQ25756 charger (U401). STAT1/STAT2, PG and INT are open drain with 10k pull-ups to 3V3.
// MCU_CHG_EN high lets the charger run (Q405 pulls CE low). The firmware keeps it low at all times, on purpose:
// the charger output goes through F401 straight onto LIPO_IN, around the LiPo ideal diode. LIPO_IN is the GLVMS
// output, which also feeds the shutdown circuit, so a running charger could keep the shutdown circuit powered with
// the GLVMS off. The single pole GLVMS relies on that never happening. The plan for the 2027 car is F401 left out
// of its holder and the LiPo charged off the car. Charging on the car needs a hardware interlock with the GLVMS
// first, firmware alone must not enable it.
#define CHARGER_DISABLE     HAL_GPIO_WritePin(MCU_CHG_EN_GPIO_Port, MCU_CHG_EN_Pin, GPIO_PIN_RESET)
#define READ_CHARGER_ENABLED (HAL_GPIO_ReadPin(MCU_CHG_EN_GPIO_Port, MCU_CHG_EN_Pin) == GPIO_PIN_SET)
#define READ_CHARGE_STAT_1 (HAL_GPIO_ReadPin(CHG_STAT1_GPIO_Port, CHG_STAT1_Pin))
#define READ_CHARGE_STAT_2 (HAL_GPIO_ReadPin(CHG_STAT2_GPIO_Port, CHG_STAT2_Pin))
#define READ_TEMP_ALERT_PIN (HAL_GPIO_ReadPin(TEMP_ALERT_GPIO_Port, TEMP_ALERT_Pin))

// LM74930 power path controllers: the MCU pin turns an NMOS on that pulls the controller's EN low (path open).
// MCU_BAT_DISC has 47 uF on that NMOS gate (C220): the LiPo path opens roughly 20-110 ms after the pin goes high and
// stays open for seconds after the MCU has lost power. With no DCDC, setting it kills the whole board, so only the
// power supervisor (lvMeasure.c) and the "path" CLI command may touch it.
// MCU_DCDC_PATH_OFF has no capacitor (immediate) and is only a bench test switch.
#define LIPO_PATH_DISCONNECT    HAL_GPIO_WritePin(MCU_BAT_DISC_GPIO_Port, MCU_BAT_DISC_Pin, GPIO_PIN_SET)
#define LIPO_PATH_CONNECT       HAL_GPIO_WritePin(MCU_BAT_DISC_GPIO_Port, MCU_BAT_DISC_Pin, GPIO_PIN_RESET)
#define DCDC_PATH_DISCONNECT    HAL_GPIO_WritePin(MCU_DCDC_PATH_OFF_GPIO_Port, MCU_DCDC_PATH_OFF_Pin, GPIO_PIN_SET)
#define DCDC_PATH_CONNECT       HAL_GPIO_WritePin(MCU_DCDC_PATH_OFF_GPIO_Port, MCU_DCDC_PATH_OFF_Pin, GPIO_PIN_RESET)
#define READ_LIPO_PATH_DISCONNECTED (HAL_GPIO_ReadPin(MCU_BAT_DISC_GPIO_Port, MCU_BAT_DISC_Pin) == GPIO_PIN_SET)
#define READ_DCDC_PATH_DISCONNECTED (HAL_GPIO_ReadPin(MCU_DCDC_PATH_OFF_GPIO_Port, MCU_DCDC_PATH_OFF_Pin) == GPIO_PIN_SET)
// *FLT outputs are open drain with 10k pull-ups to 3V3, low = undervoltage, overvoltage, overcurrent or short circuit.
// Each controller is powered from its own input, so FLT reads high (no fault) when that input is at 0 V.
#define READ_LIPO_FLT_PIN   (HAL_GPIO_ReadPin(LIPO_FLT_N_GPIO_Port, LIPO_FLT_N_Pin))
#define READ_DCDC_FLT_PIN   (HAL_GPIO_ReadPin(DCDC_FLT_N_GPIO_Port, DCDC_FLT_N_Pin))

/*********** For NUCLEO! ***********/
#elif IS_BOARD_NUCLEO_F7
#include "stm32f7xx_hal.h"

#define DEBUG_UART_HANDLE huart3
#define CAN_HANDLE hcan1
#define STATS_TIM_HANDLE htim3
#define ADC_HANDLE hadc3
#define IWDG_HANDLE hiwdg
#define DEBUG_LED_PIN LD2_Pin
#define DEBUG_LED_PORT LD2_GPIO_Port
#define ERROR_LED_PIN LD3_Pin
#define ERROR_LED_PORT LD3_GPIO_Port

//#define CAN_ENABLED
// asm"nop" means no operation (used as placeholder)
#define FAN_BATT_ENABLE		asm("NOP")
#define FAN_BATT_DISABLE 	asm("NOP")
#define FAN_LEFT_ENABLE		asm("NOP")
#define FAN_LEFT_DISABLE	asm("NOP")
#define FAN_RIGHT_ENABLE	asm("NOP")
#define FAN_RIGHT_DISABLE	asm("NOP")

#define PUMP_LEFT_ENABLE	asm("NOP")
#define PUMP_LEFT_DISABLE	asm("NOP")
#define PUMP_RIGHT_ENABLE	asm("NOP")
#define PUMP_RIGHT_DISABLE	asm("NOP")

#define MC_ENABLE		asm("NOP")
#define MC_DISABLE		asm("NOP")
#define MC_RIGHT_ENABLE		asm("NOP")
#define MC_RIGHT_DISABLE	asm("NOP")

#define TELEMETRY_ENABLE 	asm("NOP")
#define TELEMETRY_DISABLE 	asm("NOP")

#define AUX_ENABLE 			asm("NOP")
#define AUX_DISABLE 		asm("NOP")

#define DC_POWER_DISABLE 	asm("NOP")
#define DC_POWER_ENABLE		asm("NOP")

#define BRAKE_LIGHT_ENABLE 	asm("NOP")
#define BRAKE_LIGHT_DISABLE	asm("NOP")


#define WSB_ENABLE 	asm("NOP")
#define WSB_DISABLE	asm("NOP") 
#define BMU_ENABLE 	asm("NOP")
#define BMU_DISABLE asm("NOP")
#define VCU_ENABLE 	asm("NOP")
#define VCU_DISABLE asm("NOP")
#define DCU_ENABLE 	asm("NOP")
#define DCU_DISABLE	asm("NOP")


#else

#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)
#pragma message "BOARD_TYPE_NUCLEO_F7: " #BOARD_TYPE_NUCLEO_F7
#error Compiling for unkown board type

#endif

// Comment out to remove debug printing
#define DEBUG_ON

// Comment out to remove error printing
#define ERROR_PRINT_ON

// Comment out to disable CLI printing
// To completely disable CLI, also remove call to uartStartReceiving
#define CONSOLE_PRINT_ON

#endif /* __BSP_H */
