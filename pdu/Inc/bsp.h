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

// Drive a load channel's switch input (BTS700x IN pin: high = output on).
// LOAD_ON/LOAD_OFF expand the *_CH alias to its MCU_IN_* name first, then LOAD_CH_WRITE pastes on _Pin/_GPIO_Port
#define LOAD_CH_WRITE(ch, state)    HAL_GPIO_WritePin(ch##_GPIO_Port, ch##_Pin, (state))
#define LOAD_ON(ch)                 LOAD_CH_WRITE(ch, GPIO_PIN_SET)
#define LOAD_OFF(ch)                LOAD_CH_WRITE(ch, GPIO_PIN_RESET)

#define PUMP_1_EN               LOAD_ON(PUMP_1_CH)         // enabled in cooling.c coolingOn()
#define PUMP_1_DISABLE          LOAD_OFF(PUMP_1_CH)
#define PUMP_2_EN               LOAD_ON(PUMP_2_CH)         // enabled in cooling.c coolingOn()
#define PUMP_2_DISABLE          LOAD_OFF(PUMP_2_CH)
#define RADIATOR_1_EN           LOAD_ON(RADIATOR_1_CH)     // enabled in cooling.c coolingOn()
#define RADIATOR_1_DISABLE      LOAD_OFF(RADIATOR_1_CH)
#define RADIATOR_2_EN           LOAD_ON(RADIATOR_2_CH)     // enabled in cooling.c coolingOn()
#define RADIATOR_2_DISABLE      LOAD_OFF(RADIATOR_2_CH)
#define DCDC_FANS_EN            LOAD_ON(DCDC_FANS_CH)      // TODO: not enabled by firmware, needs assigning
#define DCDC_FANS_DISABLE       LOAD_OFF(DCDC_FANS_CH)
#define ACC_FANS_1_EN           LOAD_ON(ACC_FANS_1_CH)     // enabled in cooling.c coolingOn()
#define ACC_FANS_1_DISABLE      LOAD_OFF(ACC_FANS_1_CH)
#define ACC_FANS_2_EN           LOAD_ON(ACC_FANS_2_CH)     // enabled in cooling.c coolingOn()
#define ACC_FANS_2_DISABLE      LOAD_OFF(ACC_FANS_2_CH)
#define ACC_FANS_3_EN           LOAD_ON(ACC_FANS_3_CH)     // enabled in cooling.c coolingOn()
#define ACC_FANS_3_DISABLE      LOAD_OFF(ACC_FANS_3_CH)
#define VCU_EN                  LOAD_ON(VCU_CH)            // enabled in controlStateMachine.c turnBoardsOn()
#define VCU_DISABLE             LOAD_OFF(VCU_CH)
#define BMU_EN                  LOAD_ON(BMU_CH)            // enabled in controlStateMachine.c turnBoardsOn()
#define BMU_DISABLE             LOAD_OFF(BMU_CH)
#define INVERTER_EN             LOAD_ON(INVERTER_CH)       // enabled in controlStateMachine.c motorsOn()
#define INVERTER_DISABLE        LOAD_OFF(INVERTER_CH)
#define MOTEC_EN                LOAD_ON(MOTEC_CH)          // enabled in controlStateMachine.c turnBoardsOn()
#define MOTEC_DISABLE           LOAD_OFF(MOTEC_CH)
#define BRAKE_LIGHT_ENABLE      LOAD_ON(BRAKE_LIGHT_CH)    // enabled in brakeLight.c on brake pressure
#define BRAKE_LIGHT_DISABLE     LOAD_OFF(BRAKE_LIGHT_CH)
#define TRANSPONDER_EN          LOAD_ON(TRANSPONDER_CH)    // enabled in controlStateMachine.c turnBoardsOn()
#define TRANSPONDER_DISABLE     LOAD_OFF(TRANSPONDER_CH)
#define LAP_BEACON_EN           LOAD_ON(LAP_BEACON_CH)     // TODO: not enabled by firmware (CLI only), needs assigning
#define LAP_BEACON_DISABLE      LOAD_OFF(LAP_BEACON_CH)
#define RADIO_EN                LOAD_ON(RADIO_CH)          // TODO: not enabled by firmware, needs assigning
#define RADIO_DISABLE           LOAD_OFF(RADIO_CH)
#define SPARE_MC6_EN            LOAD_ON(SPARE_MC6_CH)      // spare, not used by firmware
#define SPARE_MC6_DISABLE       LOAD_OFF(SPARE_MC6_CH)
#define SPARE_MC7_EN            LOAD_ON(SPARE_MC7_CH)      // spare, not used by firmware
#define SPARE_MC7_DISABLE       LOAD_OFF(SPARE_MC7_CH)
#define SPARE_MC8_EN            LOAD_ON(SPARE_MC8_CH)      // spare, not used by firmware
#define SPARE_MC8_DISABLE       LOAD_OFF(SPARE_MC8_CH)
#define SPARE_LC5_EN            LOAD_ON(SPARE_LC5_CH)      // spare, not used by firmware
#define SPARE_LC5_DISABLE       LOAD_OFF(SPARE_LC5_CH)
#define SPARE_LC6_EN            LOAD_ON(SPARE_LC6_CH)      // spare, not used by firmware
#define SPARE_LC6_DISABLE       LOAD_OFF(SPARE_LC6_CH)
#define SPARE_LC7_EN            LOAD_ON(SPARE_LC7_CH)      // spare, not used by firmware
#define SPARE_LC7_DISABLE       LOAD_OFF(SPARE_LC7_CH)
#define SPARE_LC8_EN            LOAD_ON(SPARE_LC8_CH)      // spare, not used by firmware
#define SPARE_LC8_DISABLE       LOAD_OFF(SPARE_LC8_CH)

