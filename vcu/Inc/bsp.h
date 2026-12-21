#ifndef __BSP_H
#define __BSP_H

#include "boardTypes.h"
#include "main.h"
#include "can.h"
#include "tim.h"
#include "iwdg.h"
#include <stdbool.h>
#include "usart.h"

#if IS_BOARD_F7
#include "stm32f7xx_hal.h"
#include "adc.h"
#include "i2c.h"

/*
 * 2027 VCU (STM32F767VIT6). Pin labels in main.h match the schematic net names;
 * this file maps them to the names the application code uses.
 */

/* ---------------------------------------------------------------- Peripheral handles */
#define STATS_TIM_HANDLE htim7          // FreeRTOS run-time stats (prescaler set in common/Src/debug.c)
#define ADC_TIM_HANDLE htim6            // ADC1 trigger (TRGO)
#define ADC_HANDLE hadc1                // 11-ch scan, see ADC_Indices_t in brakeAndThrottle.h
#define DEBUG_UART_HANDLE huart4        // PC10 TX / PC11 RX, debug header J4
#define PI_UART_HANDLE huart1           // PA9 TX / PA10 RX, Raspberry Pi header, 115200
#define CAN_HANDLE hcan3                // PB3/PB4 -> SN65HVD234
#define EEPROM_I2C_HANDLE hi2c1         // PB8/PB9 -> AT24C16C
#define IWDG_HANDLE hiwdg

/* Wheel speed input capture, 1 MHz tick on both timers (TIM3 on APB1 /100, TIM1 on APB2 /200) */
#define WS_REAR_TIM_HANDLE htim3        // CH1 = RR (WS_Sensors_1, PA6), CH2 = RL (WS_Sensors_2, PA7)
#define WS_FRONT_TIM_HANDLE htim1       // CH1 = FR (WS_Sensors_3, PE9), CH2 = FL (WS_Sensors_4, PE11)
#define WS_RR_TIM_CHANNEL TIM_CHANNEL_1
#define WS_RL_TIM_CHANNEL TIM_CHANNEL_2
#define WS_FR_TIM_CHANNEL TIM_CHANNEL_1
#define WS_FL_TIM_CHANNEL TIM_CHANNEL_2
#define WS_TIMER_TICK_HZ 1000000U

/* ADC reference: VREF+ is a 2.5 V REF3425 (VDDA is 3.3 V) */
#define VCU_ADC_VREF_V 2.5f

/* ---------------------------------------------------------------- Debug LEDs */
#define DEBUG_LED_PIN LED_B_Pin
#define DEBUG_LED_PORT LED_B_GPIO_Port
#define ERROR_LED_PIN LED_R_Pin
#define ERROR_LED_PORT LED_R_GPIO_Port
#define WARN_LED_PIN LED_Y_Pin
#define WARN_LED_PORT LED_Y_GPIO_Port

/* ---------------------------------------------------------------- Dash buttons (active low) */
#define HV_TOGGLE_BUTTON_PIN            BTN_HV_SNS_Pin
#define HV_TOGGLE_BUTTON_PORT           BTN_HV_SNS_GPIO_Port
#define EM_TOGGLE_BUTTON_PIN            BTN_EM_SNS_Pin
#define EM_TOGGLE_BUTTON_PORT           BTN_EM_SNS_GPIO_Port
#define TC_TOGGLE_BUTTON_PIN            BTN_TC_SNS_Pin
#define TC_TOGGLE_BUTTON_PORT           BTN_TC_SNS_GPIO_Port
#define ENDURANCE_TOGGLE_BUTTON_PIN     BTN_ENDUR_SNS_Pin
#define ENDURANCE_TOGGLE_BUTTON_PORT    BTN_ENDUR_SNS_GPIO_Port
#define REGEN_TOGGLE_BUTTON_PIN         BTN_REGEN_SNS_Pin
#define REGEN_TOGGLE_BUTTON_PORT        BTN_REGEN_SNS_GPIO_Port
#define COOLING_TOGGLE_BUTTON_PIN       BTN_COOLING_SNS_Pin
#define COOLING_TOGGLE_BUTTON_PORT      BTN_COOLING_SNS_GPIO_Port

/* Onboard debug buttons BUT1-3 (SW2-SW4) */
#define DEBUG_BUTTON_1_PIN              BUT1_Pin
#define DEBUG_BUTTON_1_PORT             BUT1_GPIO_Port
#define DEBUG_BUTTON_2_PIN              BUT2_Pin
#define DEBUG_BUTTON_2_PORT             BUT2_GPIO_Port
#define DEBUG_BUTTON_3_PIN              BUT3_Pin
#define DEBUG_BUTTON_3_PORT             BUT3_GPIO_Port