// Set to 0 to keep the accumulator fans off: automatic cooling, CLI and CAN channel commands can't turn them on.
// Radiators and pumps are unaffected
#define ACC_FANS_ALLOWED (1)
#if !ACC_FANS_ALLOWED
#undef ACC_FANS_1_EN
#undef ACC_FANS_2_EN
#undef ACC_FANS_3_EN
#define ACC_FANS_1_EN ACC_FANS_1_DISABLE
#define ACC_FANS_2_EN ACC_FANS_2_DISABLE
#define ACC_FANS_3_EN ACC_FANS_3_DISABLE
#endif

// charge stat (2), temp alert
/* See Table 2 in BQ24650RVAT's datasheet for logic */
#define READ_CHARGE_STAT_1 (HAL_GPIO_ReadPin(CHG_STAT1_GPIO_Port, CHG_STAT1_Pin))
#define READ_CHARGE_STAT_2 (HAL_GPIO_ReadPin(CHG_STAT2_GPIO_Port, CHG_STAT2_Pin))
#define READ_TEMP_ALERT_PIN (HAL_GPIO_ReadPin(TEMP_ALERT_GPIO_Port, TEMP_ALERT_Pin))

// LM74930 power path controllers: the MCU pin turns an NMOS on that pulls the controller's EN low (path open)
#define LIPO_PATH_DISCONNECT    HAL_GPIO_WritePin(MCU_BAT_DISC_GPIO_Port, MCU_BAT_DISC_Pin, GPIO_PIN_SET)
#define LIPO_PATH_CONNECT       HAL_GPIO_WritePin(MCU_BAT_DISC_GPIO_Port, MCU_BAT_DISC_Pin, GPIO_PIN_RESET)
#define DCDC_PATH_DISCONNECT    HAL_GPIO_WritePin(MCU_DCDC_PATH_OFF_GPIO_Port, MCU_DCDC_PATH_OFF_Pin, GPIO_PIN_SET)
#define DCDC_PATH_CONNECT       HAL_GPIO_WritePin(MCU_DCDC_PATH_OFF_GPIO_Port, MCU_DCDC_PATH_OFF_Pin, GPIO_PIN_RESET)
#define READ_LIPO_PATH_DISCONNECTED (HAL_GPIO_ReadPin(MCU_BAT_DISC_GPIO_Port, MCU_BAT_DISC_Pin) == GPIO_PIN_SET)
#define READ_DCDC_PATH_DISCONNECTED (HAL_GPIO_ReadPin(MCU_DCDC_PATH_OFF_GPIO_Port, MCU_DCDC_PATH_OFF_Pin) == GPIO_PIN_SET)
// *FLT outputs are open drain, low = fault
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