/* ---------------------------------------------------------------- Button LEDs (cooling has none) */
#define HV_LED_Pin                      BTN_HV_EN_Pin
#define HV_LED_GPIO_Port                BTN_HV_EN_GPIO_Port
#define EM_LED_Pin                      BTN_EM_EN_Pin
#define EM_LED_GPIO_Port                BTN_EM_EN_GPIO_Port
#define TC_LED_Pin                      BTN_TC_EN_Pin
#define TC_LED_GPIO_Port                BTN_TC_EN_GPIO_Port
#define ENDURANCE_LED_Pin               BTN_ENDUR_EN_Pin
#define ENDURANCE_LED_GPIO_Port         BTN_ENDUR_EN_GPIO_Port
#define REGEN_LED_Pin                   BTN_REGEN_EN_Pin
#define REGEN_LED_GPIO_Port             BTN_REGEN_EN_GPIO_Port

#define HV_LED_ON HAL_GPIO_WritePin(HV_LED_GPIO_Port, HV_LED_Pin, GPIO_PIN_SET);
#define HV_LED_OFF HAL_GPIO_WritePin(HV_LED_GPIO_Port, HV_LED_Pin, GPIO_PIN_RESET);
#define EM_LED_ON HAL_GPIO_WritePin(EM_LED_GPIO_Port, EM_LED_Pin, GPIO_PIN_SET);
#define EM_LED_OFF HAL_GPIO_WritePin(EM_LED_GPIO_Port, EM_LED_Pin, GPIO_PIN_RESET);
#define TC_LED_ON HAL_GPIO_WritePin(TC_LED_GPIO_Port, TC_LED_Pin, GPIO_PIN_SET);
#define TC_LED_OFF HAL_GPIO_WritePin(TC_LED_GPIO_Port, TC_LED_Pin, GPIO_PIN_RESET);
#define ENDURANCE_LED_ON HAL_GPIO_WritePin(ENDURANCE_LED_GPIO_Port, ENDURANCE_LED_Pin, GPIO_PIN_SET);
#define ENDURANCE_LED_OFF HAL_GPIO_WritePin(ENDURANCE_LED_GPIO_Port, ENDURANCE_LED_Pin, GPIO_PIN_RESET);
#define REGEN_LED_ON HAL_GPIO_WritePin(REGEN_LED_GPIO_Port, REGEN_LED_Pin, GPIO_PIN_SET);
#define REGEN_LED_OFF HAL_GPIO_WritePin(REGEN_LED_GPIO_Port, REGEN_LED_Pin, GPIO_PIN_RESET);

/* ---------------------------------------------------------------- AMS / IMD dash lamps */
/* Low-side switched by Q1/Q2. Power-up lamp check is done in hardware (U10, ~2.6 s). */
#define IMD_FAULT_LED_Pin               LED_IMD_EN_Pin
#define IMD_FAULT_LED_GPIO_Port         LED_IMD_EN_GPIO_Port
#define AMS_FAULT_LED_Pin               LED_AMS_EN_Pin
#define AMS_FAULT_LED_GPIO_Port         LED_AMS_EN_GPIO_Port

#define IMD_FAIL_LED_ON HAL_GPIO_WritePin(IMD_FAULT_LED_GPIO_Port, IMD_FAULT_LED_Pin, GPIO_PIN_SET);
#define IMD_FAIL_LED_OFF HAL_GPIO_WritePin(IMD_FAULT_LED_GPIO_Port, IMD_FAULT_LED_Pin, GPIO_PIN_RESET);
#define AMS_FAIL_LED_ON HAL_GPIO_WritePin(AMS_FAULT_LED_GPIO_Port, AMS_FAULT_LED_Pin, GPIO_PIN_SET);
#define AMS_FAIL_LED_OFF HAL_GPIO_WritePin(AMS_FAULT_LED_GPIO_Port, AMS_FAULT_LED_Pin, GPIO_PIN_RESET);

/* MC / motor fault LEDs do not exist on the 2027 board (old PD10/PD11). No-op until the callers are removed. */
#define MC_FAIL_LED_ON
#define MC_FAIL_LED_OFF
#define MOT_FAIL_LED_ON
#define MOT_FAIL_LED_OFF

/* ---------------------------------------------------------------- Buzzer (Q17/Q18 drive BUZ1 & BUZ2 together) */
#define BUZZER_ENABLE   HAL_GPIO_WritePin(BUZZER_EN_GPIO_Port, BUZZER_EN_Pin, GPIO_PIN_SET)
#define BUZZER_DISABLE  HAL_GPIO_WritePin(BUZZER_EN_GPIO_Port, BUZZER_EN_Pin, GPIO_PIN_RESET)

/* ---------------------------------------------------------------- Protected 12V output status */
/* PTC-fused 12V outputs, sensed through a 100k/100k divider. High = 12V present (fuse OK), low = tripped / no 12V. */
#define READ_ST_AMS_LAMP    (HAL_GPIO_ReadPin(ST_AMS_LAMP_GPIO_Port, ST_AMS_LAMP_Pin))
#define READ_ST_IMD_LAMP    (HAL_GPIO_ReadPin(ST_IMD_LAMP_GPIO_Port, ST_IMD_LAMP_Pin))
#define READ_ST_BUZ1        (HAL_GPIO_ReadPin(ST_BUZ1_GPIO_Port, ST_BUZ1_Pin))
#define READ_ST_BUZ2        (HAL_GPIO_ReadPin(ST_BUZ2_GPIO_Port, ST_BUZ2_Pin))
#define READ_ST_WS_FRONT    (HAL_GPIO_ReadPin(ST_WS_F_GPIO_Port, ST_WS_F_Pin))
#define READ_ST_WS_REAR     (HAL_GPIO_ReadPin(ST_WS_R_GPIO_Port, ST_WS_R_Pin))

/* ---------------------------------------------------------------- Power monitoring */
/* PG_5V: TPS3808 supervisor on the 5V rail, open-drain, low = 5V out of range */
#define READ_PG_5V          (HAL_GPIO_ReadPin(PG_5V_GPIO_Port, PG_5V_Pin))
/* DASH_FAULT_N: TPS2553-1 (latch-off) 5V_DASH switch, low = overcurrent; only a power cycle clears it */
#define READ_DASH_FAULT_N   (HAL_GPIO_ReadPin(DASH_FAULT_N_GPIO_Port, DASH_FAULT_N_Pin))

/* ---------------------------------------------------------------- Raspberry Pi */
/* PI_EN is open-drain onto the TPS259472 EN/UVLO divider: released (SET) = Pi powered (default), RESET = Pi off */
#define PI_POWER_ENABLE     HAL_GPIO_WritePin(PI_EN_GPIO_Port, PI_EN_Pin, GPIO_PIN_SET)
#define PI_POWER_DISABLE    HAL_GPIO_WritePin(PI_EN_GPIO_Port, PI_EN_Pin, GPIO_PIN_RESET)
/* PI_PGOOD_MCU: pulled up to the Pi's 3V3, high = Pi 3V3 rail up */
#define READ_PI_PGOOD       (HAL_GPIO_ReadPin(PI_PGOOD_MCU_GPIO_Port, PI_PGOOD_MCU_Pin))

/* ---------------------------------------------------------------- EEPROM */
/* AT24C16C: 7-bit base address 0x50, block (256 B) select in the low 3 address bits */
#define EEPROM_I2C_ADDR_BASE 0x50

/* J5 expansion header EXP_* pins (PA11 PA12 PA15 PB5 PB6 PB7 PB13 PB14 PB15 PC12 PD6 PD7 PE10) are left unconfigured. */

/* Below is for Nucleo!! */
#elif IS_BOARD_NUCLEO_F7
#include "stm32f7xx_hal.h"


#define STATS_TIM_HANDLE htim3
#define DEBUG_UART_HANDLE huart3
#define ADC_HANDLE hadc1
#define CAN_HANDLE hcan1
#define IWDG_HANDLE hiwdg
#define DEBUG_LED_PIN LD2_Pin
#define DEBUG_LED_PORT LD2_GPIO_Port
#define ERROR_LED_PIN LD3_Pin
#define ERROR_LED_PORT LD3_GPIO_Port



#else

#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)
#pragma message "BOARD_TYPE_NUCLEO_F7: " #BOARD_TYPE_NUCLEO_F7
#error Compiling for unknown board type

#endif

// Comment out to remove debug printing
#define DEBUG_ON

// Comment out to remove error printing
#define ERROR_PRINT_ON

#define CONSOLE_PRINT_ON

#endif /* __BSP_H */
